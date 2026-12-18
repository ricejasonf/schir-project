// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Provide access to Clang for the transforms of the flatten pass.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <schir/MappableToCpp.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/ADT/Twine.h>
#include <mlir/IR/AttrTypeSubElements.h>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using llvm::dyn_cast;
using nbdl_spec::getSingleAltT;
using namespace nbdl_spec::flatten;

namespace {
// Call Fn with exclusive access to the Clang instance of SCM.
std::pair<llvm::LogicalResult, std::string>
withSchirClang(SchirClangMutex* SCM,
               llvm::function_ref<void(schir::SchirClang&)> Fn) {
  if (!SCM)
    return {llvm::failure(), "no SchirClang instance"};

  auto& [Mutex, Impl] = *SCM;
  std::lock_guard LG(Mutex);
  schir::SchirClang SchirClang(Impl);
  Fn(SchirClang);
  if (SchirClang.HasError())
    return {llvm::failure(), SchirClang.ErrorMsg};
  else
    return {llvm::success(), {}};
}

// Get the canonical spelling of a C++ typename with its cvref
// qualifiers stripped and store the qualifiers in Quals if it is not null.
std::string canonicalizeCppTypename(schir::SchirClang& SchirClang,
                                    mlir::Location L,
                                    llvm::StringRef Typename,
                                    schir::CVRefQualifiers* Quals = nullptr) {
  schir::SourceLocation Loc(mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(L));
  return SchirClang.ParseType(Loc, Typename, Quals);
}

// Get the SchirClang source location of L.
schir::SourceLocation getSchirLoc(mlir::Location L) {
  return schir::SourceLocation(mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(L));
}

// Add T to Alts once, adding each alternative of a !nbdl.raw_variant
// or a ::nbdl::raw_variant instead.
void addFlatAlts(schir::SchirClang& SchirClang, mlir::Operation* Op,
                 mlir::Type T, llvm::SmallVectorImpl<mlir::Type>& Alts) {
  if (auto RVT = dyn_cast<nbdl_spec::RawVariantType>(T)) {
    for (mlir::Type AltT : RVT.getTypes())
      addFlatAlts(SchirClang, Op, AltT, Alts);
    return;
  }
  if (!nbdl_spec::isRawVariantCppType(T)) {
    if (!llvm::is_contained(Alts, T))
      Alts.push_back(T);
    return;
  }
  std::string ProbeName = getUniqueProbeName();
  std::string Expr = "[]<typename ...T>(::nbdl::raw_variant<T...>*) -> void { "
                     "(void)" + ProbeName + "<T...>(); }(static_cast<" +
                     cast<nbdl_spec::CppType>(T).getCppTypename().str() +
                     "*>(nullptr))";
  llvm::SmallVector<std::vector<std::string>, 1> Results;
  SchirClang.TemplateProbe(Results, getSchirLoc(Op->getLoc()), ProbeName,
                           Expr);
  llvm::SmallVector<mlir::Type, 4> VariantAlts;
  for (std::vector<std::string>& Result : Results)
    for (std::string& Alt : Result) {
      if (SchirClang.HasError())
        return;
      addFlatAlts(SchirClang, Op, getNamedCppType(Op, Alt), VariantAlts);
    }
  // Reject a variant whose flat alternatives are a single type.
  if (!SchirClang.HasError() && VariantAlts.size() < 2)
    return SchirClang.SetError(
        "a ::nbdl::raw_variant needs at least two distinct alternatives");
  for (mlir::Type AltT : VariantAlts)
    if (!llvm::is_contained(Alts, AltT))
      Alts.push_back(AltT);
}

// Get the store with the alternatives Alts.
nbdl_spec::StoreType getStoreType(mlir::MLIRContext* Ctx,
                                  llvm::ArrayRef<mlir::Type> Alts) {
  llvm::SmallVector<mlir::TypeAttr, 4> AltAttrs;
  for (mlir::Type T : Alts)
    AltAttrs.push_back(mlir::TypeAttr::get(T));
  return nbdl_spec::StoreType::get(Ctx, AltAttrs);
}
} // namespace

mlir::Type nbdl_spec::flatten::getNamedCppType(mlir::Operation* From,
                                               llvm::StringRef Typename) {
  if (nbdl_spec::StructType StructT =
        nbdl_spec::lookupCppStructType(From, Typename))
    return StructT;
  return nbdl_spec::CppType::get(From->getContext(), Typename);
}

std::string nbdl_spec::flatten::getUniqueProbeName() {
  static unsigned ProbeId = 0;
  return ("::nbdl::detail::probe<" + llvm::Twine(++ProbeId) +
          ">::apply").str();
}

std::string nbdl_spec::flatten::getCppTypenameT(mlir::Type T) {
  if (auto QT = dyn_cast<nbdl_spec::QualType>(T))
    T = QT.getUnqualifiedType();
  if (auto ST = dyn_cast<nbdl_spec::StoreType>(T))
    T = getSingleAltT(ST);
  if (auto CT = dyn_cast_or_null<nbdl_spec::CppType>(T))
    return CT.getCppTypename().str();
  return {};
}

std::string nbdl_spec::flatten::getCppTypename(mlir::Value V) {
  return getCppTypenameT(V.getType());
}

llvm::LogicalResult
nbdl_spec::flatten::canonicalizeCppAliases(mlir::Operation* Root,
                                           SchirClangMutex& SCM) {
  // The operation being updated for diagnostics.
  mlir::Operation* CurOp = nullptr;
  bool HasError = false;
  // Report each typename that fails to parse once.
  llvm::StringSet<> FailedTypenames;
  mlir::AttrTypeReplacer Replacer;
  // Canonicalize a C++ typename keeping its cvref qualifiers if it is
  // a qualified type.
  Replacer.addReplacement(
    [&](nbdl_spec::CppLikeType T)
        -> std::optional<std::pair<mlir::Type, mlir::WalkResult>> {
      if (T.getCppType())
        return std::nullopt;
      llvm::StringRef Typename = T.getCppTypename();
      auto Replace = [](mlir::Type NewT) {
        return std::make_pair(NewT, mlir::WalkResult::skip());
      };
      if (FailedTypenames.contains(Typename))
        return Replace(T);
      mlir::MLIRContext* Ctx = T.getContext();
      mlir::Type NewT;
      auto [SCResult, ErrorMsg] = withSchirClang(&SCM,
        [&](schir::SchirClang& SchirClang) {
          schir::CVRefQualifiers Quals;
          mlir::Type CppT = getNamedCppType(CurOp,
              canonicalizeCppTypename(SchirClang, CurOp->getLoc(), Typename,
                                      &Quals));
          if (SchirClang.HasError() ||
              !isa<nbdl_spec::QualCppAliasType>(T)) {
            NewT = CppT;
            return;
          }
          auto Ref = Quals.IsLValueRef ? nbdl_spec::RefKind::LValue
                   : Quals.IsRValueRef ? nbdl_spec::RefKind::RValue
                   : nbdl_spec::RefKind::None;
          NewT = nbdl_spec::QualType::get(Ctx, CppT, Quals.IsConst,
                                          Quals.IsVolatile, Ref);
        });
      if (llvm::failed(SCResult)) {
        CurOp->emitError("clang type parsing failed for C++ typename: ")
          << Typename;
        HasError = true;
        FailedTypenames.insert(Typename);
        return Replace(T);
      }
      return Replace(NewT);
    });
  // Canonicalize the alternatives of a store as a flat set.
  Replacer.addReplacement(
    [&](nbdl_spec::StoreType T)
        -> std::optional<std::pair<mlir::Type, mlir::WalkResult>> {
      llvm::SmallVector<mlir::Type, 4> CanonicalAlts;
      for (mlir::TypeAttr Alt : T.getAlts())
        CanonicalAlts.push_back(Replacer.replace(Alt.getValue()));
      // Keep the store unchanged on error.
      if (HasError)
        return std::make_pair(mlir::Type(T), mlir::WalkResult::skip());
      llvm::SmallVector<mlir::Type, 4> Alts;
      auto [SCResult, ErrorMsg] = withSchirClang(&SCM,
        [&](schir::SchirClang& SchirClang) {
          for (mlir::Type AltT : CanonicalAlts)
            addFlatAlts(SchirClang, CurOp, AltT, Alts);
        });
      if (llvm::failed(SCResult)) {
        CurOp->emitError("clang variant probe failed: ") << ErrorMsg;
        HasError = true;
        return std::make_pair(mlir::Type(T), mlir::WalkResult::skip());
      }
      return std::make_pair(getStoreType(T.getContext(), Alts),
                            mlir::WalkResult::skip());
    });
  // Canonicalize the types of a variant or report why they are invalid.
  auto ReplaceVariant = [&]<typename VariantT>(VariantT T) {
    llvm::SmallVector<mlir::Type, 4> Types;
    for (mlir::Type AltT : T.getTypes())
      Types.push_back(Replacer.replace(AltT));
    auto NewT = VariantT::getChecked([&] { return CurOp->emitError(); },
                                     T.getContext(), llvm::ArrayRef(Types));
    // Keep the variant unchanged on error.
    if (!NewT) {
      HasError = true;
      NewT = T;
    }
    return std::make_pair(mlir::Type(NewT), mlir::WalkResult::skip());
  };
  Replacer.addReplacement(
    [&](nbdl_spec::RawVariantType T) { return ReplaceVariant(T); });
  Replacer.addReplacement(
    [&](nbdl_spec::VariantHolderType T) { return ReplaceVariant(T); });

  Root->walk([&](mlir::Operation* Op) {
    CurOp = Op;
    Replacer.replaceElementsIn(Op, /*replaceAttrs=*/true,
                               /*replaceLocs=*/false,
                               /*replaceTypes=*/true);
  });
  return llvm::failure(HasError);
}

std::pair<llvm::LogicalResult, std::string>
nbdl_spec::flatten::RewriteSchirClangBaseBase::WithSchirClang(
    llvm::function_ref<void(schir::SchirClang&)> Fn) const {
  return withSchirClang(SchirClangOpt, Fn);
}

llvm::LogicalResult
nbdl_spec::flatten::RewriteSchirClangBaseBase::addFlatAlts(
    mlir::Operation* Op, mlir::Type T,
    llvm::SmallVectorImpl<mlir::Type>& Alts) const {
  if (!nbdl_spec::isRawVariantCppType(T)) {
    schir::SchirClang NoClang;
    ::addFlatAlts(NoClang, Op, T, Alts);
    return llvm::success();
  }
  auto [SCResult, ErrorMsg] = WithSchirClang(
    [&](schir::SchirClang& SchirClang) {
      ::addFlatAlts(SchirClang, Op, T, Alts);
    });
  if (llvm::succeeded(SCResult))
    return llvm::success();
  Op->emitError("clang variant probe failed: ") << ErrorMsg;
  return llvm::failure();
}

nbdl_spec::StoreType
nbdl_spec::flatten::RewriteSchirClangBaseBase::getFlatStoreType(
    mlir::Operation* Op, mlir::Type T) const {
  llvm::SmallVector<mlir::Type, 4> Alts;
  if (llvm::failed(addFlatAlts(Op, T, Alts)))
    return {};
  return getStoreType(Op->getContext(), Alts);
}

std::string
nbdl_spec::flatten::RewriteSchirClangBaseBase::getLiteralCppTypename(
    mlir::Location L, mlir::Type T) const {
  for (auto const& [CachedT, Canonical] : LiteralCppTypenames)
    if (CachedT == T)
      return Canonical;
  llvm::SmallString<32> Typename;
  if (!schir::MappableToCpp::lookup(T, Typename))
    return {};
  std::string Canonical;
  auto [SCResult, ErrorMsg] = WithSchirClang(
    [&](schir::SchirClang& SchirClang) {
      Canonical = canonicalizeCppTypename(SchirClang, L, Typename);
    });
  if (llvm::failed(SCResult))
    return {};
  LiteralCppTypenames.emplace_back(T, Canonical);
  return Canonical;
}

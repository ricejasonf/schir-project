// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Infer the types of values, block arguments, and function results.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <nbdl_spec/TranslateCpp.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/Twine.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/IR/PatternMatch.h>
#include <string>
#include <tuple>
#include <vector>

using llvm::dyn_cast;
using nbdl_spec::getSingleAlt;
using nbdl_spec::getSingleAltT;
using nbdl_spec::needsResolve;
using nbdl_spec::needsResolveT;
using namespace nbdl_spec::flatten;

namespace {
constexpr auto isCppWriteable = [](mlir::Value V) -> bool {
  mlir::Type T = V.getType();
  return isa<nbdl_spec::MemberNameType, nbdl_spec::FuncNameType>(T) ||
         !nbdl_spec::getMappedCppTypename(V).empty();
};

// Resolve the result type of nbdl.visit.
// Additionally, validate arguments if we have that in the IR
//  (ie when the callee is a function name.)
struct InferVisitResultType : OpRewriteSchirClang<nbdl_spec::VisitOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(nbdl_spec::VisitOp Op,
                      mlir::PatternRewriter& Rewriter) const override {
    if (!HasSchirClang())
      return Rewriter.notifyMatchFailure(Op, "no SchirClang available");

    if (!schir_common::isPlaceholder(Op.getType()))
      return Rewriter.notifyMatchFailure(Op, "result type already resolved");

    if (needsResolve(Op.getFn()) ||
        llvm::any_of(Op.getArgs(), needsResolve))
      return Rewriter.notifyMatchFailure(Op, "args are not resolved");

    // Leave the result of an inlined visit unresolved.
    if (Op.lookupMatchFn())
      return Rewriter.notifyMatchFailure(Op, "callee is a match-fn");
    if (isClosureType(Op.getFn().getType()))
      return Rewriter.notifyMatchFailure(Op, "callee is a closure");

    mlir::Type NewT;

    if (mlir::func::FuncOp F = Op.lookupCallee()) {
      llvm::ArrayRef<mlir::Type> ResultTs = F.getResultTypes();
      if (ResultTs.size() == 1 && !needsResolveT(ResultTs.front())) {
        NewT = ResultTs.front();
        // Use the unqualified type of a qualified result.
        if (auto QT = dyn_cast<nbdl_spec::QualType>(NewT))
          NewT = QT.getUnqualifiedType();
      }
    } else if (llvm::all_of(Op.getArgs(), isCppWriteable)) {
      // All arguments are writeable as C++.
      std::string Typename;
      llvm::SmallString<128> Expr;
      llvm::raw_svector_ostream OS(Expr);

      // This only generates the text for the expr.
      auto [WriteResult, _] = writeVisitExpr(Op, OS);
      if (llvm::failed(WriteResult)) {
        Op.emitError("clang write visit expr failed");
        return llvm::failure();
      }

      auto [SCResult, ErrorMsg] = WithSchirClang(
        [&](schir::SchirClang& SchirClang) {
          // TODO Loc could be hoisted from here.
          schir::SourceLocation Loc(mlir::OpaqueLoc
              ::getUnderlyingLocationOrNull<
                schir::SourceLocationEncoding*>(Op.getLoc()));
          Typename = SchirClang.ExprType(Loc, Expr);
        });
      if (llvm::failed(SCResult)) {
        Op.emitError("clang expr type introspection failed");
        return llvm::failure();
      } else if (Typename.empty()) {
        Op.emitError("clang expr type yielded empty string");
        return llvm::failure();
      } else if (Typename.starts_with('<')) {
        Op.emitError("clang expr type yielded placeholder: " + Typename);
        return llvm::failure();
      }

      NewT = getNamedCppType(Op, Typename);
    }

    if (NewT) {
      Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewT); });
      return llvm::success();
    } else {
      return llvm::failure();
    }
  }
};

// Infer the C++ type of the match_if thenRegion block argument.
struct InferMatchIfThenArgType
    : mlir::OpRewritePattern<nbdl_spec::MatchIfOp> {
  using mlir::OpRewritePattern<nbdl_spec::MatchIfOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchIfOp Op, mlir::PatternRewriter& Rewriter) const override {
    mlir::Value Cond = Op.getCond();
    mlir::Value ThenArg = Op.getThenRegion().getArgument(0);

    if (!needsResolve(ThenArg))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");

    // Other than special cases (e.g. sfinae), the ThenArg should
    // be the result of the conditional expression.
    mlir::Type NewThenArgT = Cond.getType();
    if (needsResolveT(NewThenArgT))
      return Rewriter.notifyMatchFailure(Op, "cond type not resolved");

    // Implicitly unwrap a `sfinae_result`
    std::string CondTypename = getCppTypename(Cond);
    llvm::StringRef CondTypeStr = CondTypename;
    auto VOp = nbdl_spec::lookThroughLoopArgs(Cond)
                 .getDefiningOp<nbdl_spec::VisitOp>();
    if (VOp && VOp.getSfinae() && !CondTypeStr.empty()) {
      CondTypeStr.consume_front("::");
      llvm::StringRef Prefix = "nbdl::detail::sfinae_result<";
      assert(CondTypeStr.starts_with(Prefix) &&
             CondTypeStr.ends_with(">") && "expecting sfinae_result");

      llvm::StringRef Inner = CondTypeStr.drop_front(Prefix.size()).drop_back(1);
      NewThenArgT = getNamedCppType(Op, Inner);
    }

    Rewriter.modifyOpInPlace(Op, [&] { ThenArg.setType(NewThenArgT); });
    return llvm::success();
  }
};

// Infer the type of the match_each element block argument
// from the range which is a store with a single alternative.
//  store<cpp<"R">> -> store<cpp<{range element type of R}>>
//  store<memref<...xT>> -> store<T>
struct InferMatchEachArgType
    : OpRewriteSchirClang<nbdl_spec::MatchEachOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchEachOp Op, mlir::PatternRewriter& Rewriter) const override {
    mlir::Value ElementArg = Op.getBody().getArgument(0);
    if (!needsResolve(ElementArg))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");

    mlir::Value Range = Op.getRange();
    if (needsResolve(Range))
      return Rewriter.notifyMatchFailure(Op, "input not resolved");

    mlir::Type RangeT = getSingleAlt(Range);
    if (!RangeT)
      return Rewriter.notifyMatchFailure(Op, "range is not single alt");

    mlir::Type ElementT;
    if (auto MRT = dyn_cast<mlir::MemRefType>(RangeT)) {
      ElementT = MRT.getElementType();
    } else if (std::string RangeTypeStr = getCppTypename(Range);
               !RangeTypeStr.empty()) {
      std::string Typename;
      std::string Expr = "*::std::ranges::begin(::nbdl::detail::declval<" +
                         RangeTypeStr + "&>())";
      schir::SourceLocation Loc(mlir::OpaqueLoc
          ::getUnderlyingLocationOrNull<
            schir::SourceLocationEncoding*>(Op.getLoc()));
      auto [SCResult, ErrorMsg] = WithSchirClang(
        [&](schir::SchirClang& SchirClang) {
          Typename = SchirClang.ExprType(Loc, Expr);
        });
      if (llvm::failed(SCResult)) {
        Op.emitError("clang expr type introspection failed");
        return llvm::failure();
      } else if (Typename.empty()) {
        Op.emitError("clang expr type yielded empty string");
        return llvm::failure();
      }
      ElementT = getNamedCppType(Op, Typename);
    } else {
      Op.emitError("unsupported range type for match_each: ") << RangeT;
      return llvm::failure();
    }

    auto NewStoreT = getFlatStoreType(Op, ElementT);
    if (!NewStoreT)
      return llvm::failure();
    Rewriter.modifyOpInPlace(Op, [&] { ElementArg.setType(NewStoreT); });
    return llvm::success();
  }
};

// Infer the result of lifting a value whose type is inferred.
struct InferLiftStoreType : OpRewriteSchirClang<nbdl_spec::LiftStoreOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::LiftStoreOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (!needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");
    mlir::Type ValueT = Op.getValue().getType();
    if (needsResolveT(ValueT))
      return Rewriter.notifyMatchFailure(Op, "value type not resolved");

    mlir::Type CppT = ValueT;
    if (auto QT = dyn_cast<nbdl_spec::QualType>(ValueT))
      CppT = QT.getUnqualifiedType();
    auto NewStoreT = nbdl_spec::isRawVariantCppType(CppT)
      ? getFlatStoreType(Op, CppT)
      : nbdl_spec::getLiftedStoreType(ValueT);
    if (!NewStoreT)
      return llvm::failure();
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewStoreT); });
    return llvm::success();
  }
};

// Infer the result type of an extract from the arguments of the visits
// on its callback.
struct InferExtractType : OpRewriteSchirClang<nbdl_spec::ExtractOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ExtractOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (!needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");

    // Collect the argument types in order of first call.
    llvm::SmallVector<mlir::Type, 4> ArgTypes;
    mlir::WalkResult Result = Op.getBody().walk([&](nbdl_spec::VisitOp Visit) {
      if (nbdl_spec::getExtractOfCallback(Visit.getFn()) != Op)
        return mlir::WalkResult::advance();
      mlir::Type T = nbdl_spec::getExtractedType(Visit);
      if (!T)
        return mlir::WalkResult::interrupt();
      if (auto ST = dyn_cast<nbdl_spec::StoreType>(T))
        for (mlir::TypeAttr Alt : ST.getAlts())
          ArgTypes.push_back(Alt.getValue());
      else
        ArgTypes.push_back(T);
      return mlir::WalkResult::advance();
    });
    if (Result.wasInterrupted())
      return Rewriter.notifyMatchFailure(Op, "argument is not resolved");

    // Collect the distinct alternatives in order.
    llvm::SmallVector<mlir::Type, 4> Types;
    for (mlir::Type T : ArgTypes)
      if (llvm::failed(addFlatAlts(Op, T, Types)))
        return llvm::failure();

    mlir::MLIRContext* Ctx = Op.getContext();
    mlir::Type NewT;
    if (Types.empty()) {
      Op.emitError("extract yields the empty type");
      NewT = nbdl_spec::EmptyType::get(Ctx);
    } else if (Types.size() == 1) {
      NewT = Types.front();
    } else {
      NewT = nbdl_spec::RawVariantType::getChecked(
          [&] { return Op.emitError(); }, Ctx, llvm::ArrayRef(Types));
      if (!NewT)
        NewT = nbdl_spec::EmptyType::get(Ctx);
    }
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewT); });
    return llvm::success();
  }
};

// Infer the result type of a construct from a single argument,
// unwrapping a store with a single alternative.
struct InferConstructType : mlir::OpRewritePattern<nbdl_spec::ConstructOp> {
  using mlir::OpRewritePattern<nbdl_spec::ConstructOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ConstructOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (!needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");
    mlir::Type ArgT = Op.getArgs().front().getType();
    if (needsResolveT(ArgT))
      return Rewriter.notifyMatchFailure(Op, "init-arg is not resolved");

    mlir::Type NewT = ArgT;
    if (auto ST = dyn_cast<nbdl_spec::StoreType>(ArgT)) {
      NewT = getSingleAltT(ST);
      if (!NewT) {
        Op.emitError("unable to infer a type from a store with several "
                     "alternatives: ") << ArgT;
        NewT = nbdl_spec::EmptyType::get(Op.getContext());
      }
    }
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewT); });
    return llvm::success();
  }
};

// Get the member of a struct that a get accesses with a member key
// or null if there is none (emitting an error if EmitErrors is true.)
mlir::Value getStructMember(nbdl_spec::GetOp Op, nbdl_spec::StructType StructT,
                            bool EmitErrors) {
  llvm::StringRef StructName = StructT.getName().getValue();
  auto MemberName = nbdl_spec::lookThroughLoopArgs(Op.getKey())
                      .getDefiningOp<nbdl_spec::MemberNameOp>();
  if (!MemberName) {
    // TODO Support any TagLike key type.
    if (EmitErrors)
      Op.emitError("expecting a member name as the key of struct: ")
        << StructName;
    return nullptr;
  }
  nbdl_spec::DefineStructOp Def = nbdl_spec::lookupStruct(Op, StructT);
  if (!Def) {
    if (EmitErrors)
      Op.emitError("struct is not defined: ") << StructName;
    return nullptr;
  }
  nbdl_spec::DefineMemberOp Member = Def.lookupMember(MemberName.getName());
  if (!Member) {
    if (EmitErrors)
      Op.emitError("struct ") << StructName << " has no member: "
                              << MemberName.getName();
    return nullptr;
  }
  return Member.getValue();
}

// Infer the result of getting a member from a store.
// Any other key (or no key) uses `nbdl::get` as in the C++ translation.
struct InferGetType : OpRewriteSchirClang<nbdl_spec::GetOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::GetOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (!needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");
    if (auto StructT = dyn_cast_or_null<nbdl_spec::StructType>(
          getSingleAlt(Op.getState()));
        StructT && (Op.hasUnitKey() || nbdl_spec::lookupStruct(Op, StructT)))
      return inferStructGet(Op, StructT, Rewriter);
    std::string StoreTypename = getCppTypename(Op.getState());
    llvm::StringRef StoreTypeStr = StoreTypename;
    if (StoreTypeStr.empty())
      return Rewriter.notifyMatchFailure(Op, "store is not a single C++ alt");

    std::string StoreExpr = ("::nbdl::detail::declval<" +
                             StoreTypeStr + ">()").str();
    std::string Expr;
    if (Op.hasUnitKey()) {
      Expr = "::nbdl::get(" + StoreExpr + ")";
    } else if (auto MemberName = nbdl_spec::lookThroughLoopArgs(Op.getKey())
                     .getDefiningOp<nbdl_spec::MemberNameOp>()) {
      Expr = (llvm::Twine(StoreExpr) + "." + MemberName.getName()).str();
    } else {
      std::string KeyTypename = getCppTypename(Op.getKey());
      llvm::StringRef KeyTypeStr = KeyTypename;
      if (KeyTypeStr.empty())
        return Rewriter.notifyMatchFailure(Op, "key is not a single C++ alt");
      Expr = ("::nbdl::get(" + llvm::Twine(StoreExpr) +
              ", ::nbdl::detail::declval<" + KeyTypeStr + ">())").str();
    }

    std::string Typename;
    schir::SourceLocation Loc(mlir::OpaqueLoc
        ::getUnderlyingLocationOrNull<
          schir::SourceLocationEncoding*>(Op.getLoc()));
    auto [SCResult, ErrorMsg] = WithSchirClang(
      [&](schir::SchirClang& SchirClang) {
        Typename = SchirClang.ExprType(Loc, Expr);
      });
    if (llvm::failed(SCResult)) {
      Op.emitError("clang expr type introspection failed");
      return llvm::failure();
    } else if (Typename.empty()) {
      Op.emitError("clang expr type yielded empty string");
      return llvm::failure();
    }

    auto NewStoreT = getFlatStoreType(Op, getNamedCppType(Op, Typename));
    if (!NewStoreT)
      return llvm::failure();
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewStoreT); });
    return llvm::success();
  }

  // Infer the type of a member of a struct from its definition.
  llvm::LogicalResult inferStructGet(nbdl_spec::GetOp Op,
                                     nbdl_spec::StructType StructT,
                                     mlir::PatternRewriter& Rewriter) const {
    // Get the struct itself with the unit key.
    if (Op.hasUnitKey()) {
      mlir::Type StateT = Op.getState().getType();
      Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(StateT); });
      return llvm::success();
    }

    mlir::Value Member = getStructMember(Op, StructT, /*EmitErrors=*/false);
    if (!Member)
      return Rewriter.notifyMatchFailure(Op, "struct member not found");
    mlir::Type MemberT = Member.getType();
    if (needsResolveT(MemberT))
      return Rewriter.notifyMatchFailure(Op, "member type not resolved");
    // Get a store of a raw member as lift_store does.
    auto ResultT = dyn_cast<nbdl_spec::StoreType>(MemberT);
    if (!ResultT)
      ResultT = getFlatStoreType(Op, MemberT);
    if (!ResultT)
      return llvm::failure();
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(ResultT); });
    return llvm::success();
  }
};

// Infer the type of the block argument of the last overload of a match
// when it is the only unresolved overload (ie the catch all overload),
// copying the overload for each alternative it receives.
struct InferMatchOverloadType : OpRewriteSchirClang<nbdl_spec::MatchOp> {
  using Base::Base;

  // Get every alternative of a store returning false if any are
  // not visible to C++.
  static bool getCppAlts(mlir::Value V,
                         llvm::SmallVectorImpl<mlir::Type>& Results) {
    auto ST = dyn_cast<nbdl_spec::StoreType>(V.getType());
    if (!ST || ST.getAlts().empty())
      return false;
    for (mlir::TypeAttr TA : ST.getAlts()) {
      mlir::Type T = TA.getValue();
      auto StructT = dyn_cast<nbdl_spec::StructType>(T);
      if (!isa<nbdl_spec::CppType>(T) && !(StructT && StructT.getCpp()))
        return false;
      Results.push_back(T);
    }
    return true;
  }

  // Get the C++ typename of every alternative of a store or of a tag
  // returning false if any has no C++ definition.
  static bool getTypenames(mlir::Operation* Op, mlir::Value V,
                           llvm::SmallVectorImpl<std::string>& Results) {
    llvm::SmallVector<mlir::Type, 4> Alts;
    if (auto Tag = dyn_cast<nbdl_spec::TagType>(V.getType()))
      Alts.push_back(Tag.getType().getValue());
    else if (!getCppAlts(V, Alts))
      return false;
    for (mlir::Type AltT : Alts) {
      auto StructT = dyn_cast<nbdl_spec::StructType>(AltT);
      Results.push_back(StructT
        ? nbdl_spec::getDefinedStructCppTypename(Op, StructT)
        : getCppTypenameT(AltT));
      if (Results.back().empty())
        return false;
    }
    return true;
  }

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter) const override {
    mlir::MutableArrayRef<mlir::Region> Overloads = Op.getOverloads();
    if (Overloads.empty())
      return Rewriter.notifyMatchFailure(Op, "match has no overloads");
    mlir::Region& Overload = Overloads.back();
    if (Overload.empty() || Overload.getNumArguments() != 1)
      return Rewriter.notifyMatchFailure(Op, "expecting a unary overload");
    mlir::BlockArgument Arg = Overload.getArgument(0);
    if (!needsResolve(Arg))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");

    // The alternatives handled by the previous overloads
    // which must all be resolved C++ types.
    llvm::SmallVector<mlir::Type, 4> HandledAlts;
    for (mlir::Region& Prev : Overloads.drop_back()) {
      if (Prev.empty() || Prev.getNumArguments() != 1 ||
          !getCppAlts(Prev.getArgument(0), HandledAlts))
        return Rewriter.notifyMatchFailure(Op,
            "previous overloads are not resolved C++ types");
    }

    llvm::SmallVector<std::string, 4> StoreAlts;
    if (!getTypenames(Op, Op.getStore(), StoreAlts))
      return Rewriter.notifyMatchFailure(Op, "store alts not resolved");
    // An empty key string denotes the unit key.
    llvm::SmallVector<std::string, 4> KeyAlts;
    if (Op.hasUnitKey())
      KeyAlts.push_back({});
    else if (!getTypenames(Op, Op.getKey(), KeyAlts))
      return Rewriter.notifyMatchFailure(Op, "key alts not resolved");

    schir::SourceLocation Loc(mlir::OpaqueLoc
        ::getUnderlyingLocationOrNull<
          schir::SourceLocationEncoding*>(Op.getLoc()));
    llvm::SmallVector<mlir::Type, 4> Alts;
    auto [SCResult, ErrorMsg] = WithSchirClang(
      [&](schir::SchirClang& SchirClang) {
        for (llvm::StringRef StoreAlt : StoreAlts) {
          for (llvm::StringRef KeyAlt : KeyAlts) {
            std::string ProbeName = getUniqueProbeName();
            std::string Expr;
            llvm::raw_string_ostream OS(Expr);
            OS << "::nbdl::match(::nbdl::detail::declval<" << StoreAlt
               << "&>(), ";
            if (!KeyAlt.empty())
              OS << "::nbdl::detail::declval<" << KeyAlt << ">(), ";
            OS << "[](auto&& ... args) -> void { (void)" << ProbeName
               << "<std::remove_cvref_t<decltype(args)>...>(); })";
            llvm::SmallVector<std::vector<std::string>, 4> Results;
            SchirClang.TemplateProbe(Results, Loc, ProbeName, Expr);
            if (SchirClang.HasError())
              return;
            for (std::vector<std::string>& Result : Results)
              for (std::string& Alt : Result)
                if (mlir::Type AltT = getNamedCppType(Op, Alt);
                    !llvm::is_contained(Alts, AltT) &&
                    !llvm::is_contained(HandledAlts, AltT))
                  Alts.push_back(AltT);
          }
        }
      });
    if (llvm::failed(SCResult)) {
      Op.emitError("clang match probe failed: " + ErrorMsg);
      return llvm::failure();
    }
    // Drop an unreachable overload since its argument would be empty.
    if (Alts.empty()) {
      if (Overloads.size() < 2)
        return Rewriter.notifyMatchFailure(Op, "no alternatives remain");
      auto NewOp = nbdl_spec::MatchOp::create(Rewriter, Op.getLoc(),
          Op.getStore(), Op.getKey(), Overloads.size() - 1);
      for (auto [From, To] : llvm::zip(Overloads.drop_back(),
                                       NewOp.getOverloads()))
        Rewriter.inlineRegionBefore(From, To, To.end());
      Rewriter.eraseOp(Op);
      return llvm::success();
    }

    llvm::SmallVector<nbdl_spec::StoreType, 4> AltStoreTs;
    for (mlir::Type AltT : Alts) {
      AltStoreTs.push_back(getFlatStoreType(Op, AltT));
      if (!AltStoreTs.back())
        return llvm::failure();
    }
    if (Alts.size() == 1) {
      Rewriter.modifyOpInPlace(Op, [&] {
        Arg.setType(AltStoreTs.front());
      });
      return llvm::success();
    }

    // Copy the overload for each alternative in order.
    auto NewOp = nbdl_spec::MatchOp::create(Rewriter, Op.getLoc(),
        Op.getStore(), Op.getKey(), Overloads.size() - 1 + Alts.size());
    mlir::Region* To = NewOp.getOverloads().begin();
    for (mlir::Region& From : Overloads.drop_back()) {
      Rewriter.inlineRegionBefore(From, *To, To->end());
      ++To;
    }
    for (nbdl_spec::StoreType AltStoreT : AltStoreTs) {
      DistinctNameRenamer Renamer(Overload, NewOp);
      Rewriter.cloneRegionBefore(Overload, *To, To->end());
      To->getArgument(0).setType(AltStoreT);
      for (mlir::Operation& CopiedOp : To->front())
        Renamer.rename(&CopiedOp);
      ++To;
    }
    Rewriter.eraseOp(Op);
    return llvm::success();
  }
};

// Infer the C++ type of the result of a constant expression.
struct InferConstexprType : OpRewriteSchirClang<nbdl_spec::ConstexprOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ConstexprOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (!schir_common::isPlaceholder(Op.getType()))
      return Rewriter.notifyMatchFailure(Op, "type already resolved");

    std::string Typename;
    schir::SourceLocation Loc(mlir::OpaqueLoc
        ::getUnderlyingLocationOrNull<
          schir::SourceLocationEncoding*>(Op.getLoc()));
    auto [SCResult, ErrorMsg] = WithSchirClang(
      [&](schir::SchirClang& SchirClang) {
        Typename = SchirClang.ExprType(Loc, Op.getExpr());
      });
    if (llvm::failed(SCResult)) {
      Op.emitError("clang expr type introspection failed");
      return llvm::failure();
    } else if (Typename.empty()) {
      Op.emitError("clang expr type yielded empty string");
      return llvm::failure();
    }

    mlir::Type NewT = getNamedCppType(Op, Typename);
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(NewT); });
    return llvm::success();
  }
};

// Infer the placeholder result type of a function from the
// operands of every return in its body (e.g. nbdl.return.)
struct InferFuncResultType : mlir::OpRewritePattern<mlir::func::FuncOp> {
  using mlir::OpRewritePattern<mlir::func::FuncOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      mlir::func::FuncOp Op, mlir::PatternRewriter& Rewriter) const override {
    llvm::ArrayRef<mlir::Type> ResultTs = Op.getResultTypes();
    if (ResultTs.size() != 1)
      return Rewriter.notifyMatchFailure(Op, "function does not have one result");
    if (!schir_common::isPlaceholder(ResultTs.front()))
      return Rewriter.notifyMatchFailure(Op, "result type already resolved");

    llvm::SmallVector<schir_common::InferableReturn, 4> Returns;
    Op.walk([&](schir_common::InferableReturn R) {
      if (R.getReturnedFunction().getOperation() == Op.getOperation())
        Returns.push_back(R);
    });
    if (Returns.empty())
      return Rewriter.notifyMatchFailure(Op, "function has no return");

    // Every return must resolve to the same type.
    mlir::Type InferredT;
    for (schir_common::InferableReturn R : Returns) {
      llvm::MutableArrayRef<mlir::OpOperand> Operands = R.getReturnedOperands();
      if (Operands.size() != 1)
        return Rewriter.notifyMatchFailure(Op, "return has no operand");
      mlir::Type ArgT = Operands.front().get().getType();
      if (needsResolveT(ArgT))
        return Rewriter.notifyMatchFailure(Op, "return operand not resolved");
      if (InferredT && InferredT != ArgT) {
        R.emitError("type of return (") << ArgT
          << ") does not match the type of a previous return ("
          << InferredT << ")";
        return llvm::failure();
      }
      InferredT = ArgT;
    }

    auto NewFT = mlir::FunctionType::get(Op.getContext(),
                                         Op.getArgumentTypes(), InferredT);
    Rewriter.modifyOpInPlace(Op, [&] { Op.setFunctionType(NewFT); });
    return llvm::success();
  }
};

// Infer the type of each block argument of a loop from its initial value.
struct InferLoopArgType : mlir::OpRewritePattern<nbdl_spec::LoopOp> {
  using mlir::OpRewritePattern<nbdl_spec::LoopOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::LoopOp Op, mlir::PatternRewriter& Rewriter) const override {
    auto IsInferable = [](auto Pair) {
      auto [Init, Arg] = Pair;
      return needsResolve(Arg) && !needsResolve(Init);
    };
    auto Pairs = llvm::zip(Op.getInits(), Op.getBody().getArguments());
    if (llvm::none_of(Pairs, IsInferable))
      return Rewriter.notifyMatchFailure(Op, "no type to infer");
    Rewriter.modifyOpInPlace(Op, [&] {
      for (auto Pair : Pairs)
        if (IsInferable(Pair))
          std::get<1>(Pair).setType(std::get<0>(Pair).getType());
    });
    return llvm::success();
  }
};
} // namespace

void nbdl_spec::flatten::populateInferPatterns(mlir::RewritePatternSet& PS,
                                               SchirClangMutex* SCM) {
  mlir::MLIRContext* Ctx = PS.getContext();
  PS.add<InferVisitResultType>(SCM, Ctx);
  PS.add<InferMatchEachArgType>(SCM, Ctx);
  PS.add<InferMatchIfThenArgType>(Ctx);
  PS.add<InferLiftStoreType>(SCM, Ctx);
  PS.add<InferExtractType>(SCM, Ctx);
  PS.add<InferConstructType>(Ctx);
  PS.add<InferGetType>(SCM, Ctx);
  PS.add<InferConstexprType>(SCM, Ctx);
  PS.add<InferMatchOverloadType>(SCM, Ctx);
  PS.add<InferFuncResultType>(Ctx);
  PS.add<InferLoopArgType>(Ctx);
}

llvm::LogicalResult
nbdl_spec::flatten::checkStructGets(mlir::Operation* Root) {
  bool HasError = false;
  Root->walk([&](nbdl_spec::GetOp Op) {
    auto StructT = dyn_cast_or_null<nbdl_spec::StructType>(
        getSingleAlt(Op.getState()));
    if (!StructT || Op.hasUnitKey())
      return;
    nbdl_spec::StructLike Def = nbdl_spec::lookupStructLike(Op, StructT);
    if (Def && Def.isAlias()) {
      if (!Def.getCpp()) {
        Op.emitError("unable to get with a key from an alias that is not "
                     "visible to C++: ") << StructT.getName().getValue();
        HasError = true;
      }
    } else if (!getStructMember(Op, StructT, /*EmitErrors=*/true)) {
      HasError = true;
    }
  });
  return llvm::failure(HasError);
}

// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Replace matches with the overload that their store selects.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <mlir/IR/PatternMatch.h>
#include <optional>
#include <string>

using llvm::dyn_cast;
using nbdl_spec::getSingleAlt;
using namespace nbdl_spec::flatten;

namespace {
// Return true if T is a literal type that may match its corresponding C++ type.
bool isLiteralType(mlir::Type T) {
  return T.isSignlessInteger(32) || T.isF32();
}

// Select the first overload of Op that matches StoreAltT checking linearly
// with GetLiteralCppTypename giving the canonical C++ typename of StoreAltT.
// Return nullptr if no overload matches.
mlir::Region* selectOverload(
    nbdl_spec::MatchOp Op, mlir::Type StoreAltT,
    llvm::function_ref<std::string()> GetLiteralCppTypename) {
  // Get the canonical C++ typename of a literal type (e.g. i32)
  // lazily when compared to a C++ type.
  std::optional<std::string> LiteralCppTypename;
  for (mlir::Region& Overload : Op.getOverloads()) {
    if (Overload.getNumArguments() != 1)
      return nullptr;
    auto ST = dyn_cast<nbdl_spec::StoreType>(
        Overload.getArgument(0).getType());
    if (!ST)
      return nullptr;
    if (ST.getAlts().empty())
      return &Overload;
    for (mlir::TypeAttr TA : ST.getAlts()) {
      mlir::Type AltT = TA.getValue();
      if (AltT == StoreAltT) {
        return &Overload;
      } else if (auto CT = dyn_cast<nbdl_spec::CppType>(AltT);
                 CT && isLiteralType(StoreAltT)) {
        // Match types of literals to corresponding c++ types.
        if (!LiteralCppTypename)
          LiteralCppTypename = GetLiteralCppTypename();
        if (!LiteralCppTypename->empty() &&
            CT.getCppTypename() == *LiteralCppTypename)
          return &Overload;
      }
    }
  }
  return nullptr;
}

// Inline match that simplifies to the identity operation.
struct InlineMatch : OpRewriteSchirClang<nbdl_spec::MatchOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (!Op.hasUnitKey())
      return Rewriter.notifyMatchFailure(Op, "match has a key");

    mlir::Value Store = Op.getStore();
    mlir::Type StoreAltT = getSingleAlt(Store);
    if (!StoreAltT)
      return Rewriter.notifyMatchFailure(Op, "store is not single alt");

    // Non-C++ types, structs, and aliases that are not visible to C++
    // have no mechanism to implement match.
    nbdl_spec::StructLike Def;
    if (auto StructT = dyn_cast<nbdl_spec::StructType>(StoreAltT))
      Def = nbdl_spec::lookupStructLike(Op, StructT);
    bool IsCppAlias = Def && Def.isAlias() && Def.getCpp();
    std::string CppTypeStr = IsCppAlias
      ? nbdl_spec::getDefinedStructCppTypename(
          Op, cast<nbdl_spec::StructType>(StoreAltT))
      : getCppTypename(Store);
    if (IsCppAlias && CppTypeStr.empty())
      return Rewriter.notifyMatchFailure(Op, "alias has a delayed definition");
    if (!CppTypeStr.empty()) {
      bool IsIdentity = false;
      schir::SourceLocation Loc(mlir::OpaqueLoc
          ::getUnderlyingLocationOrNull<
            schir::SourceLocationEncoding*>(Op.getLoc()));
      auto [SCResult, ErrorMsg] = WithSchirClang(
        [&](schir::SchirClang& SchirClang) {
          std::string Expr = "!::nbdl::detail::HasMatchUnitImpl<" +
                             CppTypeStr + ">";
          IsIdentity = SchirClang.ExprEvalBool(Loc, Expr);
        });
      if (llvm::failed(SCResult))
        return Rewriter.notifyMatchFailure(Op, "clang evaluation failed: " +
                                               ErrorMsg);
      if (!IsIdentity)
        return Rewriter.notifyMatchFailure(Op, "store implements unit match");
    }

    mlir::Region* Selected = selectOverload(Op, StoreAltT, [&] {
      return getLiteralCppTypename(Op.getLoc(), StoreAltT);
    });
    if (!Selected)
      return Rewriter.notifyMatchFailure(Op, "overload cannot be selected");

    Rewriter.inlineBlockBefore(&Selected->front(), Op, Store);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }
};

// Collect the objects that the root of V is made of.
void collectRootObjects(mlir::Value V,
                        llvm::SmallPtrSetImpl<mlir::Value>& Objects) {
  mlir::Value Root = schir_common::getReadFromRoot(V);
  if (!Objects.insert(Root).second)
    return;
  if (auto Lift = Root.getDefiningOp<nbdl_spec::LiftStoreOp>())
    collectRootObjects(Lift.getValue(), Objects);
  else if (auto Compose = Root.getDefiningOp<nbdl_spec::StoreComposeOp>())
    for (mlir::Value Operand : Compose->getOperands())
      collectRootObjects(Operand, Objects);
}

// Return true if Op or an operation nested in it may mutate an object
// in RootObjects.
bool mayMutateRoot(mlir::Operation& Op,
                   llvm::SmallPtrSetImpl<mlir::Value> const& RootObjects) {
  return Op.walk([&](mlir::Operation* Nested) {
    // Assume that a visit of a closure mutates every root.
    auto Visit = dyn_cast<nbdl_spec::VisitOp>(Nested);
    if (Visit && isClosureType(Visit.getFn().getType()))
      return mlir::WalkResult::interrupt();
    auto Access = dyn_cast<schir_common::ValueAccess>(Nested);
    if (!Access)
      return mlir::WalkResult::advance();
    for (mlir::OpOperand& Operand : Nested->getOpOperands()) {
      if (!Access.isMutated(Operand))
        continue;
      llvm::SmallPtrSet<mlir::Value, 4> Objects;
      collectRootObjects(Operand.get(), Objects);
      if (llvm::any_of(Objects, [&](mlir::Value Object) {
            return RootObjects.contains(Object);
          }))
        return mlir::WalkResult::interrupt();
    }
    return mlir::WalkResult::advance();
  }).wasInterrupted();
}

// Replace a match of a node with its overload for the alternative that an
// enclosing overload of a match of the same node selected.
struct FoldSelectedMatch : OpRewriteSchirClang<nbdl_spec::MatchOp> {
  using Base::Base;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (Op->getParentOfType<nbdl_spec::DefineMatchFnOp>())
      return Rewriter.notifyMatchFailure(Op, "match is in a match-fn");
    mlir::FailureOr<nbdl_spec::RootedPath> Node =
      nbdl_spec::resolveMatchedPath(Op);
    if (llvm::failed(Node))
      return Rewriter.notifyMatchFailure(Op, "node path is not resolved");
    llvm::SmallPtrSet<mlir::Value, 4> RootObjects;
    collectRootObjects(Node->Root, RootObjects);

    // Walk up the enclosing overloads checking the operations before each.
    mlir::Operation* Cur = Op;
    while (true) {
      mlir::Block* Body = Cur->getBlock();
      for (mlir::Operation& Prev :
           llvm::make_range(Body->begin(), Cur->getIterator()))
        if (mayMutateRoot(Prev, RootObjects))
          return Rewriter.notifyMatchFailure(Op, "node may be mutated");
      mlir::Operation* Parent = Cur->getParentOp();
      if (auto Match = dyn_cast<nbdl_spec::MatchOp>(Parent)) {
        if (mlir::Type AltT = getSelectedAlt(Match, *Body, *Node))
          return fold(Op, Body->getArgument(0), AltT, Rewriter);
      } else if (!isa<nbdl_spec::MatchIfOp, nbdl_spec::ScopeOp>(Parent)) {
        return Rewriter.notifyMatchFailure(Op, "no overload selects the node");
      }
      Cur = Parent;
    }
  }

  // Get the single alternative of the argument of Overload if Match
  // selects it from Node or return null.
  static mlir::Type getSelectedAlt(nbdl_spec::MatchOp Match,
                                   mlir::Block& Overload,
                                   nbdl_spec::RootedPath Node) {
    if (Overload.getNumArguments() != 1)
      return {};
    mlir::Type AltT = getSingleAlt(Overload.getArgument(0));
    if (!AltT)
      return {};
    mlir::FailureOr<nbdl_spec::RootedPath> Matched =
      nbdl_spec::resolveMatchedPath(Match);
    if (llvm::failed(Matched) || Matched->Root != Node.Root ||
        Matched->Path != Node.Path)
      return {};
    return AltT;
  }

  // Inline the overload of Op for AltT with Arg as its argument.
  llvm::LogicalResult fold(nbdl_spec::MatchOp Op, mlir::Value Arg,
                           mlir::Type AltT,
                           mlir::PatternRewriter& Rewriter) const {
    mlir::Region* Selected = selectOverload(Op, AltT, [&] {
      return getLiteralCppTypename(Op.getLoc(), AltT);
    });
    if (!Selected || Selected->getNumArguments() != 1)
      return Rewriter.notifyMatchFailure(Op, "overload cannot be selected");
    Rewriter.inlineBlockBefore(&Selected->front(), Op, Arg);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }
};
} // namespace

void nbdl_spec::flatten::populateMatchPatterns(mlir::RewritePatternSet& PS,
                                               SchirClangMutex* SCM) {
  mlir::MLIRContext* Ctx = PS.getContext();
  PS.add<InlineMatch>(SCM, Ctx);
  PS.add<FoldSelectedMatch>(SCM, Ctx, mlir::PatternBenefit(2));
}

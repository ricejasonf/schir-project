// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Simplify and check loops.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/BitVector.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallVector.h>
#include <mlir/IR/PatternMatch.h>

using llvm::dyn_cast;
using nbdl_spec::getSingleAltT;
using nbdl_spec::needsResolveT;
using namespace nbdl_spec::flatten;

namespace {
// Return true if Name is the name of a match-fn in the module of Op.
bool isMatchFnName(mlir::Operation* Op, mlir::FlatSymbolRefAttr Name) {
  auto M = Op->getParentOfType<mlir::ModuleOp>();
  return M && M.lookupSymbol<nbdl_spec::DefineMatchFnOp>(Name);
}

// Return true if V may be from the name of a match-fn, a closure, or a parameter
// of a match-fn or closure.
bool mayBecomeCallee(mlir::Value V) {
  V = nbdl_spec::lookThroughLoopArgs(V);
  auto Arg = dyn_cast<mlir::BlockArgument>(V);
  mlir::Operation* Owner = Arg ? Arg.getOwner()->getParentOp()
                               : V.getDefiningOp();
  if (auto FN = dyn_cast<nbdl_spec::FuncNameOp>(Owner))
    return isMatchFnName(FN, FN.getNameAttr());
  if (isa<nbdl_spec::DefineMatchFnOp, nbdl_spec::ClosureOp,
          nbdl_spec::ReturnClosureOp>(Owner))
    return true;
  if (!isa<nbdl_spec::MatchLike, nbdl_spec::LiftStoreOp,
           nbdl_spec::GetParentOp, nbdl_spec::GetRootOp>(Owner))
    return false;
  return llvm::any_of(Owner->getOperands(), mayBecomeCallee);
}

// Return true if the flatten pass may inline a visit.
bool mayInlineVisit(nbdl_spec::VisitOp Op) {
  if (Op.getSfinae() || Op.getValidCppCrossMap())
    return false;
  if (Op.lookupMatchFn() || isClosureType(Op.getFn().getType()))
    return true;
  if (Op.lookupCallee())
    return false;
  mlir::Type T = Op.getFn().getType();
  if (mlir::Type AltT = getSingleAltT(T))
    T = AltT;
  if (auto FT = dyn_cast<nbdl_spec::FuncNameType>(T))
    return isMatchFnName(Op, FT.getName());
  return needsResolveT(T) && mayBecomeCallee(Op.getFn());
}

// Return true if no visit within a loop may be inlined so
// no visit may become another continue of the loop.
bool isSettledLoop(nbdl_spec::LoopOp Loop) {
  return !Loop.walk([](nbdl_spec::VisitOp V) {
    return mayInlineVisit(V) ? mlir::WalkResult::interrupt()
                             : mlir::WalkResult::advance();
  }).wasInterrupted();
}

// Get the name of a function name, struct name, or member name
// or a null attribute if V is none of them.
mlir::Attribute getNameAttr(mlir::Value V) {
  if (nbdl_spec::FuncNameOp FN = nbdl_spec::getFuncName(V))
    return FN.getNameAttr();
  V = nbdl_spec::lookThroughLoopArgs(V);
  if (auto Op = V.getDefiningOp<nbdl_spec::LiftStoreOp>())
    V = nbdl_spec::lookThroughLoopArgs(Op.getValue());
  if (auto MN = V.getDefiningOp<nbdl_spec::MemberNameOp>())
    return mlir::TypeAttr::get(MN.getType());
  if (auto SN = V.getDefiningOp<nbdl_spec::StructNameOp>())
    return SN.getNameAttr();
  return {};
}

// Return true if a value is the name of a function-like.
bool isNameType(mlir::Type T) {
  if (mlir::Type AltT = getSingleAltT(T))
    T = AltT;
  return isa<nbdl_spec::FuncNameType, nbdl_spec::MemberNameType,
             nbdl_spec::StructNameType, nbdl_spec::ClosureType>(T);
}

// Return true if every continue of a loop passes a value to the
// block argument that is the same in every iteration. (ie the block
// argument itself, the initial value, the same name, or the same closure.)
bool isInvariantLoopArg(nbdl_spec::LoopOp Loop, mlir::BlockArgument Arg,
                        llvm::ArrayRef<nbdl_spec::ContinueOp> Continues) {
  mlir::Value Init = Loop.getInits()[Arg.getArgNumber()];
  mlir::Attribute InitName = getNameAttr(Init);
  bool IsName = isNameType(Arg.getType());
  return llvm::all_of(Continues, [&](nbdl_spec::ContinueOp C) {
    mlir::Value V = C.getArgs()[Arg.getArgNumber()];
    return V == Arg || V == Init ||
           (InitName && getNameAttr(V) == InitName) ||
           (IsName && nbdl_spec::lookThroughLoopArgs(V) ==
                      nbdl_spec::lookThroughLoopArgs(Init));
  });
}

// Inline the body of a loop with no continues or remove each block
// argument of a loop that is invariant. Return failure if nothing
// changes.
llvm::LogicalResult simplifyLoop(nbdl_spec::LoopOp Loop,
                                 mlir::RewriterBase& Rewriter) {
  llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues = getContinues(Loop);
  mlir::Block& Body = Loop.getBody().front();
  if (Continues.empty()) {
    // The body has its own terminator that replaces the loop.
    Rewriter.inlineBlockBefore(&Body, Loop, Loop.getInits());
    Rewriter.eraseOp(Loop);
    return llvm::success();
  }

  llvm::BitVector Invariant(Body.getNumArguments());
  for (mlir::BlockArgument Arg : Body.getArguments())
    Invariant[Arg.getArgNumber()] =
      isInvariantLoopArg(Loop, Arg, Continues);
  if (Invariant.none())
    return llvm::failure();

  for (int I = Invariant.find_last(); I >= 0; I = Invariant.find_prev(I)) {
    Rewriter.replaceAllUsesWith(Body.getArgument(I), Loop.getInits()[I]);
    Rewriter.modifyOpInPlace(Loop, [&] { Loop.getInitsMutable().erase(I); });
    for (nbdl_spec::ContinueOp C : Continues)
      Rewriter.modifyOpInPlace(C, [&] { C.getArgsMutable().erase(I); });
  }
  Rewriter.modifyOpInPlace(Loop, [&] { Body.eraseArguments(Invariant); });
  return llvm::success();
}

// Simplify a loop once no visit within it may become a continue.
struct SimplifySettledLoop : mlir::OpRewritePattern<nbdl_spec::LoopOp> {
  using mlir::OpRewritePattern<nbdl_spec::LoopOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::LoopOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (!isSettledLoop(Op))
      return Rewriter.notifyMatchFailure(Op, "loop may get a continue");
    return simplifyLoop(Op, Rewriter);
  }
};

// Return true if a path through the block may end the loop without
// continuing it or a loop within it (ie a branch through match
// operations and loops has a base case or continues a parent loop.)
bool hasLoopExit(mlir::Block& Block, nbdl_spec::LoopOp Loop) {
  if (Block.empty())
    return true;
  mlir::Operation* Terminator = &Block.back();
  if (auto Continue = dyn_cast<nbdl_spec::ContinueOp>(Terminator))
    return Continue.getLoop()->isProperAncestor(Loop);
  if (!isa<nbdl_spec::MatchOp, nbdl_spec::MatchIfOp,
           nbdl_spec::LoopOp>(Terminator))
    return true;
  return llvm::any_of(Terminator->getRegions(), [&](mlir::Region& R) {
    return R.empty() || hasLoopExit(R.front(), Loop);
  });
}

} // namespace

void nbdl_spec::flatten::populateLoopPatterns(mlir::RewritePatternSet& PS) {
  PS.add<SimplifySettledLoop>(PS.getContext());
}

llvm::LogicalResult
nbdl_spec::flatten::checkLoops(mlir::Operation* Root) {
  bool HasError = false;
  Root->walk([&](nbdl_spec::LoopOp Loop) {
    llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues =
      getContinues(Loop);
    for (mlir::BlockArgument Arg : Loop.getBody().getArguments()) {
      // A compile time value cannot be carried.
      if (!isNameType(Arg.getType()))
        continue;
      for (nbdl_spec::ContinueOp C : Continues) {
        if (isInvariantLoopArg(Loop, Arg, C))
          continue;
        C.emitError("recursive visit must pass the same function, "
                    "member name, or closure as argument ")
          << Arg.getArgNumber();
        HasError = true;
      }
    }
  });
  if (HasError)
    return llvm::failure();

  Root->walk([&](nbdl_spec::LoopOp Loop) {
    if (!hasLoopExit(Loop.getBody().front(), Loop)) {
      Loop.emitError("recursive visit has no base case "
                     "(ie every branch continues a loop)");
      HasError = true;
    }
  });
  return llvm::failure(HasError);
}

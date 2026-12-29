// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Move each member that an init function defines to its struct.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SetVector.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/IR/OperationSupport.h>
#include <mlir/IR/PatternMatch.h>
#include <mlir/Transforms/RegionUtils.h>

using llvm::dyn_cast;
using nbdl_spec::needsResolve;
using namespace nbdl_spec::flatten;

namespace {
// Return true if Op is in the body of its struct.
bool isStructMember(nbdl_spec::DefineMemberOp Op) {
  return isa<nbdl_spec::DefineStructOp>(Op->getParentOp());
}

// Get the struct whose init function contains Op or null if there is none.
nbdl_spec::DefineStructOp getStructOfInitFn(mlir::Operation* Op) {
  auto Fn = Op->getParentOfType<mlir::func::FuncOp>();
  auto Module = Op->getParentOfType<mlir::ModuleOp>();
  if (!Fn || !Module)
    return {};
  for (auto Def : Module.getOps<nbdl_spec::DefineStructOp>())
    if (Def.getInitFn() == Fn.getSymName())
      return Def;
  return {};
}

// Return true if the init args of Op use a value defined outside of them.
bool usesLocalValue(nbdl_spec::DefineMemberOp Op) {
  llvm::SetVector<mlir::Value> Values;
  mlir::getUsedValuesDefinedAbove(Op->getRegions(), Values);
  return !Values.empty();
}

// Get the nearest match enclosing Op whose store or overloads are not
// resolved or null if there is none.
nbdl_spec::MatchOp getUnresolvedMatch(mlir::Operation* Op) {
  for (auto Match = Op->getParentOfType<nbdl_spec::MatchOp>(); Match;
       Match = Match->getParentOfType<nbdl_spec::MatchOp>())
    if (needsResolve(Match.getStore()) ||
        llvm::any_of(Match.getOverloads(), [](mlir::Region& Overload) {
          return llvm::any_of(Overload.getArguments(), needsResolve);
        }))
      return Match;
  return {};
}

// Return true if A and B, members of the same name, have the same init args.
bool isSameMember(nbdl_spec::DefineMemberOp A, nbdl_spec::DefineMemberOp B) {
  return mlir::OperationEquivalence::isRegionEquivalentTo(
      &A.getInit(), &B.getInit(),
      mlir::OperationEquivalence::IgnoreLocations);
}

// Return true if the store of Op is the struct that its function inits or
// fail if the path of the store is not resolved.
mlir::FailureOr<bool> isStoreOfInitFn(nbdl_spec::DefineMemberOp Op) {
  mlir::FailureOr<nbdl_spec::RootedPath> Path = nbdl_spec::resolveStorePath(
      Op, nbdl_spec::lookThroughLoopArgs(Op.getSelf()), /*Diagnose=*/false);
  if (llvm::failed(Path))
    return mlir::failure();
  auto Fn = Op->getParentOfType<mlir::func::FuncOp>();
  auto Lift = Path->Root.getDefiningOp<nbdl_spec::LiftStoreOp>();
  return Path->Path.isRoot() && Lift &&
         Lift.getValue() == Fn.getArgument(0);
}

// Move a member to the end of the struct of its init function or erase it
// if the struct has the same member.
struct HoistMember : mlir::OpRewritePattern<nbdl_spec::DefineMemberOp> {
  using mlir::OpRewritePattern<nbdl_spec::DefineMemberOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::DefineMemberOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (isStructMember(Op))
      return Rewriter.notifyMatchFailure(Op, "member is in its struct");
    if (isInUninlinedBody(Op))
      return Rewriter.notifyMatchFailure(Op, "member is not inlined");
    // Wait until no enclosing overload can be removed or copied.
    if (getUnresolvedMatch(Op))
      return Rewriter.notifyMatchFailure(Op, "match is not resolved");
    if (usesLocalValue(Op))
      return Rewriter.notifyMatchFailure(Op, "init args use a local value");
    nbdl_spec::DefineStructOp Def = getStructOfInitFn(Op);
    if (!Def)
      return Rewriter.notifyMatchFailure(Op, "function inits no struct");
    mlir::FailureOr<bool> IsStore = isStoreOfInitFn(Op);
    if (llvm::failed(IsStore))
      return Rewriter.notifyMatchFailure(Op, "store is not resolved");
    if (!*IsStore)
      return Rewriter.notifyMatchFailure(Op, "store is another object");

    if (nbdl_spec::DefineMemberOp Prev = Def.lookupMember(Op.getName())) {
      if (!isSameMember(Op, Prev))
        return Rewriter.notifyMatchFailure(Op, "member is already defined");
      Rewriter.eraseOp(Op);
      return llvm::success();
    }
    mlir::Block& Body = Def.getBody().front();
    Rewriter.modifyOpInPlace(Op, [&] {
      Op.getSelfMutable().assign(Def.getSelf());
    });
    Rewriter.moveOpBefore(Op, &Body, Body.end());
    return llvm::success();
  }
};

// Report why the flatten pass did not move a member to a struct.
void diagnoseMember(nbdl_spec::DefineMemberOp Op) {
  nbdl_spec::DefineStructOp Def = getStructOfInitFn(Op);
  if (!Def) {
    Op.emitError("member is not defined in the init function of a struct: ")
      << Op.getName();
    return;
  }
  if (mlir::FailureOr<bool> IsStore = isStoreOfInitFn(Op);
      llvm::succeeded(IsStore) && !*IsStore) {
    Op.emitError("member must be defined on the struct of the init "
                 "function: ") << Op.getName();
    return;
  }
  if (usesLocalValue(Op)) {
    Op.emitError("init args of a member cannot use a value of the init "
                 "function: ") << Op.getName();
    return;
  }
  if (nbdl_spec::DefineMemberOp Prev = Def.lookupMember(Op.getName());
      Prev && !isSameMember(Op, Prev)) {
    Op.emitError("member is defined more than once in different ways: ")
      .append(Op.getName())
      .attachNote(Prev.getLoc()) << "the other definition is here";
    return;
  }
  mlir::InFlightDiagnostic Diag =
    Op.emitError("unable to resolve the definition of member: ")
      << Op.getName();
  if (nbdl_spec::MatchOp Match = getUnresolvedMatch(Op))
    Diag.attachNote(Match.getLoc()) << "the enclosing match is here";
}
} // namespace

void nbdl_spec::flatten::populateMemberPatterns(mlir::RewritePatternSet& PS) {
  PS.add<HoistMember>(PS.getContext());
}

llvm::LogicalResult
nbdl_spec::flatten::checkMembers(mlir::Operation* Root) {
  bool HasError = false;
  // Report copies of a member once.
  llvm::DenseSet<mlir::Location> Reported;
  Root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Op) {
    // Ignore a closure since one that is not inlined is diagnosed elsewhere.
    if (isa<nbdl_spec::DefineMatchFnOp, nbdl_spec::ClosureOp>(Op))
      return mlir::WalkResult::skip();
    auto Member = dyn_cast<nbdl_spec::DefineMemberOp>(Op);
    if (!Member || isStructMember(Member))
      return mlir::WalkResult::advance();
    HasError = true;
    if (Reported.insert(Member.getLoc()).second)
      diagnoseMember(Member);
    return mlir::WalkResult::skip();
  });
  return llvm::failure(HasError);
}

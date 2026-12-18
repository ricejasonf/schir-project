// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Resolve the paths, parents, and roots of stores.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/Twine.h>
#include <mlir/IR/IRMapping.h>
#include <mlir/IR/PatternMatch.h>
#include <mlir/Transforms/GreedyPatternRewriteDriver.h>
#include <utility>

using llvm::dyn_cast;
using namespace nbdl_spec::flatten;

namespace {
// Match the store that a match on a store_compose forwards to
// (ie its rhs if the key types differ) as the C++ store_composite does.
struct ForwardStoreComposeMatch : mlir::OpRewritePattern<nbdl_spec::MatchOp> {
  using mlir::OpRewritePattern<nbdl_spec::MatchOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (nbdl_spec::getMatchPath(Op))
      return Rewriter.notifyMatchFailure(Op, "match is a path match");
    mlir::Value Store = nbdl_spec::lookThroughStoreCompose(Op.getStore(),
                                                           Op.getKey());
    if (!Store || Store == Op.getStore())
      return Rewriter.notifyMatchFailure(Op, "match is not forwarded");
    Rewriter.modifyOpInPlace(Op, [&] { Op.getStoreMutable().assign(Store); });
    return llvm::success();
  }
};

// Expand a match whose key is a path into a nested match for each key
// once its store is known to be the root of the path.
struct ExpandMatchPath : mlir::OpRewritePattern<nbdl_spec::MatchOp> {
  using mlir::OpRewritePattern<nbdl_spec::MatchOp>::OpRewritePattern;

  // Build the nested matches of a path match at the insertion point.
  class Builder {
    nbdl_spec::MatchOp Op;
    mlir::PatternRewriter& Rewriter;
    mlir::MLIRContext* Ctx;
    mlir::Location Loc;
    mlir::Value Root;

  public:
    Builder(nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter)
      : Op(Op), Rewriter(Rewriter), Ctx(Op.getContext()),
        Loc(Op.getLoc()), Root(Op.getStore())
    {
      // Expand the path from the store that a store_compose is a view of.
      while (auto Compose = Root.getDefiningOp<nbdl_spec::StoreComposeOp>())
        Root = Compose.getRhs();
    }

    // Build the matches of the path from the root to its node.
    void build() {
      buildKeys(Root, getKeys(nbdl_spec::getMatchPath(Op)),
                [&](mlir::Value Node) { buildThen(Node); });
    }

  private:
    using Continuation = llvm::function_ref<void(mlir::Value)>;

    // Get the keys of Path from the root (none for the root itself).
    static llvm::ArrayRef<mlir::TypeAttr> getKeys(nbdl_spec::PathType Path) {
      if (Path.isRoot())
        return {};
      return Path.getKeys();
    }

    // Match each of Keys from Store and call Cont with the node.
    void buildKeys(mlir::Value Store, llvm::ArrayRef<mlir::TypeAttr> Keys,
                   Continuation Cont) {
      if (Keys.empty())
        return Cont(Store);
      mlir::Type Key = Keys.front().getValue();
      auto Next = [&](mlir::Value Child) {
        buildKeys(Child, Keys.drop_front(), Cont);
      };
      if (auto Name = dyn_cast<nbdl_spec::MemberNameType>(Key)) {
        buildMatch(Store, {}, nbdl_spec::StoreType::get(Ctx),
                   [&](mlir::Value Matched) {
          mlir::Value KeyVal = nbdl_spec::MemberNameOp::create(
              Rewriter, Loc, Name, Name.getName());
          Next(nbdl_spec::GetOp::create(Rewriter, Loc,
              nbdl_spec::StoreType::get(Ctx), Matched, KeyVal));
        });
      } else if (auto Tag = dyn_cast<nbdl_spec::TagType>(Key)) {
        mlir::Value KeyVal = nbdl_spec::TagOp::create(Rewriter, Loc, Tag);
        buildMatch(Store, KeyVal, nbdl_spec::StoreType::get(Ctx), Next);
      } else if (auto Match = dyn_cast<nbdl_spec::MatchType>(Key)) {
        buildMatch(Store, {}, nbdl_spec::StoreType::get(Ctx,
                       llvm::ArrayRef<mlir::TypeAttr>(Match.getType())),
                   Next, /*HasElse=*/true);
      } else {
        // Match the nested path from the root to get the key.
        auto Nested = cast<nbdl_spec::PathType>(Key);
        buildKeys(Root, getKeys(Nested), [&](mlir::Value KeyStore) {
          buildMatch(KeyStore, {}, nbdl_spec::StoreType::get(Ctx),
                     [&](mlir::Value KeyVal) {
            buildMatch(Store, KeyVal, nbdl_spec::StoreType::get(Ctx), Next);
          });
        });
      }
    }

    // Build a match of Store with an overload of ArgT that calls Cont
    // and optionally a catch-all overload with a copy of the else.
    void buildMatch(mlir::Value Store, mlir::Value Key, mlir::Type ArgT,
                    Continuation Cont, bool HasElse = false) {
      mlir::OpBuilder::InsertionGuard Guard(Rewriter);
      auto Match = nbdl_spec::MatchOp::create(Rewriter, Loc, Store, Key,
                                              HasElse ? 2 : 1);
      mlir::Block* Body = Rewriter.createBlock(&Match.getOverloads()[0], {},
                                               {ArgT}, {Loc});
      Cont(Body->getArgument(0));
      if (HasElse)
        buildElse(Match.getOverloads()[1]);
    }

    // Build a copy of the then overload that receives the node.
    void buildThen(mlir::Value Node) {
      mlir::Block& Then = Op.getOverloads().front().front();
      mlir::IRMapping Mapping;
      Mapping.map(Then.getArgument(0), Node);
      for (mlir::Operation& ThenOp : Then)
        Rewriter.clone(ThenOp, Mapping);
    }

    // Build a catch-all overload in Region with a copy of the else
    // that receives the nbdl::not_matched tag.
    void buildElse(mlir::Region& Region) {
      Rewriter.createBlock(&Region, {}, {nbdl_spec::StoreType::get(Ctx)},
                           {Loc});
      auto NotMatchedT = nbdl_spec::TagType::get(Ctx, mlir::TypeAttr::get(
          nbdl_spec::CppType::get(Ctx, "nbdl::not_matched")));
      mlir::Block& Else = Op.getOverloads().back().front();
      mlir::IRMapping Mapping;
      Mapping.map(Else.getArgument(0),
                  nbdl_spec::TagOp::create(Rewriter, Loc, NotMatchedT));
      for (mlir::Operation& ElseOp : Else)
        Rewriter.clone(ElseOp, Mapping);
    }
  };

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::MatchOp Op, mlir::PatternRewriter& Rewriter) const override {
    nbdl_spec::PathType Path = nbdl_spec::getMatchPath(Op);
    if (!Path)
      return Rewriter.notifyMatchFailure(Op, "match is not a path match");
    if (!Path.isResolved())
      return Rewriter.notifyMatchFailure(Op, "path is not resolved");
    if (Op->getParentOfType<nbdl_spec::DefineMatchFnOp>())
      return Rewriter.notifyMatchFailure(Op, "path match is in a match-fn");
    if (Op.getOverloads().size() != 2)
      return Rewriter.notifyMatchFailure(Op,
          "expecting a then and an else overload");
    mlir::FailureOr<nbdl_spec::RootedPath> StorePath =
      nbdl_spec::resolveStorePath(Op, Op.getStore(), /*Diagnose=*/false);
    if (llvm::failed(StorePath) || !StorePath->Path.isRoot())
      return Rewriter.notifyMatchFailure(Op, "store is not a known root");
    Builder(Op, Rewriter).build();
    mlir::Operation* Key = Op.getKey().getDefiningOp();
    Rewriter.eraseOp(Op);
    // Erase the get_path or tag of the key since it does not translate to C++.
    if (Key && Key->use_empty())
      Rewriter.eraseOp(Key);
    return llvm::success();
  }
};

// Replace the parent of a store with the value in scope that it is.
struct ResolveGetParent : mlir::OpRewritePattern<nbdl_spec::GetParentOp> {
  using mlir::OpRewritePattern<nbdl_spec::GetParentOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::GetParentOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    mlir::Value Parent = nbdl_spec::getParentStore(Op.getStore());
    if (!Parent)
      return Rewriter.notifyMatchFailure(Op, "parent is not known");
    Rewriter.replaceOp(Op, Parent);
    return llvm::success();
  }
};

// Replace the result of `get_root` with the value from the `lift_store`.
struct ResolveGetRoot : mlir::OpRewritePattern<nbdl_spec::GetRootOp> {
  using mlir::OpRewritePattern<nbdl_spec::GetRootOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::GetRootOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    mlir::Value Root = nbdl_spec::getRootStore(Op.getStore());
    if (!Root)
      return Rewriter.notifyMatchFailure(Op, "root is not known");
    Rewriter.replaceOp(Op, Root);
    return llvm::success();
  }
};

// Set the result type of a get_path outside of a match-fn
// to the path of its store once it resolves.
struct ResolveGetPath : mlir::OpRewritePattern<nbdl_spec::GetPathOp> {
  using mlir::OpRewritePattern<nbdl_spec::GetPathOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::GetPathOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (Op.getType().isResolved())
      return Rewriter.notifyMatchFailure(Op, "path already resolved");
    if (Op->getParentOfType<nbdl_spec::DefineMatchFnOp>())
      return Rewriter.notifyMatchFailure(Op, "path is in a match-fn");
    mlir::FailureOr<nbdl_spec::RootedPath> Path =
      nbdl_spec::resolveStorePath(Op, Op.getStore(), /*Diagnose=*/false);
    if (llvm::failed(Path))
      return Rewriter.notifyMatchFailure(Op, "path is not resolved");
    Rewriter.modifyOpInPlace(Op, [&] { Op.getResult().setType(Path->Path); });
    return llvm::success();
  }
};

// Return the store_compose that V is a cast of or null.
nbdl_spec::StoreComposeOp getStoreCompose(mlir::Value V) {
  while (isa_and_nonnull<nbdl_spec::LiftStoreOp, nbdl_spec::UnwrapOp,
                         nbdl_spec::ConstOp>(V.getDefiningOp()))
    V = V.getDefiningOp()->getOperand(0);
  return V.getDefiningOp<nbdl_spec::StoreComposeOp>();
}

// Return the struct_name that V is a lift of or null.
nbdl_spec::StructNameOp getStructNameOp(mlir::Value V) {
  V = nbdl_spec::lookThroughLoopArgs(V);
  if (auto Op = V.getDefiningOp<nbdl_spec::LiftStoreOp>())
    V = nbdl_spec::lookThroughLoopArgs(Op.getValue());
  return V.getDefiningOp<nbdl_spec::StructNameOp>();
}
} // namespace

void nbdl_spec::flatten::populateStorePathPatterns(
    mlir::RewritePatternSet& PS) {
  mlir::MLIRContext* Ctx = PS.getContext();
  PS.add<ForwardStoreComposeMatch>(Ctx);
  PS.add<ResolveGetParent>(Ctx);
  PS.add<ResolveGetRoot>(Ctx);
  PS.add<ResolveGetPath>(Ctx);
  PS.add<ExpandMatchPath>(Ctx, mlir::PatternBenefit(0));
}

llvm::LogicalResult
nbdl_spec::flatten::resolveStoreParents(mlir::Operation* Root) {
  // Do not touch any other operation (e.g. erase a dead closure.)
  llvm::SmallVector<mlir::Operation*, 8> Ops;
  Root->walk([&](mlir::Operation* Op) {
    if (isa<nbdl_spec::MatchOp, nbdl_spec::GetParentOp,
            nbdl_spec::GetRootOp>(Op))
      Ops.push_back(Op);
  });
  mlir::RewritePatternSet PS(Root->getContext());
  PS.add<ForwardStoreComposeMatch, ResolveGetParent, ResolveGetRoot>(
      Root->getContext());
  mlir::GreedyRewriteConfig Config;
  Config.setStrictness(mlir::GreedyRewriteStrictness::ExistingAndNewOps);
  return mlir::applyOpPatternsGreedily(Ops, std::move(PS), Config);
}

llvm::LogicalResult
nbdl_spec::flatten::checkStoreParents(mlir::Operation* Root) {
  bool HasError = false;
  Root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Op) {
    if (isa<nbdl_spec::DefineMatchFnOp>(Op))
      return mlir::WalkResult::skip();
    // Ignore a closure since one that is not inlined is diagnosed elsewhere.
    if (!isa<nbdl_spec::MatchLike, nbdl_spec::ClosureOp>(Op)) {
      for (mlir::Region& R : Op->getRegions()) {
        if (R.empty() || llvm::none_of(R.getArgumentTypes(),
              [](mlir::Type T) { return isa<nbdl_spec::StoreType>(T); }))
          continue;
        Op->emitError("block argument of store type must be introduced "
                      "by a match operation");
        HasError = true;
      }
    }

    if (!isa<nbdl_spec::GetParentOp, nbdl_spec::GetRootOp>(Op))
      return mlir::WalkResult::advance();
    llvm::StringRef What = isa<nbdl_spec::GetParentOp>(Op) ? "parent" : "root";
    // Diagnose the store that resolving stops at.
    mlir::Value Store = Op->getOperand(0);
    if (isa<nbdl_spec::GetParentOp>(Op))
      nbdl_spec::getParentStore(Store, &Store);
    else
      nbdl_spec::getRootStore(Store, &Store);
    auto Arg = dyn_cast<mlir::BlockArgument>(Store);
    if (auto Loop = Arg ? dyn_cast<nbdl_spec::LoopOp>(
                              Arg.getOwner()->getParentOp())
                        : nbdl_spec::LoopOp()) {
      mlir::InFlightDiagnostic Diag = Op->emitError(
          What + " of store cannot be resolved in recursive context");
      // Point at each recursive visit that passes a different store.
      mlir::Value Init = Loop.getInits()[Arg.getArgNumber()];
      for (nbdl_spec::ContinueOp C : getContinues(Loop)) {
        mlir::Value V = C.getArgs()[Arg.getArgNumber()];
        if (V != Arg && V != Init)
          Diag.attachNote(C.getLoc()) << "the recursive visit is here";
      }
    } else if (Store.getDefiningOp<nbdl_spec::LiftStoreOp>())
      Op->emitError("root store has no parent");
    else
      Op->emitError("unable to resolve the ") << What << " of a store";
    HasError = true;
    return mlir::WalkResult::advance();
  });
  return llvm::failure(HasError);
}

llvm::LogicalResult
nbdl_spec::flatten::checkMatchPaths(mlir::Operation* Root) {
  bool HasError = false;
  Root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Op) {
    if (isa<nbdl_spec::DefineMatchFnOp>(Op))
      return mlir::WalkResult::skip();
    auto Match = dyn_cast<nbdl_spec::MatchOp>(Op);
    if (!Match || !nbdl_spec::getMatchPath(Match))
      return mlir::WalkResult::advance();
    HasError = true;
    mlir::FailureOr<nbdl_spec::RootedPath> StorePath =
      nbdl_spec::resolveStorePath(Match, Match.getStore(), /*Diagnose=*/true);
    if (llvm::succeeded(StorePath))
      Match.emitError("match-path expecting root store");
    return mlir::WalkResult::advance();
  });
  return llvm::failure(HasError);
}

llvm::LogicalResult
nbdl_spec::flatten::resolveStorePaths(mlir::Operation* Root) {
  bool HasError = false;
  // Report copies of a get_path once.
  llvm::DenseSet<mlir::Location> Reported;
  Root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Op) {
    if (isa<nbdl_spec::DefineMatchFnOp>(Op))
      return mlir::WalkResult::skip();
    auto GetPath = dyn_cast<nbdl_spec::GetPathOp>(Op);
    if (!GetPath || GetPath.getType().isResolved())
      return mlir::WalkResult::advance();
    bool Diagnose = !Reported.contains(GetPath.getLoc());
    mlir::FailureOr<nbdl_spec::RootedPath> Path =
      nbdl_spec::resolveStorePath(GetPath, GetPath.getStore(), Diagnose);
    if (llvm::failed(Path)) {
      Reported.insert(GetPath.getLoc());
      HasError = true;
    }
    else
      GetPath.getResult().setType(Path->Path);
    return mlir::WalkResult::advance();
  });
  return llvm::failure(HasError);
}

llvm::LogicalResult
nbdl_spec::flatten::checkStoreComposeEscapes(mlir::Operation* Root) {
  bool HasError = false;
  // Report copies of a match-fn body once.
  llvm::DenseSet<std::pair<mlir::Location, mlir::Location>> Reported;
  auto Check = [&](mlir::Operation* Op, mlir::ValueRange Operands) {
    for (mlir::Value V : Operands) {
      nbdl_spec::StoreComposeOp Compose = getStoreCompose(V);
      if (!Compose)
        continue;
      HasError = true;
      if (!Reported.insert({Op->getLoc(), Compose.getLoc()}).second)
        continue;
      Op->emitError("store-compose result cannot be returned or stored")
        .attachNote(Compose.getLoc()) << "the store-compose is here";
    }
  };
  Root->walk([&](mlir::Operation* Op) {
    if (isa<nbdl_spec::ReturnOp, nbdl_spec::ContOp,
            nbdl_spec::ConstructOp>(Op))
      Check(Op, Op->getOperands());
    else if (auto Assign = dyn_cast<nbdl_spec::AssignOp>(Op))
      Check(Op, Assign.getSrc());
    else if (auto Visit = dyn_cast<nbdl_spec::VisitOp>(Op)) {
      mlir::Value Fn = Visit.getFn();
      if (nbdl_spec::getReturnClosure(Fn) || getStructNameOp(Fn))
        Check(Op, Visit.getArgs());
    }
  });
  return llvm::failure(HasError);
}

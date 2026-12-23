// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Resolve listen and notify operations to notify handlers.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/Twine.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/IR/PatternMatch.h>
#include <memory>
#include <string>

using llvm::dyn_cast;
using nbdl_spec::getSingleAlt;
using nbdl_spec::getSingleAltT;
using nbdl_spec::needsResolveT;
using namespace nbdl_spec::flatten;

namespace {
// Get the exact type of a message that is a raw value or a store with a
// single alternative or null if it is not known.
mlir::Type getMessageType(mlir::Value Message) {
  mlir::Type T = Message.getType();
  if (isa<nbdl_spec::StoreType>(T))
    return getSingleAltT(T);
  if (needsResolveT(T))
    return {};
  return T;
}

// Get the struct type of the root of a store or null if the root is not
// a single known struct.
nbdl_spec::StructType getRootStructType(mlir::Value Store) {
  if (mlir::Value Root = nbdl_spec::getRootStore(Store))
    return dyn_cast_or_null<nbdl_spec::StructType>(getSingleAlt(Root));
  return {};
}

// Return true if another library defines the struct type T.
bool isImportedStruct(mlir::Operation* From, nbdl_spec::StructType T) {
  nbdl_spec::StructLike Def = nbdl_spec::lookupStructLike(From, T);
  return Def && Def->hasAttr(nbdl_spec::ImportedAttrName);
}

// Get the function type of the notify handler of a root and a message type.
mlir::FunctionType getNotifyHandlerType(nbdl_spec::StructType RootT,
                                        mlir::Type MessageT) {
  mlir::MLIRContext* Ctx = RootT.getContext();
  auto RootRefT = nbdl_spec::QualType::get(Ctx, RootT, /*IsConst=*/false,
      /*IsVolatile=*/false, nbdl_spec::RefKind::LValue);
  return mlir::FunctionType::get(Ctx, {RootRefT, MessageT}, {});
}

// Get the notify handler of a root type and a message type in the module
// of From or null if there is none.
mlir::func::FuncOp lookupNotifyHandler(mlir::Operation* From,
                                       nbdl_spec::StructType RootT,
                                       mlir::Type MessageT) {
  auto Module = From->getParentOfType<mlir::ModuleOp>();
  if (!Module)
    return {};
  mlir::FunctionType FnT = getNotifyHandlerType(RootT, MessageT);
  for (auto Fn : Module.getOps<mlir::func::FuncOp>())
    if (Fn->hasAttr(nbdl_spec::NotifyHandlerAttrName) &&
        Fn.getFunctionType() == FnT)
      return Fn;
  return {};
}

// Get the notify handler of a root type and a message type in the module
// of From creating one with no listeners at the location of From if there
// is none.
//  func.func @nbdl_notify_handler_N(%root: !nbdl.qual<RootT, lvalue_ref>,
//                                    %msg: MessageT) {
//    "nbdl.return"() : () -> ()
//  }
mlir::func::FuncOp getOrCreateNotifyHandler(mlir::Operation* From,
                                            nbdl_spec::StructType RootT,
                                            mlir::Type MessageT,
                                            mlir::RewriterBase& Rewriter) {
  if (mlir::func::FuncOp Fn = lookupNotifyHandler(From, RootT, MessageT))
    return Fn;
  auto Module = From->getParentOfType<mlir::ModuleOp>();
  // Name each handler uniquely within the translation unit.
  static unsigned HandlerId = 0;
  std::string Name;
  do {
    Name = ("nbdl_notify_handler_" + llvm::Twine(HandlerId++)).str();
  } while (Module.lookupSymbol(Name));

  mlir::Location Loc = From->getLoc();
  mlir::OpBuilder::InsertionGuard Guard(Rewriter);
  Rewriter.setInsertionPointToEnd(Module.getBody());
  mlir::FunctionType FnT = getNotifyHandlerType(RootT, MessageT);
  auto Fn = mlir::func::FuncOp::create(Rewriter, Loc, Name, FnT);
  Fn->setAttr(nbdl_spec::NotifyHandlerAttrName, Rewriter.getUnitAttr());
  Rewriter.createBlock(&Fn.getBody(), {}, FnT.getInputs(), {Loc, Loc});
  nbdl_spec::ReturnOp::create(Rewriter, Loc, mlir::ValueRange{});
  return Fn;
}

// Get the first operation enclosing a listen (up to its function) that is
// neither a scope nor a match that selects a node on the listener path or
// null if there is none. Treat a match whose node has no known path as
// such an operation.
mlir::Operation* getInvalidListenParent(nbdl_spec::ListenOp Op,
                                        nbdl_spec::RootedPath Listener) {
  for (mlir::Operation* Child = Op; mlir::Operation* Parent =
         Child->getParentOp(); Child = Parent) {
    if (isa<mlir::func::FuncOp>(Parent))
      return nullptr;
    if (isa<nbdl_spec::ScopeOp>(Parent))
      continue;
    mlir::Block* Body = Child->getBlock();
    if (!isa<nbdl_spec::MatchOp>(Parent) || Body->getNumArguments() != 1)
      return Parent;
    mlir::FailureOr<nbdl_spec::RootedPath> Node = nbdl_spec::resolveStorePath(
        Op, Body->getArgument(0), /*Diagnose=*/false);
    if (llvm::failed(Node) || Node->Root != Listener.Root ||
        !nbdl_spec::isPathPrefixExact(Node->Path, Listener.Path))
      return Parent;
  }
  return nullptr;
}

// Return true if Op is in a match-fn or closure that is not inlined.
bool isInUninlinedBody(mlir::Operation* Op) {
  return Op->getParentOfType<nbdl_spec::DefineMatchFnOp>() ||
         isInClosure(Op, /*Root=*/nullptr);
}

// Hold the root type, the listener path, and the handler of a listen.
struct ListenTarget {
  nbdl_spec::StructType RootT;
  nbdl_spec::PathType Path;
  mlir::FlatSymbolRefAttr Handler;
};

// Get the target of a listen or fail setting Reason,
// emitting an error at the listen if Diagnose is set.
mlir::FailureOr<ListenTarget> resolveListenTarget(nbdl_spec::ListenOp Op,
                                                  bool Diagnose,
                                                  llvm::StringRef& Reason) {
  mlir::FailureOr<nbdl_spec::RootedPath> Listener =
    nbdl_spec::resolveStorePath(Op, Op.getListener(), Diagnose);
  if (llvm::failed(Listener)) {
    Reason = "listener path is not resolved";
    return mlir::failure();
  }
  if (mlir::Operation* Parent = getInvalidListenParent(Op, *Listener)) {
    Reason = "listen is under a condition";
    if (Diagnose)
      Op.emitError("listen must be under only scopes and matches of nodes "
                   "on the path of its listener")
        .attachNote(Parent->getLoc()) << "the enclosing operation is here";
    return mlir::failure();
  }
  auto RootT = dyn_cast_or_null<nbdl_spec::StructType>(
      getSingleAlt(Listener->Root));
  if (!RootT) {
    Reason = "root is not a single struct";
    if (Diagnose)
      Op.emitError("the root of a listener must be a struct of a single "
                   "known type");
    return mlir::failure();
  }
  if (isImportedStruct(Op, RootT)) {
    Reason = "root is defined by another library";
    if (Diagnose)
      Op.emitError("cannot listen on a struct that another library defines: ")
        << RootT.getName().getValue();
    return mlir::failure();
  }
  auto HandlerT =
    dyn_cast<nbdl_spec::FuncNameType>(Op.getHandler().getType());
  if (!HandlerT) {
    Reason = "handler is not a func_name";
    if (Diagnose)
      Op.emitError("expecting a function name as the handler of listen");
    return mlir::failure();
  }
  return ListenTarget{RootT, Listener->Path, HandlerT.getName()};
}

// Append a listener to the notify handler of its root and message types
// and replace the listen with a noop.
struct ResolveListen : mlir::OpRewritePattern<nbdl_spec::ListenOp> {
  using mlir::OpRewritePattern<nbdl_spec::ListenOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ListenOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (isInUninlinedBody(Op))
      return Rewriter.notifyMatchFailure(Op, "listen is not inlined");
    llvm::StringRef Reason;
    mlir::FailureOr<ListenTarget> Target =
      resolveListenTarget(Op, /*Diagnose=*/false, Reason);
    if (llvm::failed(Target))
      return Rewriter.notifyMatchFailure(Op, Reason);

    mlir::func::FuncOp Handler = getOrCreateNotifyHandler(
        Op, Target->RootT, Op.getMessage(), Rewriter);
    appendListener(Rewriter, Op.getLoc(), Handler, Target->Path,
                   Target->Handler);
    Rewriter.replaceOpWithNewOp<nbdl_spec::NoOp>(Op, Op.getListener());
    return llvm::success();
  }

  // Add a scope that visits Fn with the node at Path from the root
  // and the message before the terminator of Handler.
  //  nbdl.scope {
  //    %root = "nbdl.lift_store"(%arg0)
  //    %path = "nbdl.tag"() : () -> !nbdl.path<...>
  //    "nbdl.match"(%root, %path) ({
  //    ^bb0(%node: !nbdl.store):
  //      "nbdl.visit"(@Fn, %node, %arg1)
  //    }, {
  //    ^bb0(%not_matched: !nbdl.store):
  //      "nbdl.noop"(%not_matched)
  //    })
  //  }
  static void appendListener(mlir::PatternRewriter& Rewriter,
                             mlir::Location Loc, mlir::func::FuncOp Handler,
                             nbdl_spec::PathType Path,
                             mlir::FlatSymbolRefAttr FnName) {
    mlir::MLIRContext* Ctx = Rewriter.getContext();
    mlir::Block& Body = Handler.getBody().front();
    mlir::Value RootArg = Body.getArgument(0);
    mlir::Value MessageArg = Body.getArgument(1);
    mlir::OpBuilder::InsertionGuard Guard(Rewriter);
    Rewriter.setInsertionPoint(Body.getTerminator());
    auto Scope = nbdl_spec::ScopeOp::create(
        Rewriter, Loc, std::make_unique<mlir::Region>());
    Rewriter.createBlock(&Scope.getBody());
    mlir::Value Root = nbdl_spec::LiftStoreOp::create(Rewriter, Loc, RootArg);
    mlir::Value PathKey = nbdl_spec::TagOp::create(Rewriter, Loc, Path);
    auto PathMatch = nbdl_spec::MatchOp::create(Rewriter, Loc, Root,
                                                PathKey, 2);
    buildNoopElse(Rewriter, Loc, PathMatch);
    mlir::Block* Then = Rewriter.createBlock(&PathMatch.getOverloads()[0], {},
        {nbdl_spec::StoreType::get(Ctx)}, {Loc});
    auto Fn = nbdl_spec::FuncNameOp::create(Rewriter, Loc,
        nbdl_spec::FuncNameType::get(Ctx, FnName), FnName);
    auto Visit = nbdl_spec::VisitOp::create(Rewriter, Loc,
        nbdl_spec::UnknownType::get(Ctx), Fn,
        mlir::ValueRange{Then->getArgument(0), MessageArg});
    nbdl_spec::DiscardOp::create(Rewriter, Loc, Visit.getResult());
  }

  // Build the second overload of Match as a noop of its argument.
  static void buildNoopElse(mlir::PatternRewriter& Rewriter,
                            mlir::Location Loc, nbdl_spec::MatchOp Match) {
    mlir::OpBuilder::InsertionGuard Guard(Rewriter);
    mlir::Block* Else = Rewriter.createBlock(&Match.getOverloads()[1], {},
        {nbdl_spec::StoreType::get(Rewriter.getContext())}, {Loc});
    nbdl_spec::NoOp::create(Rewriter, Loc, Else->getArgument(0));
  }
};

// Replace a notify with a visit on the notify handler of the type of the
// root of its subject and the type of its message passing the root as
// mutable.
struct ResolveNotify : mlir::OpRewritePattern<nbdl_spec::NotifyOp> {
  using mlir::OpRewritePattern<nbdl_spec::NotifyOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::NotifyOp Op, mlir::PatternRewriter& Rewriter) const override {
    if (isInUninlinedBody(Op))
      return Rewriter.notifyMatchFailure(Op, "notify is not inlined");
    mlir::Type MessageT = getMessageType(Op.getMessage());
    if (!MessageT)
      return Rewriter.notifyMatchFailure(Op, "message type is not known");
    nbdl_spec::StructType RootT = getRootStructType(Op.getSubject());
    if (!RootT)
      return Rewriter.notifyMatchFailure(Op, "root is not a single struct");
    if (isImportedStruct(Op, RootT))
      return Rewriter.notifyMatchFailure(
          Op, "root is defined by another library");

    mlir::func::FuncOp Handler =
      getOrCreateNotifyHandler(Op, RootT, MessageT, Rewriter);
    mlir::MLIRContext* Ctx = Op.getContext();
    mlir::Location Loc = Op.getLoc();
    mlir::Value Root = nbdl_spec::GetRootOp::create(Rewriter, Loc,
        nbdl_spec::StoreType::get(Ctx), Op.getSubject());
    auto Name = mlir::FlatSymbolRefAttr::get(Handler.getSymNameAttr());
    auto Fn = nbdl_spec::FuncNameOp::create(Rewriter, Loc,
        nbdl_spec::FuncNameType::get(Ctx, Name), Name);
    auto Visit = nbdl_spec::VisitOp::create(Rewriter, Loc,
        nbdl_spec::UnknownType::get(Ctx), Fn,
        mlir::ValueRange{Root, Op.getMessage()});
    Visit.setMutArgs({0});
    Rewriter.replaceOpWithNewOp<nbdl_spec::DiscardOp>(Op, Visit.getResult());
    return llvm::success();
  }
};

// Report why the flatten pass did not resolve a listen.
void diagnoseListen(nbdl_spec::ListenOp Op) {
  llvm::StringRef Reason;
  if (llvm::succeeded(resolveListenTarget(Op, /*Diagnose=*/true, Reason)))
    Op.emitError("unable to resolve listen");
}

// Report why the flatten pass did not resolve a notify.
void diagnoseNotify(nbdl_spec::NotifyOp Op) {
  nbdl_spec::StructType RootT = getRootStructType(Op.getSubject());
  if (!getMessageType(Op.getMessage()))
    Op.emitError("expecting a message of a single known type to notify");
  else if (!RootT)
    Op.emitError("the root of a notify must be a struct of a single "
                 "known type");
  else if (isImportedStruct(Op, RootT))
    Op.emitError("cannot notify a struct that another library defines: ")
      << RootT.getName().getValue();
  else
    Op.emitError("unable to resolve notify");
}
} // namespace

void nbdl_spec::flatten::populateListenNotifyPatterns(
    mlir::RewritePatternSet& PS) {
  PS.add<ResolveListen, ResolveNotify>(PS.getContext());
}

llvm::LogicalResult
nbdl_spec::flatten::checkListenAndNotify(mlir::Operation* Root) {
  bool HasError = false;
  // Report copies of an operation (e.g. in copied overloads) once.
  llvm::DenseSet<mlir::Location> Reported;
  Root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Op) {
    // Ignore a closure since one that is not inlined is diagnosed elsewhere.
    if (isa<nbdl_spec::DefineMatchFnOp, nbdl_spec::ClosureOp>(Op))
      return mlir::WalkResult::skip();
    if (!isa<nbdl_spec::ListenOp, nbdl_spec::NotifyOp>(Op))
      return mlir::WalkResult::advance();
    HasError = true;
    if (!Reported.insert(Op->getLoc()).second)
      return mlir::WalkResult::advance();
    if (auto Listen = dyn_cast<nbdl_spec::ListenOp>(Op))
      diagnoseListen(Listen);
    else
      diagnoseNotify(cast<nbdl_spec::NotifyOp>(Op));
    return mlir::WalkResult::advance();
  });
  return llvm::failure(HasError);
}

void nbdl_spec::flatten::eraseEmptyNotifyHandlers(mlir::Operation* Root) {
  llvm::SmallVector<mlir::func::FuncOp, 4> Handlers;
  Root->walk([&](mlir::func::FuncOp Fn) {
    if (Fn->hasAttr(nbdl_spec::NotifyHandlerAttrName) &&
        llvm::hasSingleElement(Fn.getBody().front()))
      Handlers.push_back(Fn);
  });
  if (Handlers.empty())
    return;

  llvm::SmallPtrSet<mlir::Operation*, 4> HandlerSet(Handlers.begin(),
                                                    Handlers.end());
  llvm::SmallVector<mlir::func::CallOp, 4> Calls;
  llvm::SmallVector<nbdl_spec::VisitOp, 4> Visits;
  Root->walk([&](mlir::Operation* Op) {
    if (auto Call = dyn_cast<mlir::func::CallOp>(Op)) {
      auto Callee = mlir::SymbolTable::lookupNearestSymbolFrom(
          Call, Call.getCalleeAttr());
      if (HandlerSet.contains(Callee))
        Calls.push_back(Call);
    } else if (auto Visit = dyn_cast<nbdl_spec::VisitOp>(Op)) {
      if (HandlerSet.contains(Visit.lookupCallee()))
        Visits.push_back(Visit);
    }
  });

  mlir::IRRewriter Rewriter(Root->getContext());
  for (mlir::func::CallOp Call : Calls) {
    llvm::SmallVector<mlir::Value, 2> Args(Call.getOperands());
    Rewriter.eraseOp(Call);
    for (mlir::Value Arg : Args)
      if (auto Unwrap = Arg.getDefiningOp<nbdl_spec::UnwrapOp>();
          Unwrap && Unwrap->use_empty())
        Rewriter.eraseOp(Unwrap);
  }
  for (nbdl_spec::VisitOp Visit : Visits) {
    Rewriter.setInsertionPoint(Visit);
    Rewriter.replaceOpWithNewOp<nbdl_spec::UnitOp>(Visit,
        nbdl_spec::UnitType::get(Root->getContext()));
  }
  for (mlir::func::FuncOp Fn : Handlers)
    Rewriter.eraseOp(Fn);
}

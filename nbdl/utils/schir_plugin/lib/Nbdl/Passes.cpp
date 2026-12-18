#include "FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/BitVector.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/Twine.h>
#include <mlir/AsmParser/AsmParser.h>
#include <mlir/IR/IRMapping.h>
#include <mlir/IR/PatternMatch.h>
#include <mlir/Pass/Pass.h>
#include <mlir/Pass/PassManager.h>
#include <mlir/Pass/PassRegistry.h>
#include <mlir/Transforms/CSE.h>
#include <mlir/Transforms/GreedyPatternRewriteDriver.h>
#include <mlir/Transforms/Passes.h>
#include <memory>
#include <string>

// Generated stuff
namespace nbdl_spec {
#define GEN_PASS_DEF_FLATTENPASS
#include "nbdl_spec/NbdlPasses.h.inc"
}

using llvm::dyn_cast;
using nbdl_spec::getSingleAlt;
using nbdl_spec::getSingleAltT;
using nbdl_spec::needsResolve;
using nbdl_spec::needsResolveT;
using namespace nbdl_spec::flatten;

bool nbdl_spec::flatten::isInClosure(mlir::Operation* Op,
                                     mlir::Operation* Root) {
  for (mlir::Operation* Parent = Op->getParentOp();
       Parent && Parent != Root; Parent = Parent->getParentOp())
    if (isa<nbdl_spec::ClosureOp>(Parent))
      return true;
  return false;
}

bool nbdl_spec::flatten::isClosureType(mlir::Type T) {
  if (mlir::Type AltT = getSingleAltT(T))
    T = AltT;
  return isa<nbdl_spec::ClosureType>(T);
}

llvm::SmallVector<nbdl_spec::ContinueOp, 4>
nbdl_spec::flatten::getContinues(nbdl_spec::LoopOp Loop) {
  llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues;
  Loop.walk([&](nbdl_spec::ContinueOp C) {
    if (C.getLoop() == Loop)
      Continues.push_back(C);
  });
  return Continues;
}

namespace {
// Get the discard op if the result of the visit is discarded
// as the terminator of its block (ie it is in tail position.)
nbdl_spec::DiscardOp getTailDiscard(nbdl_spec::VisitOp Op) {
  mlir::Value Result = Op.getResult();
  if (!Result.hasOneUse())
    return {};
  auto Discard = dyn_cast<nbdl_spec::DiscardOp>(*Result.user_begin());
  if (!Discard || Discard->getBlock() != Op->getBlock() ||
      Discard->getNextNode() != nullptr)
    return {};
  return Discard;
}

// Get the visits on Fn within Root (ie recursive visits if Root is Fn.)
llvm::SmallVector<nbdl_spec::VisitOp, 4>
getVisitsOn(mlir::Operation* Root, nbdl_spec::DefineMatchFnOp Fn) {
  llvm::SmallVector<nbdl_spec::VisitOp, 4> Visits;
  Root->walk([&](nbdl_spec::VisitOp Op) {
    if (Op.lookupMatchFn() == Fn)
      Visits.push_back(Op);
  });
  return Visits;
}

// Return true if a visit is in tail position relative to Root.
// Allow only parent operations that are match operations selecting
// a branch or loops so the result is discarded as the terminator of
// every parent block. (e.g. Reject a visit in a nbdl.scope.)
bool isTailVisit(nbdl_spec::VisitOp Op, mlir::Operation* Root) {
  bool IsTail = static_cast<bool>(getTailDiscard(Op));
  for (mlir::Operation* Parent = Op->getParentOp();
       IsTail && Parent != Root; Parent = Parent->getParentOp())
    IsTail = isa<nbdl_spec::MatchOp, nbdl_spec::MatchIfOp,
                 nbdl_spec::LoopOp>(Parent);
  return IsTail;
}

// Check that a recursive visit is in tail position relative to Root.
llvm::LogicalResult checkTailVisit(nbdl_spec::VisitOp Op,
                                   mlir::Operation* Root) {
  if (!isTailVisit(Op, Root))
    return Op.emitError("recursive visit must be in tail position");
  return llvm::success();
}

// Get the nearest parent loop of Op of the function Fn
// or a null op if there is none.
nbdl_spec::LoopOp getParentLoopOf(mlir::Operation* Op,
                                  mlir::FlatSymbolRefAttr Fn) {
  for (auto Loop = Op->getParentOfType<nbdl_spec::LoopOp>(); Loop;
       Loop = Loop->getParentOfType<nbdl_spec::LoopOp>())
    if (Loop.getFnAttr() == Fn)
      return Loop;
  return {};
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
  return needsResolveT(T) || isa<nbdl_spec::FuncNameType>(T);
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
    return MN.getNameAttr();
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
// argument itself, the initial value, or the same name.)
bool isInvariantLoopArg(nbdl_spec::LoopOp Loop, mlir::BlockArgument Arg,
                        llvm::ArrayRef<nbdl_spec::ContinueOp> Continues) {
  mlir::Value Init = Loop.getInits()[Arg.getArgNumber()];
  mlir::Attribute InitName = getNameAttr(Init);
  return llvm::all_of(Continues, [&](nbdl_spec::ContinueOp C) {
    mlir::Value V = C.getArgs()[Arg.getArgNumber()];
    return V == Arg || V == Init || (InitName && getNameAttr(V) == InitName);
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

// Simplify every loop (inner loops first) and check the remaining
// loops after the inference passes.
llvm::LogicalResult finalizeLoops(mlir::Operation* Root) {
  llvm::SmallVector<nbdl_spec::LoopOp, 8> Loops;
  Root->walk([&](nbdl_spec::LoopOp Loop) { Loops.push_back(Loop); });

  bool HasError = false;
  mlir::IRRewriter Rewriter(Root->getContext());
  for (nbdl_spec::LoopOp Loop : Loops) {
    llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues =
      getContinues(Loop);
    bool IsValid = true;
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
        IsValid = false;
      }
    }
    if (IsValid)
      (void)simplifyLoop(Loop, Rewriter);
    else
      HasError = true;
  }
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

// Return true if a path through the block may end without a recursive
// visit on Fn. Treat a match operation as having a base case if any of
// its regions has one, and treat any other terminator as ending the
// function.
bool hasBaseCase(mlir::Block& Block, nbdl_spec::DefineMatchFnOp Fn) {
  if (Block.empty())
    return true;
  mlir::Operation* Terminator = &Block.back();
  if (auto Discard = dyn_cast<nbdl_spec::DiscardOp>(Terminator)) {
    auto V = Discard.getArg().getDefiningOp<nbdl_spec::VisitOp>();
    return !V || V.lookupMatchFn() != Fn;
  }
  if (!isa<nbdl_spec::MatchOp, nbdl_spec::MatchIfOp>(Terminator))
    return true;
  return llvm::any_of(Terminator->getRegions(), [&](mlir::Region& R) {
    return R.empty() || hasBaseCase(R.front(), Fn);
  });
}

// The attribute that marks a recursive visit with an emitted error.
constexpr llvm::StringLiteral InvalidRecursionAttrName =
  "nbdl.invalid_recursion";

// Mark a visit whose argument error is already emitted.
constexpr llvm::StringLiteral InvalidArgsAttrName = "nbdl.invalid_args";

// Inline a visit on a match-fn or closure, or lower a visit on a FuncOp.
struct InlineVisit : OpRewriteSchirClang<nbdl_spec::VisitOp> {
  using Base::Base;

  // Check that all type mappings are valid for a visit on a visible callee
  // (ie in IR.)
  // All call argument types should be resolved store types or map to an
  // unresolved store.
  // mapping:
  //  store<...> -> store
  //  store<T> -> store<T>
  //  store<T> -> T
  //  T -> store<T>
  //  store<cpp<"T">> -> store<{get_mlir_type<T>}>
  //  store<cpp<"T">> -> {get_mlir_type<T>}
  // where we abuse braces to indicate a mapped type via the
  // expansion of a string to a parsed mlir type.
  llvm::LogicalResult matchAndRewrite(nbdl_spec::VisitOp Op,
                      mlir::PatternRewriter& Rewriter) const override {
    if (Op.getValidCppCrossMap())
      return Rewriter.notifyMatchFailure(Op, "cpp mapping already certified");
    if (Op.getSfinae())
      return Rewriter.notifyMatchFailure(Op, "sfinae visit is not inlined");

    mlir::ValueRange Args = Op.getArgs();
    if (nbdl_spec::ReturnClosureOp K = nbdl_spec::getReturnClosure(Op.getFn()))
      return inlineReturn(Op, K, Rewriter);
    if (nbdl_spec::ClosureOp Closure = nbdl_spec::getClosure(Op.getFn())) {
      if (Args.size() != Closure.getBody().getNumArguments()) {
        Op.emitError("invalid visit arity");
        return llvm::failure();
      }
      return inlineClosure(Op, Closure, Rewriter);
    }
    if (nbdl_spec::DefineMatchFnOp MatchFn = Op.lookupMatchFn()) {
      if (Args.size() != MatchFn.getBody().getNumArguments()) {
        Op.emitError("invalid visit arity");
        return llvm::failure();
      }
      return inlineVisit(Op, MatchFn, Rewriter);
    }

    mlir::func::FuncOp CalleeFn = Op.lookupCallee();
    if (!CalleeFn)
      return Rewriter.notifyMatchFailure(Op, "callee is not a function");

    llvm::ArrayRef<mlir::Type> ParamTs = CalleeFn.getArgumentTypes();
    if (Args.size() != ParamTs.size()) {
      Op.emitError("invalid visit arity");
      return llvm::failure();
    }

    // Arguments should be resolved or map to an unresolved store.
    for (auto [Arg, ParamT] : llvm::zip(Args, ParamTs))
      if (needsResolve(Arg) &&
          !(isa<nbdl_spec::StoreType>(ParamT) && needsResolveT(ParamT)))
        return Rewriter.notifyMatchFailure(Op, "args are not resolved");

    // MappedArgTypes must satisfy the first two cases.
    llvm::SmallVector<mlir::Type, 8> MappedArgTypes;

    bool IsCppToMlir = shouldMapCppToMlir(Args, ParamTs);
    if (IsCppToMlir) {
      // Map every arg C++ type to a mlir::Type via nbdl::get_mlir_type
      // in the current C++ environment.

      // Map cpp type strings to mlir type strings. Allow nullptr.
      llvm::SmallVector<schir::String*, 8> MappedTypeStrs;
      auto [SCResult, ErrorMsg] = WithSchirClang(
        [&](schir::SchirClang& SchirClang) {
          for (auto [Arg, ParamT] : llvm::zip(Args, ParamTs)) {
            std::string CppTypeStr = getCppTypename(Arg);
            if (CppTypeStr.empty()) {
              // This is an invalid case handled in isValidMapping.
              MappedTypeStrs.push_back(nullptr);
              continue;
            }
            llvm::SmallString<128> Expr("::nbdl::detail::mlir_type_name<");
            Expr.append(CppTypeStr);
            Expr.append(">()");
            schir::SourceLocation Loc(mlir::OpaqueLoc
                ::getUnderlyingLocationOrNull<
                  schir::SourceLocationEncoding*>(Op.getLoc()));
            auto* S = dyn_cast_or_null<schir::String>(
                SchirClang.ExprEval(Loc, Expr));
            MappedTypeStrs.push_back(S);
          }
        });
      if (llvm::failed(SCResult)) {
        Op.emitError("clang get_mlir_type evaluation failed: " + ErrorMsg);
        return llvm::failure();
      }
      for (auto [Arg, TypeStr] : llvm::zip(Args, MappedTypeStrs)) {
        if (getCppTypename(Arg).empty()) {
          MappedArgTypes.push_back(Arg.getType());
          continue;
        }
        mlir::MLIRContext* Ctx = Op.getContext();
        mlir::Type ParsedT;
        if (TypeStr && !TypeStr->getStringRef().empty())
          ParsedT = mlir::parseType(TypeStr->getStringRef(),
                                    Ctx, nullptr,
                                    schir::String::IsNullTerminated);
        MappedArgTypes.push_back(ParsedT);
      }
    } else {
      for (mlir::Value Arg : Args)
        MappedArgTypes.push_back(Arg.getType());
    }

    // Check that the types are equal or map to a placeholder.
    assert(MappedArgTypes.size() == Args.size());
    if (Op->hasAttr(InvalidArgsAttrName))
      return Rewriter.notifyMatchFailure(Op, "invalid visit arguments");
    for (auto [I, ArgT, ParamT] : llvm::enumerate(MappedArgTypes, ParamTs)) {
      if (isValidMapping(ArgT, ParamT))
        continue;
      Op.emitError("Invalid visit mapping for argument ") << I;
      // Mark the visit so the error is emitted once.
      Rewriter.modifyOpInPlace(Op, [&] {
        Op->setAttr(InvalidArgsAttrName, Rewriter.getUnitAttr());
      });
      return llvm::success();
    }

    if (!IsCppToMlir)
      return lowerToCall(Op, CalleeFn, Rewriter);

    // Add an attribute to certify the cpp to mlir mappings
    // since that information is not available in the IR.
    Rewriter.modifyOpInPlace(Op, [&] { Op.setValidCppCrossMap(true); });
    return llvm::success();
  }

  // Given an argument type (possibly mapped from C++) check
  // that it is valid for the parameter type.
  static bool isValidMapping(mlir::Type ArgT, mlir::Type ParamT) {
    if (!ArgT)
      return false;
    // TODO Multiple alts should be expanded before this
    if (auto ST = dyn_cast<nbdl_spec::StoreType>(ArgT);
        ST && ST.getAlts().size() > 1)
      return false;
    if (ArgT == ParamT || needsResolveT(ParamT))
      return true;
    // store<T> -> T where a stable T is never copied.
    if (!isa<nbdl_spec::StoreType>(ParamT) &&
        getSingleAltT(ArgT) == ParamT)
      return !nbdl_spec::isStableStruct(ParamT);
    // {mlir} -> store<{mlir}>
    if (!isa<nbdl_spec::StoreType>(ArgT) &&
        getSingleAltT(ParamT) == ArgT)
      return true;
    // Unwrap a store argument before checking the cast.
    if (isa<nbdl_spec::StoreType>(ArgT))
      ArgT = getSingleAltT(ArgT);
    return ArgT && nbdl_spec::isValidCastArg(ArgT, ParamT);
  }

  // Get the const lvalue reference type of an argument of type T or null
  // if T has none.
  static mlir::Type getConstArgT(mlir::Type T) {
    if (isa<nbdl_spec::CppType, nbdl_spec::StructType>(T))
      return nbdl_spec::QualType::get(T.getContext(), T,
          /*IsConst=*/true, /*IsVolatile=*/false, nbdl_spec::RefKind::LValue);
    if (auto QT = dyn_cast<nbdl_spec::QualType>(T))
      return QT.withQualifiers(/*IsConst=*/true, QT.getIsVolatile(),
                               nbdl_spec::RefKind::LValue);
    return {};
  }

  // Replace the tail call to a match-fn with a nbdl.loop of that
  // match-fn whose body is the body of that match-fn.
  // Replace a visit on a match-fn within a loop of that match-fn with a
  // nbdl.continue of that loop. (ie Inline a recursive visit as a loop.)
  llvm::LogicalResult inlineVisit(nbdl_spec::VisitOp Op,
                                  nbdl_spec::DefineMatchFnOp CalleeFn,
                                  mlir::PatternRewriter& Rewriter) const {
    if (CalleeFn->isAncestor(Op))
      return Rewriter.notifyMatchFailure(Op, "recursive visit");
    // Defer a visit within a closure until the closure is inlined.
    if (isInClosure(Op, /*Root=*/nullptr))
      return Rewriter.notifyMatchFailure(Op, "visit is within a closure");
    nbdl_spec::DiscardOp Discard = getTailDiscard(Op);
    auto Fn = mlir::FlatSymbolRefAttr::get(CalleeFn.getSymNameAttr());
    nbdl_spec::LoopOp ParentLoop = getParentLoopOf(Op, Fn);
    if (ParentLoop && !isTailVisit(Op, ParentLoop)) {
      // Inlining the visit would never end.
      if (Op->hasAttr(InvalidRecursionAttrName))
        return Rewriter.notifyMatchFailure(Op, "invalid recursive visit");
      Op.emitError("recursive visit must be in tail position")
        .attachNote(ParentLoop.getLoc())
          << "the function is visited here";
      // Mark the visit so the error is emitted once.
      Rewriter.modifyOpInPlace(Op, [&] {
        Op->setAttr(InvalidRecursionAttrName, Rewriter.getUnitAttr());
      });
      return llvm::success();
    }
    if (!Discard)
      return Rewriter.notifyMatchFailure(Op, "visit result is not discarded");

    mlir::Block& CalleeBody = CalleeFn.getBody().front();
    Rewriter.setInsertionPoint(Discard);

    llvm::SmallVector<mlir::Value, 8> MappedArgs;
    for (auto [Param, Arg] : llvm::zip(CalleeBody.getArguments(),
                                       Op.getArgs()))
      MappedArgs.push_back(liftArg(Rewriter, Param.getType(), Arg));

    if (ParentLoop) {
      nbdl_spec::ContinueOp::create(Rewriter, Op.getLoc(), Fn, MappedArgs);
    } else {
      auto Loop = nbdl_spec::LoopOp::create(Rewriter, Op.getLoc(), Fn,
                                            MappedArgs);
      mlir::Block* LoopBody = Rewriter.createBlock(&Loop.getBody());
      mlir::IRMapping Mapping;
      for (auto [Param, Mapped] : llvm::zip(CalleeBody.getArguments(),
                                            MappedArgs))
        Mapping.map(Param, LoopBody->addArgument(Mapped.getType(),
                                                 Mapped.getLoc()));

      // The callee body has its own terminator so it
      // replaces both the visit and the discard.
      for (mlir::Operation& CalleeOp : CalleeBody)
        Rewriter.clone(CalleeOp, Mapping);
    }

    Rewriter.eraseOp(Discard);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }

  // Replace a visit on a closure with the body of the closure.
  llvm::LogicalResult inlineClosure(nbdl_spec::VisitOp Op,
                                    nbdl_spec::ClosureOp Closure,
                                    mlir::PatternRewriter& Rewriter) const {
    nbdl_spec::DiscardOp Discard = getTailDiscard(Op);
    if (!Discard)
      return Rewriter.notifyMatchFailure(Op, "visit result is not discarded");

    mlir::Block& ClosureBody = Closure.getBody().front();
    Rewriter.setInsertionPoint(Discard);
    mlir::IRMapping Mapping;
    for (auto [Param, Arg] : llvm::zip(ClosureBody.getArguments(),
                                       Op.getArgs()))
      Mapping.map(Param, liftArg(Rewriter, Param.getType(), Arg));

    // The closure body replaces both the visit and the discard.
    for (mlir::Operation& ClosureOp : ClosureBody)
      Rewriter.clone(ClosureOp, Mapping);

    Rewriter.eraseOp(Discard);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }

  // Replace a visit on a return closure with a nbdl.return of
  // its arguments where each store argument is unwrapped.
  llvm::LogicalResult inlineReturn(nbdl_spec::VisitOp Op,
                                   nbdl_spec::ReturnClosureOp K,
                                   mlir::PatternRewriter& Rewriter) const {
    auto Fn = Op->getParentOfType<mlir::func::FuncOp>();
    if (!Fn || Fn.getSymName() != K.getFunction())
      return Rewriter.notifyMatchFailure(Op, "visit is not in its function");
    nbdl_spec::DiscardOp Discard = getTailDiscard(Op);
    if (!Discard)
      return Rewriter.notifyMatchFailure(Op, "visit result is not discarded");
    for (mlir::Value Arg : Op.getArgs()) {
      if (!isa<nbdl_spec::StoreType>(Arg.getType()))
        continue;
      if (needsResolve(Arg))
        return Rewriter.notifyMatchFailure(Op, "args are not resolved");
      if (!getSingleAlt(Arg)) {
        Op.emitError("returned store must have a single alternative");
        return llvm::failure();
      }
    }

    Rewriter.setInsertionPoint(Discard);
    llvm::SmallVector<mlir::Value, 4> Results;
    for (mlir::Value Arg : Op.getArgs()) {
      if (mlir::Type AltT = getSingleAlt(Arg))
        Results.push_back(nbdl_spec::UnwrapOp::create(
              Rewriter, Arg.getLoc(), AltT, Arg));
      else
        Results.push_back(Arg);
    }
    nbdl_spec::ReturnOp::create(Rewriter, Op.getLoc(), Results);

    Rewriter.eraseOp(Discard);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }

  // Lift an argument that is not a store for a store type parameter.
  static mlir::Value liftArg(mlir::PatternRewriter& Rewriter,
                             mlir::Type ParamT, mlir::Value Arg) {
    if (!isa<nbdl_spec::StoreType>(ParamT) ||
        isa<nbdl_spec::StoreType>(Arg.getType()))
      return Arg;
    return nbdl_spec::LiftStoreOp::create(Rewriter, Arg.getLoc(), Arg);
  }

  // Lower to a func.call where arguments that are stores
  // are unwrapped to their contained type.
  llvm::LogicalResult lowerToCall(nbdl_spec::VisitOp Op,
                                  mlir::func::FuncOp CalleeFn,
                                  mlir::PatternRewriter& Rewriter) const {
    mlir::Value Result = Op.getResult();
    bool IsDiscarded = llvm::all_of(Result.getUsers(),
        [](mlir::Operation* User) { return isa<nbdl_spec::DiscardOp>(User); });
    if (!IsDiscarded)
      return Rewriter.notifyMatchFailure(Op,
          "lowering visit with used result is not supported");
    if (llvm::any_of(CalleeFn.getResultTypes(), needsResolveT))
      return Rewriter.notifyMatchFailure(Op, "callee result not yet inferred");

    llvm::SmallVector<mlir::Value, 8> CallArgs;
    for (auto [I, Arg, ParamT] : llvm::enumerate(Op.getArgs(),
                                       CalleeFn.getArgumentTypes())) {
      mlir::Value CallArg = Arg;
      if (isa<nbdl_spec::StoreType>(Arg.getType()))
        CallArg = nbdl_spec::UnwrapOp::create(Rewriter, Arg.getLoc(),
            getSingleAltT(Arg.getType()), Arg);
      // Cast an argument without mut! to const before a qualified parameter.
      mlir::Type ConstT = getConstArgT(CallArg.getType());
      if (isa<nbdl_spec::QualType>(ParamT) && ConstT &&
          ConstT != CallArg.getType() &&
          !llvm::is_contained(Op.getMutArgs(), static_cast<int32_t>(I)))
        CallArg = nbdl_spec::CastArgOp::create(Rewriter, Op.getLoc(),
                                               ConstT, CallArg);
      if (CallArg.getType() != ParamT)
        CallArg = nbdl_spec::CastArgOp::create(Rewriter, Op.getLoc(),
                                               ParamT, CallArg);
      CallArgs.push_back(CallArg);
    }

    mlir::func::CallOp::create(Rewriter, Op.getLoc(), CalleeFn, CallArgs);
    Rewriter.replaceOpWithNewOp<nbdl_spec::UnitOp>(Op,
        nbdl_spec::UnitType::get(Op.getContext()));
    return llvm::success();
  }

  // If any argument is resolved as a c++ type and maps to a non-cpp
  // type, indicate that validating the mappings is necessary.
  bool shouldMapCppToMlir(mlir::ValueRange Args,
                          mlir::TypeRange ParamTs) const {
    // If any (Arg -> Param) should map a CppType to a not CppType,
    // then all must be mapped via `get_mlir_type`.
    bool Result = false;
    for (auto [Arg, ParamT] : llvm::zip(Args, ParamTs)) {
      if (!getCppTypename(Arg).empty() &&
          !needsResolveT(ParamT) &&
          getCppTypenameT(ParamT).empty()) {
        Result = true;
        break;
      }
    }
    return Result;
  }
};

// Get the visit on the callback of another extract that is the only use
// of the extract and ends its block or null if there is none.
nbdl_spec::VisitOp getInlineVisit(nbdl_spec::ExtractOp Op) {
  if (isa<nbdl_spec::EmptyType>(Op.getResult().getType()) ||
      !Op.getResult().hasOneUse())
    return {};
  mlir::Operation* User = *Op.getResult().user_begin();
  if (auto Lift = dyn_cast<nbdl_spec::LiftStoreOp>(User)) {
    if (!Lift.getResult().hasOneUse())
      return {};
    User = *Lift.getResult().user_begin();
  }
  auto Visit = dyn_cast<nbdl_spec::VisitOp>(User);
  if (!Visit || Visit.getArgs().size() != 1 || Visit.getSfinae() ||
      !nbdl_spec::getExtractOfCallback(Visit.getFn()) ||
      !getTailDiscard(Visit))
    return {};
  return Visit;
}

// Replace an extract whose only use is a visit on the callback of another
// extract, ending its block, with its body visiting that callback instead.
struct InlineExtract : mlir::OpRewritePattern<nbdl_spec::ExtractOp> {
  using mlir::OpRewritePattern<nbdl_spec::ExtractOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ExtractOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type is not resolved");
    nbdl_spec::VisitOp Visit = getInlineVisit(Op);
    if (!Visit)
      return Rewriter.notifyMatchFailure(Op, "use is not a callback visit");

    auto Lift = dyn_cast<nbdl_spec::LiftStoreOp>(*Op.getResult().user_begin());
    Rewriter.inlineBlockBefore(&Op.getBody().front(), Visit, Visit.getFn());
    Rewriter.eraseOp(getTailDiscard(Visit));
    Rewriter.eraseOp(Visit);
    if (Lift)
      Rewriter.eraseOp(Lift);
    Rewriter.eraseOp(Op);
    return llvm::success();
  }
};

// Replace a resolved extract with a construct of its result type and
// a scope of its body where the callback is a closure that assigns
// the matched alternative of its argument to the constructed value.
struct FlattenExtract : mlir::OpRewritePattern<nbdl_spec::ExtractOp> {
  using mlir::OpRewritePattern<nbdl_spec::ExtractOp>::OpRewritePattern;

  llvm::LogicalResult matchAndRewrite(
      nbdl_spec::ExtractOp Op,
      mlir::PatternRewriter& Rewriter) const override {
    if (needsResolve(Op.getResult()))
      return Rewriter.notifyMatchFailure(Op, "type is not resolved");
    // Wait for the outer extract so its check never sees the scope.
    if (Op->getParentOfType<nbdl_spec::ExtractOp>())
      return Rewriter.notifyMatchFailure(Op, "outer extract is not flattened");
    // Wait for the nested extracts that inline into this one.
    mlir::WalkResult Nested = Op.getBody().walk([&](nbdl_spec::ExtractOp E) {
      nbdl_spec::VisitOp Visit = getInlineVisit(E);
      return Visit && nbdl_spec::getExtractOfCallback(Visit.getFn()) == Op
        ? mlir::WalkResult::interrupt() : mlir::WalkResult::advance();
    });
    if (Nested.wasInterrupted())
      return Rewriter.notifyMatchFailure(Op, "nested extract is not inlined");
    // Check the body once every visit in it is inlined, and flatten it anyway
    // so the greedy driver does not revisit it and report the error again.
    (void)nbdl_spec::checkRestrictEffects(Op);

    mlir::MLIRContext* Ctx = Op.getContext();
    mlir::Location Loc = Op.getLoc();
    auto Construct = nbdl_spec::ConstructOp::create(
        Rewriter, Loc, Op.getResult().getType(), mlir::ValueRange{});
    auto Closure = nbdl_spec::ClosureOp::create(
        Rewriter, Loc, nbdl_spec::ClosureType::get(Ctx));
    mlir::Block* ClosureBody = Rewriter.createBlock(
        &Closure.getBody(), {}, {nbdl_spec::StoreType::get(Ctx)}, {Loc});
    auto Match = nbdl_spec::MatchOp::create(
        Rewriter, Loc, ClosureBody->getArgument(0), mlir::Value(), 1);
    mlir::Block* Overload = Rewriter.createBlock(
        &Match.getOverloads()[0], {}, {nbdl_spec::StoreType::get(Ctx)}, {Loc});
    nbdl_spec::AssignOp::create(Rewriter, Loc, Construct.getResult(),
                                Overload->getArgument(0));

    Rewriter.setInsertionPoint(Op);
    auto Scope = nbdl_spec::ScopeOp::create(
        Rewriter, Loc, std::make_unique<mlir::Region>());
    mlir::Block* ScopeBody = Rewriter.createBlock(&Scope.getBody());
    Rewriter.moveOpBefore(Closure, ScopeBody, ScopeBody->end());
    Rewriter.mergeBlocks(&Op.getBody().front(), ScopeBody,
                         Closure.getResult());
    Rewriter.replaceOp(Op, Construct.getResult());
    return llvm::success();
  }
};

// Return the first forward-declared struct among T and its nested types.
nbdl_spec::StructType findForwardDeclaredStruct(
    mlir::ModuleOp M, mlir::Type T,
    llvm::SmallPtrSetImpl<mlir::Type>& Visited) {
  if (!Visited.insert(T).second)
    return {};
  if (auto StructT = dyn_cast<nbdl_spec::StructType>(T)) {
    nbdl_spec::StructLike Def = nbdl_spec::lookupStructLike(M, StructT);
    if (Def && Def.isForwardDeclared())
      return StructT;
  }
  auto HasNested = dyn_cast<nbdl_spec::HasNestedTypes>(T);
  if (!HasNested)
    return {};
  llvm::SmallVector<mlir::Type, 4> Nested;
  HasNested.getNestedTypes(M, Nested);
  for (mlir::Type SubT : Nested)
    if (auto Found = findForwardDeclaredStruct(M, SubT, Visited))
      return Found;
  return {};
}

// Attach a note to Diag at the first visit in Root with an unresolved
// result and an argument whose type contains a forward-declared struct.
void attachIncompleteVisitArgNote(mlir::InFlightDiagnostic& Diag,
                                  mlir::Operation* Root) {
  Root->walk([&](nbdl_spec::VisitOp Visit) {
    if (!schir_common::isPlaceholder(Visit.getType()))
      return mlir::WalkResult::advance();
    auto M = Visit->getParentOfType<mlir::ModuleOp>();
    llvm::SmallPtrSet<mlir::Type, 8> Visited;
    for (mlir::Value Arg : Visit.getArgs()) {
      if (auto Incomplete =
            findForwardDeclaredStruct(M, Arg.getType(), Visited)) {
        Diag.attachNote(Visit.getLoc())
          << "visit argument has incomplete type: "
          << Incomplete.getName().getValue();
        return mlir::WalkResult::interrupt();
      }
    }
    return mlir::WalkResult::advance();
  });
}

class FlattenPass : public nbdl_spec::impl::FlattenPassBase<FlattenPass> {
  using Base = nbdl_spec::impl::FlattenPassBase<FlattenPass>;
  mlir::FrozenRewritePatternSet Patterns;
  std::shared_ptr<SchirClangMutex> SchirClangOpt;

public:
  using Base::Base;

  explicit FlattenPass(std::shared_ptr<SchirClangMutex> SchirClangOpt)
    : SchirClangOpt(std::move(SchirClangOpt))
  { }

  llvm::LogicalResult initialize(mlir::MLIRContext* Ctx) override {
    mlir::RewritePatternSet PS(Ctx);

    // Keep the order in which the patterns are added.
    populateInferPatterns(PS, SchirClangOpt.get());
    PS.add<InlineExtract>(Ctx, mlir::PatternBenefit(2));
    PS.add<FlattenExtract>(Ctx);
    PS.add<SimplifySettledLoop>(Ctx);
    populateMatchPatterns(PS, SchirClangOpt.get());
    populateStorePathPatterns(PS);
    populateListenNotifyPatterns(PS);
    PS.add<InlineVisit>(SchirClangOpt.get(), Ctx,
                        mlir::PatternBenefit(100));

    Patterns = mlir::FrozenRewritePatternSet(std::move(PS));

    return llvm::success();
  }

  void runOnOperation() override {
    if (llvm::failed(run(getOperation())))
      signalPassFailure();
  }

  llvm::LogicalResult run(mlir::Operation* Op) {
    if (SchirClangOpt &&
        llvm::failed(canonicalizeCppAliases(Op, *SchirClangOpt)))
      return llvm::failure();
    // Fail if a pattern emits an error.
    bool HasError = false;
    mlir::ScopedDiagnosticHandler Handler(Op->getContext(),
      [&](mlir::Diagnostic& D) {
        if (D.getSeverity() == mlir::DiagnosticSeverity::Error)
          HasError = true;
        return mlir::failure();
      });
    if (llvm::failed(mlir::applyPatternsGreedily(Op, Patterns)))
      return llvm::failure();
    return llvm::failure(HasError);
  }

};

} // namespace

namespace nbdl_spec {
#define GEN_PASS_DECL_LOWERPASS
#define GEN_PASS_DECL_LOWERTOLLVMPASS
#define GEN_PASS_DECL_LOWERTOSPIRVPASS
#define GEN_PASS_DECL_CADAPTERPASS
#define GEN_PASS_REGISTRATION_LOWERPASS
#define GEN_PASS_REGISTRATION_LOWERTOLLVMPASS
#define GEN_PASS_REGISTRATION_LOWERTOSPIRVPASS
#define GEN_PASS_REGISTRATION_CADAPTERPASS
#include "nbdl_spec/NbdlPasses.h.inc"

llvm::LogicalResult verifyRecursiveVisits(DefineMatchFnOp Fn) {
  llvm::SmallVector<VisitOp, 4> Visits = getVisitsOn(Fn, Fn);
  // Defer checking a visit within a closure until it is inlined.
  llvm::erase_if(Visits, [&](VisitOp V) { return isInClosure(V, Fn); });
  if (Visits.empty())
    return llvm::success();

  bool HasError = false;
  for (VisitOp V : Visits) {
    if (llvm::failed(checkTailVisit(V, Fn))) {
      HasError = true;
    } else if (V->getParentOp() == Fn.getOperation()) {
      V.emitError("recursive visit must be in a match or match_if "
                  "to have a base case");
      HasError = true;
    }
  }
  if (HasError)
    return llvm::failure();
  if (Fn.getBody().empty() || !hasBaseCase(Fn.getBody().front(), Fn))
    return Fn.emitError("recursive function has no base case "
                        "(ie every branch visits the function)");
  return llvm::success();
}

void registerPasses() {
  registerLowerPass();
  registerLowerToLLVMPass();
  registerLowerToSPIRVPass();
  registerCAdapterPass();
}

llvm::LogicalResult runFlattenPass(mlir::Operation* Op,
                            schir::SchirClangImpl* SchirClangImpl) {
  mlir::PassManager PM(Op->getContext());

  // The mutex wrapper will be necessary if we end
  // up using nested passes.
  auto SCM = SchirClangImpl ? std::make_shared<SchirClangMutex>(SchirClangImpl)
                            : std::shared_ptr<SchirClangMutex>();
  PM.addPass(std::make_unique<FlattenPass>(std::move(SCM)));
  return PM.run(Op);
}

llvm::LogicalResult runInferencePasses(mlir::Operation* Op,
                            schir::SchirClangImpl* SchirClangImpl,
                            llvm::ArrayRef<std::string> Pipelines) {
  mlir::PassManager PM(Op->getContext());
  auto SCM = SchirClangImpl ? std::make_shared<SchirClangMutex>(SchirClangImpl)
                            : std::shared_ptr<SchirClangMutex>();

  // The inference passes may depend on the results of
  // each other so run them until nothing changes.
  std::string ParseError;
  llvm::raw_string_ostream ParseErrorOS(ParseError);
  bool HasParseError = false;
  PM.addPass(mlir::createCompositeFixedPointPass("nbdl-inference",
    [&](mlir::OpPassManager& InferPM) {
      InferPM.addPass(std::make_unique<FlattenPass>(SCM));
      for (llvm::StringRef Pipeline : Pipelines)
        if (llvm::failed(mlir::parsePassPipeline(Pipeline, InferPM,
                                                 ParseErrorOS)))
          HasParseError = true;
    }, /*maxIterations=*/32));
  if (HasParseError)
    return mlir::emitError(Op->getLoc(), "invalid inference pass pipeline: ")
      << ParseError;

  if (llvm::failed(PM.run(Op)))
    return llvm::failure();
  if (llvm::failed(checkStoreComposeEscapes(Op)))
    return llvm::failure();
  if (llvm::failed(checkStructGets(Op)))
    return llvm::failure();

  // It is an error if any function result type was not inferred.
  bool HasError = false;
  Op->walk([&](mlir::func::FuncOp FuncOp) {
    if (llvm::none_of(FuncOp.getResultTypes(), [](mlir::Type T) {
          return schir_common::isPlaceholder(T); }))
      return;
    mlir::InFlightDiagnostic Diag =
      FuncOp.emitError("unable to infer result type of function: ")
        << FuncOp.getSymName();
    attachIncompleteVisitArgNote(Diag, FuncOp);
    HasError = true;
  });

  // It is an error if any struct or alias is incomplete.
  Op->walk([&](StructLike Def) {
    if (Def.isComplete())
      return;
    llvm::StringRef Name = mlir::SymbolTable::getSymbolName(Def).getValue();
    std::string Msg;
    if (auto StructDef = dyn_cast<DefineStructOp>(Def.getOperation()))
      Msg = ("struct " + Name + " has a member whose type is not inferred: " +
             *StructDef.findIncompleteMember()).str();
    else
      Msg = ("alias " + Name + " has a type that is not inferred").str();
    mlir::InFlightDiagnostic Diag = Def->emitError(Msg);
    attachIncompleteVisitArgNote(Diag, Def);
    HasError = true;
  });
  if (HasError)
    return llvm::failure();
  if (llvm::failed(finalizeLoops(Op)))
    return llvm::failure();
  if (llvm::failed(resolveStoreParents(Op)) ||
      llvm::failed(checkStoreParents(Op)) ||
      llvm::failed(resolveStorePaths(Op)) ||
      llvm::failed(checkMatchPaths(Op)) ||
      llvm::failed(checkListenAndNotify(Op)))
    return llvm::failure();
  eraseEmptyNotifyHandlers(Op);

  // It is an error to visit a return closure in another function.
  llvm::SmallPtrSet<mlir::Operation*, 4> ForeignReturns;
  Op->walk([&](VisitOp Visit) {
    ReturnClosureOp K = getReturnClosure(Visit.getFn());
    auto Fn = Visit->getParentOfType<mlir::func::FuncOp>();
    if (!K || !Fn || Fn.getSymName() == K.getFunction())
      return;
    Visit.emitError("return continuation used outside of its function")
      .attachNote(K.getLoc()) << "the continuation is bound here";
    ForeignReturns.insert(K);
    HasError = true;
  });

  // It is an error if any closure outside of a match-fn is not inlined.
  Op->walk([&](mlir::Operation* Closure) {
    if (!isa<ClosureOp, ReturnClosureOp>(Closure) ||
        Closure->getParentOfType<DefineMatchFnOp>() ||
        ForeignReturns.contains(Closure))
      return;
    Closure->emitError("closure is not inlined");
    HasError = true;
  });
  return llvm::failure(HasError);
}

} // namespace nbdl_spec

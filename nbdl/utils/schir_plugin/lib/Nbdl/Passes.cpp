#include <nbdl_spec/NbdlDialect.h>
#include <nbdl_spec/TranslateCpp.h>
#include <schir/MappableToCpp.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/BitVector.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/ADT/Twine.h>
#include <mlir/AsmParser/AsmParser.h>
#include <mlir/IR/AttrTypeSubElements.h>
#include <mlir/IR/IRMapping.h>
#include <mlir/IR/PatternMatch.h>
#include <mlir/Pass/Pass.h>
#include <mlir/Pass/PassManager.h>
#include <mlir/Pass/PassRegistry.h>
#include <mlir/Transforms/CSE.h>
#include <mlir/Transforms/GreedyPatternRewriteDriver.h>
#include <mlir/Transforms/Passes.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

// Generated stuff
namespace nbdl_spec {
#define GEN_PASS_DEF_FLATTENPASS
#include "nbdl_spec/NbdlPasses.h.inc"
}

using llvm::dyn_cast;

namespace {
// Prevent patterns from concurrently accessing Clang.
struct SchirClangMutex {
  std::mutex Mutex;
  schir::SchirClangImpl* Impl;

  SchirClangMutex(schir::SchirClangImpl* Impl)
    : Impl(Impl)
  { }
};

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

// Get the !nbdl.struct type that a canonical C++ typename names in the
// module of From or its !nbdl.cpp type if there is none.
mlir::Type getNamedCppType(mlir::Operation* From, llvm::StringRef Typename) {
  if (nbdl_spec::StructType StructT =
        nbdl_spec::lookupCppStructType(From, Typename))
    return StructT;
  return nbdl_spec::CppType::get(From->getContext(), Typename);
}

// Get the SchirClang source location of L.
schir::SourceLocation getSchirLoc(mlir::Location L) {
  return schir::SourceLocation(mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(L));
}

// Get the name of a template that no other probe uses.
std::string getUniqueProbeName() {
  static unsigned ProbeId = 0;
  return ("::nbdl::detail::probe<" + llvm::Twine(++ProbeId) +
          ">::apply").str();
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

// Enable some patterns to use our Clang integration
// to perform introspection on C++.
class RewriteSchirClangBaseBase {
  SchirClangMutex* SchirClangOpt;
  mutable llvm::SmallVector<std::pair<mlir::Type, std::string>, 2>
    LiteralCppTypenames;

protected:
  RewriteSchirClangBaseBase(SchirClangMutex* SCM)
    : SchirClangOpt(SCM)
  { }

  bool HasSchirClang() const {
    return static_cast<bool>(SchirClangOpt);
  }

  std::pair<llvm::LogicalResult, std::string>
  WithSchirClang(llvm::function_ref<void(schir::SchirClang&)> Fn) const {
    return withSchirClang(SchirClangOpt, Fn);
  }

  // Add the flat alternatives of T to Alts (see addFlatAlts) emitting
  // an error at Op on failure.
  llvm::LogicalResult addFlatAlts(mlir::Operation* Op, mlir::Type T,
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

  // Get the store of the flat alternatives of T or null on failure.
  nbdl_spec::StoreType getFlatStoreType(mlir::Operation* Op,
                                        mlir::Type T) const {
    llvm::SmallVector<mlir::Type, 4> Alts;
    if (llvm::failed(addFlatAlts(Op, T, Alts)))
      return {};
    return getStoreType(Op->getContext(), Alts);
  }

  // Get the canonical C++ typename of literal type T
  // or an empty string if it cannot be determined.
  std::string getLiteralCppTypename(mlir::Location L, mlir::Type T) const {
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
};

template <typename Base_>
class RewriteSchirClangBase : public Base_,
                              protected RewriteSchirClangBaseBase {
public:
  using Base = RewriteSchirClangBase;

  template <typename ...Args>
  RewriteSchirClangBase(SchirClangMutex* SCM, Args&& ...args)
    : Base_(std::forward<Args>(args)...)
    , RewriteSchirClangBaseBase(SCM)
  { }
};

template <typename OpTy>
using OpRewriteSchirClang = RewriteSchirClangBase<mlir::OpRewritePattern<OpTy>>;

// Return true if T is a placeholder or a
// !nbdl.store with no resolved alternatives.
bool needsResolveT(mlir::Type T) {
  if (schir_common::isPlaceholder(T))
    return true;
  auto ST = dyn_cast<nbdl_spec::StoreType>(T);
  return ST && ST.getAlts().empty();
}

bool needsResolve(mlir::Value V) {
  return needsResolveT(V.getType());
}

mlir::Type getSingleAltT(mlir::Type T) {
  auto ST = dyn_cast<nbdl_spec::StoreType>(T);
  if (ST && ST.getAlts().size() == 1)
    return ST.getAlts().front().getValue();
  else
    return mlir::Type();
}

mlir::Type getSingleAlt(mlir::Value V) {
  return getSingleAltT(V.getType());
}

// Get the typename of a !nbdl.cpp type, of its qualified type, or of a store
// with it as the single alternative, and an empty string for any other type.
// Do not accept types that only map to C++; use getMappedCppTypename.
std::string getCppTypenameT(mlir::Type T) {
  if (auto QT = dyn_cast<nbdl_spec::QualType>(T))
    T = QT.getUnqualifiedType();
  if (auto ST = dyn_cast<nbdl_spec::StoreType>(T))
    T = getSingleAltT(ST);
  if (auto CT = dyn_cast_or_null<nbdl_spec::CppType>(T))
    return CT.getCppTypename().str();
  return {};
}

std::string getCppTypename(mlir::Value V) {
  return getCppTypenameT(V.getType());
}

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

// Return true if Op is within a closure within Root.
bool isInClosure(mlir::Operation* Op, mlir::Operation* Root) {
  for (mlir::Operation* Parent = Op->getParentOp();
       Parent && Parent != Root; Parent = Parent->getParentOp())
    if (isa<nbdl_spec::ClosureOp>(Parent))
      return true;
  return false;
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

// Get the continues of a loop.
llvm::SmallVector<nbdl_spec::ContinueOp, 4>
getContinues(nbdl_spec::LoopOp Loop) {
  llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues;
  Loop.walk([&](nbdl_spec::ContinueOp C) {
    if (C.getLoop() == Loop)
      Continues.push_back(C);
  });
  return Continues;
}

// Return true if T is a closure (possibly lifted to a store.)
bool isClosureType(mlir::Type T) {
  if (mlir::Type AltT = getSingleAltT(T))
    T = AltT;
  return isa<nbdl_spec::ClosureType>(T);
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

constexpr auto isCppWriteable = [](mlir::Value V) -> bool {
  mlir::Type T = V.getType();
  return isa<nbdl_spec::MemberNameType, nbdl_spec::FuncNameType>(T) ||
         !nbdl_spec::getMappedCppTypename(V).empty();
};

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

// Check that each get on a struct accesses one of its members
// and that no get on an alias that is not visible to C++ has a key.
llvm::LogicalResult checkStructGets(mlir::Operation* Root) {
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
      Rewriter.cloneRegionBefore(Overload, *To, To->end());
      To->getArgument(0).setType(AltStoreT);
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
      return Rewriter.notifyMatchFailure(Op, "alias is forward declared");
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

// Resolve the parents of stores and forward matches on store_compose
// once the loops are finalized (ie their invariant arguments are removed.)
llvm::LogicalResult resolveStoreParents(mlir::Operation* Root) {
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

// Check that every block argument of store type outside of a match-fn
// is introduced by a match-like operation and that every get_parent
// and get_root outside of a match-fn is resolved.
llvm::LogicalResult checkStoreParents(mlir::Operation* Root) {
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

// Report each path match outside of a match-fn
// that the flatten pass did not expand.
llvm::LogicalResult checkMatchPaths(mlir::Operation* Root) {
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

// Report why the flatten pass did not resolve a listen.
void diagnoseListen(nbdl_spec::ListenOp Op) {
  llvm::StringRef Reason;
  if (llvm::succeeded(resolveListenTarget(Op, /*Diagnose=*/true, Reason)))
    Op.emitError("unable to resolve listen");
}

// Report why the flatten pass did not resolve a notify.
void diagnoseNotify(nbdl_spec::NotifyOp Op) {
  if (!getMessageType(Op.getMessage()))
    Op.emitError("expecting a message of a single known type to notify");
  else if (!getRootStructType(Op.getSubject()))
    Op.emitError("the root of a notify must be a struct of a single "
                 "known type");
  else
    Op.emitError("unable to resolve notify");
}

// Report each listen and notify outside of a match-fn
// that the flatten pass did not resolve.
llvm::LogicalResult checkListenAndNotify(mlir::Operation* Root) {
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

// Erase each notify handler that has no listeners with each call on it.
void eraseEmptyNotifyHandlers(mlir::Operation* Root) {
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

// Set the result type of each get_path outside of a match-fn
// that the flatten pass left unresolved or report why it cannot be.
llvm::LogicalResult resolveStorePaths(mlir::Operation* Root) {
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

// Replace every !nbdl.cpp_alias (including nested types and attributes)
// with the type of its canonical typename (see getNamedCppType) and every
// !nbdl.qual_cpp_alias with its !nbdl.qual type. The flatten pass
// does this before the patterns are applied so they may compare C++ types.
llvm::LogicalResult canonicalizeCppAliases(mlir::Operation* Root,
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

    PS.add<InferVisitResultType>(SchirClangOpt.get(), Ctx);
    PS.add<InferMatchEachArgType>(SchirClangOpt.get(), Ctx);
    PS.add<InferMatchIfThenArgType>(Ctx);
    PS.add<InferLiftStoreType>(SchirClangOpt.get(), Ctx);
    PS.add<InferExtractType>(SchirClangOpt.get(), Ctx);
    PS.add<InferConstructType>(Ctx);
    PS.add<InlineExtract>(Ctx, mlir::PatternBenefit(2));
    PS.add<FlattenExtract>(Ctx);
    PS.add<InferGetType>(SchirClangOpt.get(), Ctx);
    PS.add<InferConstexprType>(SchirClangOpt.get(), Ctx);
    PS.add<InferMatchOverloadType>(SchirClangOpt.get(), Ctx);
    PS.add<InferFuncResultType>(Ctx);
    PS.add<InferLoopArgType>(Ctx);
    PS.add<SimplifySettledLoop>(Ctx);
    PS.add<InlineMatch>(SchirClangOpt.get(), Ctx);
    PS.add<FoldSelectedMatch>(SchirClangOpt.get(), Ctx,
                              mlir::PatternBenefit(2));
    PS.add<ForwardStoreComposeMatch>(Ctx);
    PS.add<ResolveGetParent>(Ctx);
    PS.add<ResolveGetRoot>(Ctx);
    PS.add<ResolveGetPath>(Ctx);
    PS.add<ExpandMatchPath>(Ctx, mlir::PatternBenefit(0));
    PS.add<ResolveListen>(Ctx);
    PS.add<ResolveNotify>(Ctx);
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

// Report each store_compose result that is returned or stored.
llvm::LogicalResult checkStoreComposeEscapes(mlir::Operation* Root) {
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

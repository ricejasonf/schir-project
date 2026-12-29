#include "FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/Twine.h>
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
using namespace nbdl_spec::flatten;

namespace {
// Return the first struct with a delayed definition among T and its
// nested types.
nbdl_spec::StructType findDelayedDefStruct(
    mlir::ModuleOp M, mlir::Type T,
    llvm::SmallPtrSetImpl<mlir::Type>& Visited) {
  if (!Visited.insert(T).second)
    return {};
  if (auto StructT = dyn_cast<nbdl_spec::StructType>(T)) {
    nbdl_spec::StructLike Def = nbdl_spec::lookupStructLike(M, StructT);
    if (Def && Def.hasDelayedDef())
      return StructT;
  }
  auto HasNested = dyn_cast<nbdl_spec::HasNestedTypes>(T);
  if (!HasNested)
    return {};
  llvm::SmallVector<mlir::Type, 4> Nested;
  HasNested.getNestedTypes(M, Nested);
  for (mlir::Type SubT : Nested)
    if (auto Found = findDelayedDefStruct(M, SubT, Visited))
      return Found;
  return {};
}

// Attach a note to Diag at the first visit in Root with an unresolved
// result and an argument whose type contains a struct with
// a delayed definition.
void attachIncompleteVisitArgNote(mlir::InFlightDiagnostic& Diag,
                                  mlir::Operation* Root) {
  Root->walk([&](nbdl_spec::VisitOp Visit) {
    if (!schir_common::isPlaceholder(Visit.getType()))
      return mlir::WalkResult::advance();
    auto M = Visit->getParentOfType<mlir::ModuleOp>();
    llvm::SmallPtrSet<mlir::Type, 8> Visited;
    for (mlir::Value Arg : Visit.getArgs()) {
      if (auto Incomplete =
            findDelayedDefStruct(M, Arg.getType(), Visited)) {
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

  // Limit the iterations of the greedy rewrite.
  static constexpr int64_t MaxIterations = 64;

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
    populateMatchPatterns(PS, SchirClangOpt.get());
    populateStorePathPatterns(PS);
    populateListenNotifyPatterns(PS);
    populateMemberPatterns(PS);
    populateLoopPatterns(PS);
    populateInlinePatterns(PS, SchirClangOpt.get());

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
    mlir::GreedyRewriteConfig Config;
    Config.setMaxIterations(MaxIterations);
    llvm::LogicalResult Converged =
      mlir::applyPatternsGreedily(Op, Patterns, Config);
    if (HasError)
      return llvm::failure();
    if (llvm::failed(Converged))
      return Op->emitError("nbdl-flatten did not converge after ")
        << MaxIterations << " iterations";
    return llvm::success();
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
  // Report both the unresolved members and each get of a missing member.
  bool HasError = llvm::failed(checkMembers(Op));
  HasError |= llvm::failed(checkStructGets(Op));
  if (HasError)
    return llvm::failure();

  // It is an error if any function result type was not inferred.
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
  if (llvm::failed(checkLoops(Op)))
    return llvm::failure();
  if (llvm::failed(checkStoreParents(Op)) ||
      llvm::failed(resolveStorePaths(Op)) ||
      llvm::failed(checkMatchPaths(Op)) ||
      llvm::failed(checkListenAndNotify(Op)))
    return llvm::failure();
  eraseEmptyNotifyHandlers(Op);
  eraseDistinctNames(Op);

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

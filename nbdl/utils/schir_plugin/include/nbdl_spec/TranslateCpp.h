// Copyright 2026 Jason Rice

#ifndef NBDL_SPEC_NBDL_TRANSLATE_CPP_H
#define NBDL_SPEC_NBDL_TRANSLATE_CPP_H

#include <nbdl_spec/NbdlDialect.h>
#include <schir/Source.h>
#include <schir/Value.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/IR/Value.h>

namespace nbdl_spec {

enum class TranslateMode {
  Definition,
  // Forward declare functions and incomplete structs, and fully define
  // complete structs.
  Declaration,
  // Define a C++ function that calls a function lowered to LLVM
  // via its C adapter (see the nbdl-c-adapter pass.)
  LLVMWrapper,
};

std::tuple<std::string, schir::SourceLocationEncoding*, mlir::Operation*>
translate_cpp(schir::LexerWriterFnRef FnRef, mlir::Operation* Op,
              TranslateMode Mode = TranslateMode::Definition);

// Provide customization point for writing subexpressions
using WriteExprFn = llvm::function_ref<void(mlir::Value)>;

// Map the type of V to a C++ typename if it is fully inferred and complete,
// or return an empty string.
std::string getMappedCppTypename(mlir::Value V);

// Write the RHS of a nbdl.visit.
std::pair<llvm::LogicalResult, std::string /*ErrMsg*/>
writeVisitExpr(nbdl_spec::VisitOp Op, llvm::raw_ostream& OS);

} // namespace nbdl_spec

#endif // NBDL_SPEC_NBDL_TRANSLATE_CPP_H

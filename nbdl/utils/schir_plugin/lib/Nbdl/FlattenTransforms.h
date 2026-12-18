// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Declare the transforms of the flatten pass and their shared helpers.
//
#ifndef NBDL_SPEC_LIB_FLATTEN_TRANSFORMS_H
#define NBDL_SPEC_LIB_FLATTEN_TRANSFORMS_H

#include <nbdl_spec/NbdlDialect.h>
#include <mlir/IR/PatternMatch.h>

namespace nbdl_spec::flatten {
// Return true if Op is within a closure within Root.
bool isInClosure(mlir::Operation* Op, mlir::Operation* Root);

// Add the patterns that resolve listen and notify to PS.
void populateListenNotifyPatterns(mlir::RewritePatternSet& PS);

// Report each listen and notify outside of a match-fn
// that the flatten pass did not resolve.
llvm::LogicalResult checkListenAndNotify(mlir::Operation* Root);

// Erase each notify handler that has no listeners with each call on it.
void eraseEmptyNotifyHandlers(mlir::Operation* Root);
} // namespace nbdl_spec::flatten

#endif

// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Declare the transforms of the flatten pass and their shared helpers.
//
#ifndef NBDL_SPEC_LIB_FLATTEN_TRANSFORMS_H
#define NBDL_SPEC_LIB_FLATTEN_TRANSFORMS_H

#include <nbdl_spec/NbdlDialect.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/SmallVector.h>
#include <mlir/IR/AttrTypeSubElements.h>
#include <mlir/IR/PatternMatch.h>
#include <mutex>
#include <string>
#include <utility>

namespace nbdl_spec::flatten {
// Return true if Op is within a closure within Root.
inline bool isInClosure(mlir::Operation* Op, mlir::Operation* Root) {
  for (mlir::Operation* Parent = Op->getParentOp();
       Parent && Parent != Root; Parent = Parent->getParentOp())
    if (isa<nbdl_spec::ClosureOp>(Parent))
      return true;
  return false;
}

// Return true if Op is in a match-fn or closure that is not inlined.
inline bool isInUninlinedBody(mlir::Operation* Op) {
  return Op->getParentOfType<nbdl_spec::DefineMatchFnOp>() ||
         isInClosure(Op, /*Root=*/nullptr);
}

// Return true if T is a closure (possibly lifted to a store.)
inline bool isClosureType(mlir::Type T) {
  if (mlir::Type AltT = nbdl_spec::getSingleAltT(T))
    T = AltT;
  return isa<nbdl_spec::ClosureType>(T);
}

// Get the continues of a loop.
inline llvm::SmallVector<nbdl_spec::ContinueOp, 4>
getContinues(nbdl_spec::LoopOp Loop) {
  llvm::SmallVector<nbdl_spec::ContinueOp, 4> Continues;
  Loop.walk([&](nbdl_spec::ContinueOp C) {
    if (C.getLoop() == Loop)
      Continues.push_back(C);
  });
  return Continues;
}

// Prevent patterns from concurrently accessing Clang.
struct SchirClangMutex {
  std::mutex Mutex;
  schir::SchirClangImpl* Impl;

  SchirClangMutex(schir::SchirClangImpl* Impl)
    : Impl(Impl)
  { }
};

// Get the !nbdl.struct type that a canonical C++ typename names in the
// module of From or its !nbdl.cpp type if there is none.
mlir::Type getNamedCppType(mlir::Operation* From, llvm::StringRef Typename);

// Get the name of a template that no other probe uses.
std::string getUniqueProbeName();

// Get the typename of a !nbdl.cpp type, of its qualified type, or of a store
// with it as the single alternative, and an empty string for any other type.
// Do not accept types that only map to C++; use getMappedCppTypename.
std::string getCppTypenameT(mlir::Type T);
std::string getCppTypename(mlir::Value V);

// Replace every !nbdl.cpp_alias (including nested types and attributes)
// with the type of its canonical typename (see getNamedCppType) and every
// !nbdl.qual_cpp_alias with its !nbdl.qual type. The flatten pass
// does this before the patterns are applied so they may compare C++ types.
llvm::LogicalResult canonicalizeCppAliases(mlir::Operation* Root,
                                           SchirClangMutex& SCM);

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
  WithSchirClang(llvm::function_ref<void(schir::SchirClang&)> Fn) const;

  // Add T to Alts once, adding each alternative of a raw variant instead,
  // and emit an error at Op on failure.
  llvm::LogicalResult addFlatAlts(mlir::Operation* Op, mlir::Type T,
                          llvm::SmallVectorImpl<mlir::Type>& Alts) const;

  // Get the store of the flat alternatives of T or null on failure.
  nbdl_spec::StoreType getFlatStoreType(mlir::Operation* Op,
                                        mlir::Type T) const;

  // Get the canonical C++ typename of literal type T
  // or an empty string if it cannot be determined.
  std::string getLiteralCppTypename(mlir::Location L, mlir::Type T) const;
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

// Replace the distinct names that a body declares in one copy of it.
class DistinctNameRenamer {
  llvm::DenseMap<nbdl_spec::MemberNameType, nbdl_spec::MemberNameType> Names;
  mlir::AttrTypeReplacer Replacer;

public:
  // Choose names that are not declared in the function that contains Dest.
  DistinctNameRenamer(mlir::Region& Body, mlir::Operation* Dest);
  DistinctNameRenamer(DistinctNameRenamer const&) = delete;

  // Replace the names in a copied operation of the body.
  void rename(mlir::Operation* Copy);
};

// Erase each declaration of a distinct name outside of a match-fn.
void eraseDistinctNames(mlir::Operation* Root);

// Add the patterns that infer types to PS.
void populateInferPatterns(mlir::RewritePatternSet& PS, SchirClangMutex* SCM);

// Check that each get on a struct accesses one of its members
// and that no get on an alias that is not visible to C++ has a key.
llvm::LogicalResult checkStructGets(mlir::Operation* Root);

// Add the patterns that replace a match with its selected overload to PS.
void populateMatchPatterns(mlir::RewritePatternSet& PS, SchirClangMutex* SCM);

// Add the patterns that resolve the paths, parents, and roots of stores to PS.
void populateStorePathPatterns(mlir::RewritePatternSet& PS);

// Check that every block argument of store type outside of a match-fn
// is introduced by a match-like operation and that every get_parent
// and get_root outside of a match-fn is resolved.
llvm::LogicalResult checkStoreParents(mlir::Operation* Root);

// Report each path match outside of a match-fn
// that the flatten pass did not expand.
llvm::LogicalResult checkMatchPaths(mlir::Operation* Root);

// Set the result type of each get_path outside of a match-fn
// that the flatten pass left unresolved or report why it cannot be.
llvm::LogicalResult resolveStorePaths(mlir::Operation* Root);

// Report each store_compose result that is returned or stored.
llvm::LogicalResult checkStoreComposeEscapes(mlir::Operation* Root);

// Add the patterns that resolve listen and notify to PS.
void populateListenNotifyPatterns(mlir::RewritePatternSet& PS);

// Report each listen and notify outside of a match-fn
// that the flatten pass did not resolve.
llvm::LogicalResult checkListenAndNotify(mlir::Operation* Root);

// Erase each notify handler that has no listeners with each call on it.
void eraseEmptyNotifyHandlers(mlir::Operation* Root);

// Add the pattern that moves members from init functions to structs to PS.
void populateMemberPatterns(mlir::RewritePatternSet& PS);

// Report each member outside of a match-fn that the flatten pass did not
// move to a struct.
llvm::LogicalResult checkMembers(mlir::Operation* Root);

// Add the patterns that simplify loops to PS.
void populateLoopPatterns(mlir::RewritePatternSet& PS);

// Check that each loop passes its names and closures unchanged and has a
// base case.
llvm::LogicalResult checkLoops(mlir::Operation* Root);

// Add the patterns that inline visits and extracts to PS.
void populateInlinePatterns(mlir::RewritePatternSet& PS, SchirClangMutex* SCM);
} // namespace nbdl_spec::flatten

#endif

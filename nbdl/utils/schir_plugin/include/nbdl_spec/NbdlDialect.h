#ifndef NBDL_SPEC_NBDL_DIALECT_H
#define NBDL_SPEC_NBDL_DIALECT_H

#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/IR/BuiltinOps.h>
#include <mlir/IR/Dialect.h>
#include <mlir/IR/OpDefinition.h>
#include <mlir/Interfaces/ControlFlowInterfaces.h>
#include <mlir/Interfaces/InferTypeOpInterface.h>
#include <mlir/Interfaces/SideEffectInterfaces.h>
#include <schir_common/Interfaces.h>
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/StringRef.h>
#include <string>

namespace schir {
class SchirClangImpl;
}

namespace nbdl_spec {
using mlir::func::CallOp;
using mlir::func::FuncOp;
using mlir::StringAttr;

llvm::LogicalResult runFlattenPass(mlir::Operation* Op,
        schir::SchirClangImpl* SchirClangImpl = nullptr);

// Run the flatten pass with the passes of the given pipeline strings
// until a fixed point is reached. It is an error if the result type
// of any function is not inferred (ie it is still a placeholder.)
llvm::LogicalResult runInferencePasses(mlir::Operation* Op,
        schir::SchirClangImpl* SchirClangImpl,
        llvm::ArrayRef<std::string> Pipelines);

// Register passes that can be run via a pass pipeline string.
void registerPasses();

// Attach the ValueAccess interface to nbdl operations.
void registerValueAccess(mlir::DialectRegistry& Registry);

// The attribute that marks a function to be called from C++ via a
// C adapter created by the nbdl-c-adapter pass. Its value is the
// function type before lowering to LLVM.
inline constexpr llvm::StringLiteral CAdapterAttrName = "nbdl.c_adapter";

// Mark a C++-visible struct whose C++ class is only declared until its
// definition is written after inference.
inline constexpr llvm::StringLiteral DelayedDefAttrName =
  "nbdl.delayed_def";

// The attribute that marks a function created by the flatten pass to
// notify the listeners of a message type on a root type. Its parameters
// are the root, as an lvalue reference, and the message.
inline constexpr llvm::StringLiteral NotifyHandlerAttrName =
  "nbdl.notify_handler";

// The attribute that marks a function to become the entry point of a
// shader in the nbdl-to-spirv pass. Its value is a dictionary of the
// entry point name, execution model, and the interface variable of each
// parameter and result.
inline constexpr llvm::StringLiteral ShaderEntryAttrName =
  "nbdl.shader_entry";

// Mark a definition that its module exports to C++.
inline constexpr llvm::StringLiteral ExportCppAttrName =
  "nbdl.export_cpp";

// Mark a definition that its module exports to C.
inline constexpr llvm::StringLiteral ExportCAttrName =
  "nbdl.export_c";

// Return true if a function is a private definition.
inline bool hasInternalLinkage(mlir::func::FuncOp Fn) {
  return Fn.isPrivate() && !Fn.isExternal();
}

// Mark a copy of a definition that another module owns.
inline constexpr llvm::StringLiteral ImportedAttrName =
  "nbdl.imported";

// Get the C linkage name of the adapter for a function lowered to LLVM
// given its symbol name.
// Each name component is prefixed with its length.
//  e.g. ::foo::add_i32 -> nbdl_c_3foo7add_i32
std::string getCAdapterName(llvm::StringRef SymName);
}

namespace nbdl_spec {
// Check that no region of an op with the RestrictEffects trait holds a
// nbdl.scope outside of closures, match-fns, and nested ops with the trait.
llvm::LogicalResult checkRestrictEffects(mlir::Operation* Op);

namespace OpTrait {
// Define the C++ trait of Nbdl_RestrictEffects (see Nbdl.td).
template <typename ConcreteType>
class RestrictEffects
    : public mlir::OpTrait::TraitBase<ConcreteType, RestrictEffects> {};
} // namespace OpTrait

// Define the reference kind of a !nbdl.qual type.
enum class RefKind : uint8_t {
  None,
  LValue,
  RValue,
};
} // namespace nbdl_spec

// Include the generated header files
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"

#include "nbdl_spec/NbdlDialect.h.inc"

#include "nbdl_spec/NbdlTypeInterfaces.h.inc"

#define GET_TYPEDEF_CLASSES
#include "nbdl_spec/NbdlTypes.h.inc"

#define GET_ATTRDEF_CLASSES
#include "nbdl_spec/NbdlAttrs.h.inc"

#include "nbdl_spec/NbdlInterfaces.h.inc"

#define GET_OP_CLASSES
#include "nbdl_spec/NbdlOps.h.inc"
#pragma clang diagnostic pop

namespace nbdl_spec {
// Get the initial value of a block argument of a nbdl.loop (repeatedly)
// assuming that every iteration passes it unchanged. Otherwise, return V.
mlir::Value lookThroughLoopArgs(mlir::Value V);

// Get the store that a match of Store with Key matches through each
// store_compose whose key type differs from that of Key (ie the store
// whose element it matches) or null if a key type is not yet inferred.
mlir::Value lookThroughStoreCompose(mlir::Value Store, mlir::Value Key);

// Indicate if Prefix may resolve to the prefix of P.
bool isPathPrefix(PathType Prefix, PathType P);

// Indicate if the keys of Prefix are exactly the first keys of P.
bool isPathPrefixExact(PathType Prefix, PathType P);

// Indicate if A may resolve to a prefix of B or vice versa.
bool mayAliasPaths(PathType A, PathType B);

// Hold the root store of a store and the path of the store from it.
struct RootedPath {
  mlir::Value Root;
  PathType Path;
};

// Get the parent of Store through the stores it is a view of or null if
// it is not known, setting Last, if given, to the store it stops at.
mlir::Value getParentStore(mlir::Value Store, mlir::Value* Last = nullptr);

// Get the root of Store through views and parents or null if it is not
// known, setting Last, if given, to the store it stops at.
mlir::Value getRootStore(mlir::Value Store, mlir::Value* Last = nullptr);

// Get the root and path of Store
// or fail, emitting an error at Op if Diagnose is set.
mlir::FailureOr<RootedPath> resolveStorePath(mlir::Operation* Op,
                                             mlir::Value Store,
                                             bool Diagnose);

// Get the root of the element that Match selects from and the path of
// the element from it or fail.
mlir::FailureOr<RootedPath> resolveMatchedPath(MatchOp Match);

// Indicate if Owner may own Store as a part of its object, by their paths
// from a root, or by their roots if a path does not resolve.
bool mayOwnStore(mlir::Operation* Op, mlir::Value Owner, mlir::Value Store);

// Get the path that the key of a path match selects
// or null if Op is not a path match.
PathType getMatchPath(MatchOp Op);

// Get the FuncNameOp that defines V or null if V is not a function name.
FuncNameOp getFuncName(mlir::Value V);

// Look up the DefineStructOp of a struct type in the module of From.
DefineStructOp lookupStruct(mlir::Operation* From, StructType T);

// Look up the definition of a struct type (ie a struct or an alias)
// in the module of From.
StructLike lookupStructLike(mlir::Operation* From, StructType T);

// Look up the definition of a struct type (ie a struct or an alias)
// in module M.
StructLike lookupStructLike(mlir::ModuleOp M, StructType T);

// Return true if a struct or alias is private.
inline bool hasInternalLinkage(StructLike Def) {
  return mlir::SymbolTable::getSymbolVisibility(Def) ==
         mlir::SymbolTable::Visibility::Private;
}

// Look up the type of the C++-visible struct or alias with the canonical
// C++ typename Typename in the module of From.
StructType lookupCppStructType(mlir::Operation* From,
                               llvm::StringRef Typename);

// Get the C++ typename of a struct type that has a C++ definition
// or an empty string if it has none.
std::string getDefinedStructCppTypename(mlir::Operation* From, StructType T);

// Find the first struct in T that is not visible to C++.
StructType findLowerableStruct(mlir::Type T);

// Get the ClosureOp that defines V or null if V is not a closure.
ClosureOp getClosure(mlir::Value V);

// Get the ReturnClosureOp that defines V or null if there is none.
ReturnClosureOp getReturnClosure(mlir::Value V);

// Return true if T is a !nbdl.cpp of a ::nbdl::raw_variant.
bool isRawVariantCppType(mlir::Type T);

// Return true if a CastArgOp can cast an argument of type From to a
// parameter of type To.
bool isValidCastArg(mlir::Type From, mlir::Type To);

// Return true if T is a stable struct.
bool isStableStruct(mlir::Type T);

// Return true if T is a reference to a stable struct.
bool isStableRef(mlir::Type T);

// Return true if V is captured without changing its address: the result
// of a construct or a by-value result of a visit or call whose only use is
// captured by the op directly after it.
bool isPureCapture(mlir::Value V);

// Return true if T is a placeholder or a
// !nbdl.store with no resolved alternatives.
bool needsResolveT(mlir::Type T);
inline bool needsResolve(mlir::Value V) {
  return needsResolveT(V.getType());
}

// Get the single alternative of a store type or null if there is none.
mlir::Type getSingleAltT(mlir::Type T);
inline mlir::Type getSingleAlt(mlir::Value V) {
  return getSingleAltT(V.getType());
}

// Get the unqualified type of a !nbdl.qual or T if it is not one.
mlir::Type removeCVRef(mlir::Type T);

// Get the type of the store that lifts a value of type T.
StoreType getLiftedStoreType(mlir::Type T);

// Get the ExtractOp whose callback V is or null if there is none.
ExtractOp getExtractOfCallback(mlir::Value V);

// Get the type that a visit on the callback of an extract passes
// or null if it is not yet inferred or invalid.
mlir::Type getExtractedType(VisitOp Visit);

// Check that each visit on a function within its own body (ie a
// recursive visit) is in tail position and that there is a base case.
llvm::LogicalResult verifyRecursiveVisits(DefineMatchFnOp Fn);
}

#endif

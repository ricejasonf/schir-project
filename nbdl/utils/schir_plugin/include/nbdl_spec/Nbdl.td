// Nbdl.td - MLIR Dialect Definitions for Nbdl
//
// Copyright Jason Rice 2025
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//
#ifndef NBDL_DIALECT_TD
#define NBDL_DIALECT_TD

include "mlir/IR/AttrTypeBase.td"
include "mlir/IR/OpBase.td"
include "mlir/IR/SymbolInterfaces.td"
include "mlir/Interfaces/InferTypeOpInterface.td"
include "mlir/Interfaces/SideEffectInterfaces.td"
include "schir_common/Interfaces.td"

def Nbdl_Dialect : Dialect {
  let name = "nbdl";
  let cppNamespace = "nbdl_spec";
  let useDefaultTypePrinterParser = 1;
  let extraClassDeclaration = [{
    // Create a symbol name that is unique in the context with the name of
    // a module as its mangled prefix.
    std::string mangleAnonymousId(mlir::ModuleOp M);

  private:
    int32_t AnonymousIdCount = 0;
  }];
}

def Nbdl_Empty : TypeDef<Nbdl_Dialect, "Empty", []> {
  let mnemonic = "empty";
  let description = [{
    We define empty_type as a type whose with no
    state either compile-time or run-time.

    This serves as the identity element for sum types.
  }];
}

def Nbdl_Unit : TypeDef<Nbdl_Dialect, "Unit", []> {
  let mnemonic = "unit";
  let description = [{
    We define unit_type to have a single possible
    compile-time and run-time state.

    This serves as the identity element for product types.
  }];
}

def Nbdl_Unknown : TypeDef<Nbdl_Dialect, "Unknown",
                           [SchirCommon_PlaceholderLike]> {
  let mnemonic = "unknown";
  let description = [{
    A placeholder for the type of a value that is not yet inferred
    and is not necessarily a store.
  }];
}

def Nbdl_CppLike : TypeInterface<"CppLikeType"> {
  let description = [{
    Provide the C++ typename of a type that represents a single C++ type
    and the canonical !nbdl.cpp type of it if it is known.
  }];
  let cppNamespace = "nbdl_spec";
  let methods = [
    InterfaceMethod<
      [{Get the C++ typename.}],
      /*ReturnType*/"llvm::StringRef",
      /*MethodName*/"getCppTypename">,
    InterfaceMethod<[{
      Get the canonical !nbdl.cpp type with the cvref qualifiers
      stripped or null if it is not yet canonicalized.
      }],
      /*ReturnType*/"mlir::Type",
      /*MethodName*/"getCppType",
      /*Args*/(ins),
      /*MethodBody*/[{}],
      /*DefaultImplementation*/[{ return {}; }]>
  ];
}

def Nbdl_CastArgInput : TypeInterface<"CastArgInputType"> {
  let description = [{
    Opt in to nbdl.cast_arg specifying legal casts from instances of
    this type.
  }];
  let cppNamespace = "nbdl_spec";
  let methods = [
    InterfaceMethod<
      [{Return true if a value of this type may be cast to type To.}],
      /*ReturnType*/"bool",
      /*MethodName*/"isLegalCastArgTo",
      /*Args*/(ins "mlir::Type":$To)>
  ];
}

def Nbdl_HasNestedTypes : TypeInterface<"HasNestedTypes"> {
  let description = [{
    Provide the nested types of a type, which are the types it depends
    on: its type parameters or, for a type that names a definition,
    the types of its members found by lookup in a module. A type that
    depends on other types must implement this interface.
  }];
  let cppNamespace = "nbdl_spec";
  let methods = [
    InterfaceMethod<[{
      Append the types nested in this type to Result using Module
      to look up a definition.
      }],
      /*ReturnType*/"void",
      /*MethodName*/"getNestedTypes",
      /*Args*/(ins "mlir::ModuleOp":$Module,
                   "llvm::SmallVectorImpl<mlir::Type>&":$Result)>
  ];
}

def Nbdl_Cpp : TypeDef<Nbdl_Dialect, "Cpp",
    [DeclareTypeInterfaceMethods<Nbdl_CppLike, ["getCppType"]>,
     DeclareTypeInterfaceMethods<Nbdl_CastArgInput>]> {
  let mnemonic = "cpp";
  let description = [{
    Represent a single C++ typename. The typename should
    be fully namespace qualified.
  }];
  let parameters = (ins StringRefParameter<>:$cpp_typename);
  let assemblyFormat = "`<` $cpp_typename `>`";
}

def Nbdl_CppAlias : TypeDef<Nbdl_Dialect, "CppAlias", [Nbdl_CppLike]> {
  let mnemonic = "cpp_alias";
  let description = [{
    Represent a C++ typename as it is written which is not necessarily
    canonical (or even valid.) The flatten pass replaces it with the
    !nbdl.struct type of the C++-visible struct or alias in the module
    with the canonical typename or with the !nbdl.cpp type of the
    canonical typename if there is none.
  }];
  let parameters = (ins StringRefParameter<>:$cpp_typename);
  let assemblyFormat = "`<` $cpp_typename `>`";
}

def Nbdl_QualCppAlias : TypeDef<Nbdl_Dialect, "QualCppAlias", [Nbdl_CppLike]> {
  let mnemonic = "qual_cpp_alias";
  let description = [{
    Represent a C++ typename as it is written including its cvref
    qualifiers. The flatten pass replaces it with the !nbdl.qual
    type of its canonical typename. It is never an alternative of a
    store. Lifting a value of this type to a store gives a store of
    the !nbdl.cpp_alias of the same typename.
  }];
  let parameters = (ins StringRefParameter<>:$cpp_typename);
  let assemblyFormat = "`<` $cpp_typename `>`";
}

def Nbdl_Qual : TypeDef<Nbdl_Dialect, "Qual",
    [DeclareTypeInterfaceMethods<Nbdl_CastArgInput>,
     DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "qual";
  let description = [{
    Represent a type with added cvref qualifiers.
    Currently only !nbdl.cpp or !nbdl.struct types are supported.

    Examples:
      !nbdl.qual<!nbdl.struct<@tally>, lvalue_ref>
      !nbdl.qual<!nbdl.cpp<"foo::counter">, const, lvalue_ref>
  }];
  let parameters = (ins "mlir::Type":$unqualified_type,
                        "bool":$is_const,
                        "bool":$is_volatile,
                        "RefKind":$ref_kind);
  let hasCustomAssemblyFormat = 1;
  let genVerifyDecl = 1;
  let extraClassDeclaration = [{
    bool isReference() const { return getRefKind() != RefKind::None; }

    // Get the same unqualified type with other qualifiers.
    QualType withQualifiers(bool IsConst, bool IsVolatile,
                            RefKind Ref) const {
      return get(getContext(), getUnqualifiedType(), IsConst, IsVolatile,
                 Ref);
    }
  }];
}

def Nbdl_Store : TypeDef<Nbdl_Dialect, "Store",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "store";
  let description = [{
    An object of store type represents a member of our state graph
    potentially having multiple runtime alternatives.
    If the list of alternatives is empty, then the set of alternatives
    is considered to be unknown.

    See Empty for explicitly zero alternatives.

    An alternative is never a !nbdl.raw_variant since its types are
    the alternatives.
  }];

  // Array of strings that are each a c++ typename.
  let parameters = (ins OptionalArrayRefParameter<"mlir::TypeAttr">:$alts);
  let assemblyFormat = "(`<` $alts^ `>`)?";
  let genVerifyDecl = 1;

  let skipDefaultBuilders = 1;
  let builders = [
    TypeBuilder<(ins "llvm::ArrayRef<mlir::TypeAttr>":$TypeAttrs)>,
    TypeBuilder<(ins), [{
      return Base::get($_ctxt, llvm::ArrayRef<mlir::TypeAttr>());
    }]>
  ];
}

def Nbdl_Tag : TypeDef<Nbdl_Dialect, "Tag",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "tag";
  let description = [{
    Represent a value of a tag type which is an empty type that only
    carries information at compile-time (e.g. a C++ type with a default
    constructor and no state.)
  }];
  let parameters = (ins "mlir::TypeAttr":$type);
  let assemblyFormat = "`<` $type `>`";
}

def Nbdl_MemberName : TypeDef<Nbdl_Dialect, "MemberName"> {
  let mnemonic = "member_name";
  let description = [{
    Represent member name for use as a key to denote access
    to a member of a struct or for use as a visitor to denote
    a member function call. The name has no leading dot.

    For C++ targets, this should be a valid C++ identifier.
  }];
  let parameters = (ins StringRefParameter<>:$name);
  let assemblyFormat = "`<` $name `>`";
}

def Nbdl_FuncName : TypeDef<Nbdl_Dialect, "FuncName"> {
  let mnemonic = "func_name";
  let description = [{
    Represent the type of a result of lifting the symbol
    name of a function (ie a FuncOp or DefineMatchFnOp) to a value.
  }];
  let parameters = (ins "::mlir::FlatSymbolRefAttr":$name);
  let assemblyFormat = "`<` $name `>`";
}

def Nbdl_Struct : TypeDef<Nbdl_Dialect, "Struct",
    [DeclareTypeInterfaceMethods<Nbdl_CastArgInput>,
     DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "struct";
  let description = [{
    Represent an instance of a struct defined by a DefineStructOp
    or of a strong alias defined by a DefineAliasOp.
    Mark a struct that is visible to C++ with `cpp` and a struct whose
    instances are never copied or moved with `stable`. Each flag mirrors
    the definition, so build the type with `getStructType` of the
    definition.
  }];
  let parameters = (ins "::mlir::FlatSymbolRefAttr":$name, "bool":$cpp,
                        "bool":$stable);
  let hasCustomAssemblyFormat = 1;
}

def Nbdl_StructName : TypeDef<Nbdl_Dialect, "StructName"> {
  let mnemonic = "struct_name";
  let description = [{
    Represent the type of a result of lifting the symbol
    name of a struct (ie a DefineStructOp) to a value.
  }];
  let parameters = (ins "::mlir::FlatSymbolRefAttr":$name);
  let assemblyFormat = "`<` $name `>`";
}

def Nbdl_Tuple : TypeDef<Nbdl_Dialect, "Tuple",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "tuple";
  let description = [{
    Represent a product of element types with no name. nbdl-lower
    converts each !nbdl.struct to the tuple of its member types (in order
    of definition) so the result can be lowered to LLVM or SPIRV.
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$types);
  let assemblyFormat = "`<` $types `>`";
  let genVerifyDecl = 1;
}

def Nbdl_RawVariant : TypeDef<Nbdl_Dialect, "RawVariant",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "raw_variant";
  let description = [{
    Represent a raw value (not a store) that holds a value of one of
    at least two distinct types in order. None of its types is a
    !nbdl.raw_variant or a ::nbdl::raw_variant, since the types of a
    nested variant would be alternatives of this one.

    For C++ targets, this maps to ::nbdl::raw_variant.
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$types);
  let assemblyFormat = "`<` $types `>`";
  let genVerifyDecl = 1;
}

def Nbdl_VariantHolder : TypeDef<Nbdl_Dialect, "VariantHolder",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "variant_holder";
  let description = [{
    Represent a value that holds a value of one of its types, which are
    distinct and in order, with the semantics of nbdl::variant_holder.
    Unlike a !nbdl.raw_variant, its types are not flattened into a store
    that holds it.

    For C++ targets, this maps to ::nbdl::variant_holder.
  }];
  let parameters = (ins ArrayRefParameter<"::mlir::Type">:$types);
  let assemblyFormat = "`<` $types `>`";
  let genVerifyDecl = 1;
}

def Nbdl_Closure : TypeDef<Nbdl_Dialect, "Closure"> {
  let mnemonic = "closure";
  let description = [{
    Represent the type of the result of a ClosureOp.
  }];
}

def Nbdl_String : TypeDef<Nbdl_Dialect, "String"> {
  let mnemonic = "string";
  let description = [{
    Represent a string literal.

    For C++ targets, this maps to std::string_view.
  }];
}

def Nbdl_Match : TypeDef<Nbdl_Dialect, "Match",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "match";
  let description = [{
    Represent the selection of the alternative of a node of the state
    tree by a match overload as a key of a path.
  }];
  let parameters = (ins "mlir::TypeAttr":$type);
  let assemblyFormat = "`<` $type `>`";
}

def Nbdl_Path : TypeDef<Nbdl_Dialect, "Path",
    [DeclareTypeInterfaceMethods<Nbdl_HasNestedTypes>]> {
  let mnemonic = "path";
  let description = [{
    Represent a static path to a node of the state tree of a context.
    If the list of keys is empty, then the path is not yet resolved.
    The path of a root has the unit type as its only key.

    Each key is one of:
      - a !nbdl.member_name,
      - a !nbdl.tag whose value is the key,
      - a nested !nbdl.path whose value at runtime is the key,
      - a !nbdl.match that selects an alternative of the node.
  }];
  let parameters = (ins OptionalArrayRefParameter<"mlir::TypeAttr">:$keys);
  let assemblyFormat = "(`<` $keys^ `>`)?";
  let genVerifyDecl = 1;
  let extraClassDeclaration = [{
    bool isResolved() const { return !getKeys().empty(); }
    bool isRoot() const {
      return getKeys().size() == 1 &&
             ::llvm::isa<UnitType>(getKeys().front().getValue());
    }
  }];
}

def Nbdl_Type : AnyTypeOf<[Nbdl_Store,
                           Nbdl_Unit,
                           Nbdl_Tag]>;

// Accept a type whose value is empty and carries information only at
// compile-time (ie a tag or a static path).
def Nbdl_TagLike : AnyTypeOf<[Nbdl_Tag, Nbdl_Path]>;

// Implicitly default to the unit type for keys.
// Keys may be any value (e.g. a literal or member name.)
def Nbdl_Key : Optional<AnyType>;

// Treat an op as having no side effects. Reject a nbdl.scope (ie sequenced
// operations) in its body, including the bodies of match-fns and closures
// inlined into it, and leave any other side effect in its body unspecified.
def Nbdl_RestrictEffectsTrait : NativeOpTrait<"RestrictEffects"> {
  let cppNamespace = "::nbdl_spec::OpTrait";
}
def Nbdl_RestrictEffects : TraitList<[NoMemoryEffect,
                                      Nbdl_RestrictEffectsTrait]>;

class Nbdl_Op<string mnemonic, list<Trait> traits = []> :
    Op<Nbdl_Dialect, mnemonic, traits>;

def Nbdl_MatchLike : OpInterface<"MatchLike"> {
  let cppNamespace = "::nbdl_spec";
  let description = [{
    Introduce stores (as block arguments or results) whose parent node
    in the state tree is a value in scope of the operation.

    A store may instead be a view of an operand (e.g. a match
    with a unit key) so it has the parent of that operand.
  }];

  let methods = [
    InterfaceMethod<[{
        Get the value that is the parent node of a store introduced by
        the operation or null if it is not known.
      }],
      "::mlir::Value", "getParentStore", (ins "::mlir::Value":$store)>,
    InterfaceMethod<[{
        Get the value that a store introduced by the operation is a
        view of or null if there is none.
      }],
      "::mlir::Value", "getAliasedStore", (ins "::mlir::Value":$store)>
  ];
}

def Nbdl_StructLike : OpInterface<"StructLike"> {
  let cppNamespace = "::nbdl_spec";
  let description = [{
    Define a type named by `!nbdl.struct<@sym_name>` such as a struct
    (ie a DefineStructOp) or a strong alias (ie a DefineAliasOp.)

    A private definition has internal linkage. In C++, its class is a member
    of an anonymous namespace within the namespace of its symbol name.
  }];

  let methods = [
    InterfaceMethod<"Return true if the operation defines a strong alias.",
      "bool", "isAlias">,
    InterfaceMethod<"Return true if the type is visible to C++.",
      "bool", "getCpp">,
    InterfaceMethod<"Return true if an instance is never copied or moved.",
      "bool", "getStable">,
    InterfaceMethod<[{
        Return true if no type of a value that the type holds is
        unresolved or contains an incomplete struct.
      }],
      "bool", "isComplete">,
    InterfaceMethod<"Get the !nbdl.struct type that names the type.",
      "::nbdl_spec::StructType", "getStructType", (ins), [{}], [{
        return ::nbdl_spec::StructType::get($_op->getContext(),
            ::mlir::FlatSymbolRefAttr::get($_op.getSymNameAttr()),
            $_op.getCpp(), $_op.getStable());
      }]>,
    InterfaceMethod<[{
        Return true if the C++ class of the type is only declared until
        its definition is written after inference.
      }],
      "bool", "hasDelayedDef", (ins), [{}], [{
        return $_op->hasAttr(::nbdl_spec::DelayedDefAttrName);
      }]>
  ];
}

def Nbdl_LiteralOp : Nbdl_Op<"literal", []> {
  let description = [{
    Represent a literal such as an int, float, or string
    that is liftable to some compile-time object
    possibly in C++. Only i32, f32, and strings are supported.
  }];

  let arguments = (ins AnyAttrOf<[I32Attr, F32Attr, StrAttr]>:$value);
  let results   = (outs AnyType:$result);
}

def Nbdl_GetOp : Nbdl_Op<"get", [
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let summary = "get";
  let description = [{
  }];
  let arguments = (ins Nbdl_Type:$state,
                       Nbdl_Key:$key);
  let results   = (outs Nbdl_Type:$result);
  let extraClassDeclaration = [{
    bool hasUnitKey() {
      return !getKey() ||
        ::llvm::isa<::nbdl_spec::UnitType>(getKey().getType());
    }
  }];
}

def Nbdl_MatchOp : Nbdl_Op<"match", [Terminator,
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let summary = "match";
  let description = [{
    Given a nbdl::Store and, optionally, a key,
    `match` visits an element contained within that Store using a
    continuation for each of the possible specified overloads.

    Each overload is checked linearly until a matching overload
    is found.  It is an error if there exists an alternative for
    which there exists no matching overload.

    For an example, a `std::unordered_map<int, std::string>` is a store
    that can provide access to a contained element with a key `5`. If the
    element does not exist some `not_found` alternative is matched.
    Alternatively, a `std::variant<Foo, Bar>` is a store that
    also provides access to its contained element without a key
    (ie it is just unwrapped). This requires a visitor to be overloaded
    with every possible alternative.

    Match with a key of type !nbdl.path expands to nested matches for each
    key in the path or `not_matched`.
  }];

  let arguments = (ins Nbdl_Type:$store,
                       Nbdl_Key:$key);
  let results = (outs);
  let regions = (region VariadicRegion<SizedRegion<1>>:$overloads);
  let extraClassDeclaration = [{
    bool hasUnitKey() {
      return !getKey() ||
        ::llvm::isa<::nbdl_spec::UnitType>(getKey().getType());
    }
  }];
}

def Nbdl_GetParentOp : Nbdl_Op<"get_parent", []> {
  let description = [{
    Get the parent node of a store in the state tree.
    The flatten pass replaces the result with the parent store which
    is a value in scope (see MatchLike.) It is an error if the store
    is a root (ie the result of a LiftStoreOp.)
  }];

  let arguments = (ins Nbdl_Store:$store);
  let results = (outs Nbdl_Store:$result);
}

def Nbdl_GetRootOp : Nbdl_Op<"get_root", []> {
  let description = [{
    Get the root of the state tree of a store (ie the result of a
    LiftStoreOp) which is the store itself if it is a root.
    The flatten pass replaces the result with the root by applying
    GetParentOp until it reaches a root.
  }];

  let arguments = (ins Nbdl_Store:$store);
  let results = (outs Nbdl_Store:$result);
}

def Nbdl_GetPathOp : Nbdl_Op<"get_path", []> {
  let description = [{
    Get the canonically unique static path of a distinct store object from its
    root. The result type is the unresolved !nbdl.path until it is inferred
    as the path of the store. Roots are only the result of a LiftStoreOp.
  }];

  let arguments = (ins Nbdl_Store:$store);
  let results = (outs Nbdl_Path:$result);
}

def Nbdl_NoOp : Nbdl_Op<"noop", [Terminator]> {
  let description = [{
    NoOp visits a store but does nothing except mark it as used.
  }];
  let arguments = (ins Nbdl_Type:$arg);
  let results = (outs);
}

def Nbdl_MatchIfOp : Nbdl_Op<"match_if", [Terminator,
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let description = [{
    Provide a branch on the result of a conditional.
    Note that, like MatchOp, the operation has no result.
  }];

  let arguments = (ins AnyType:$cond);
  let regions   = (region SizedRegion<1>:$thenRegion,
                          SizedRegion<1>:$elseRegion);
}

def Nbdl_ConstexprOp : Nbdl_Op<"constexpr", []> {
  let description = [{
    The result of a constant expression in C++.
    The result type is !nbdl.unknown until it is inferred.
  }];
  let arguments = (ins StrAttr:$expr);
  let results = (outs AnyType:$result);
}

def Nbdl_TagOp : Nbdl_Op<"tag", [Pure]> {
  let description = [{
    Create the value of a tag type for use as a key. The value of a path
    type is the key of a path match, which expands into nested matches before
    translation to C++.
  }];
  let results = (outs Nbdl_TagLike:$result);
}

def Nbdl_MemberNameOp : Nbdl_Op<"member_name", [Pure]> {
  let description = [{
    Denote a member name as a store-like value.
  }];

  let results = (outs Nbdl_MemberName:$result);
  let extraClassDeclaration = [{
    ::llvm::StringRef getName() { return getResult().getType().getName(); }
  }];
}

def Nbdl_DistinctNameOp : Nbdl_Op<"distinct_name", []> {
  let description = [{
    Declare that the name type $type is made in this body, so each copy of
    the body has a name of its own. The name is `nbdl_tag_<N>`, or
    `nbdl_tag_<N>_<K>` in a copy. Code that only uses a name of an enclosing
    body does not declare it, so its copies share that name.

    The name is an attribute and not a result, so it can be used outside of
    the nbdl.scope that the declaration is in.

    The operation has no traits because it must not be erased before the
    body is copied. It is erased after inference except in a match-fn,
    which other libraries may still inline.
  }];

  let arguments = (ins TypeAttrOf<Nbdl_MemberName>:$type);
  let results = (outs);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    ::llvm::StringRef getName() { return getType().getName(); }

    static ::llvm::StringRef getNamePrefix() { return "nbdl_tag_"; }

    // Get the name without the suffix of a copy.
    ::llvm::StringRef getBaseName();
  }];
}

def Nbdl_FuncNameOp : Nbdl_Op<"func_name", [Pure]> {
  let description = [{
    Lift the symbol name of a function (ie a FuncOp or DefineMatchFnOp)
    to a store-like value.
  }];

  let arguments = (ins FlatSymbolRefAttr:$name);
  let results = (outs Nbdl_FuncName:$result);
  let hasVerifier = 1;
}

def Nbdl_StructNameOp : Nbdl_Op<"struct_name", [Pure]> {
  let description = [{
    Lift the symbol name of a struct (ie a DefineStructOp)
    to a store-like value.
  }];

  let arguments = (ins FlatSymbolRefAttr:$name);
  let results = (outs Nbdl_StructName:$result);
  let hasVerifier = 1;
}

def Nbdl_StoreComposeOp : Nbdl_Op<"store_compose",
    [DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let description = [{
    Add a value $lhs as a member to another store $rhs using a key $key
    to access the member. The type $key will shadow any key of the same
    type in $rhs (ie values are not considered.)

    The result is a view of $rhs, so it has the parent, root, and path
    of $rhs. An access with $key is a view of $lhs and an access with any
    other key reads from $rhs, so the nodes of each keep their paths in
    their own tree.

    (Writing logic to shadow a subset of key
     values is better implemented in C++.)

     TODO Support proper shadowing.
  }];

  let arguments = (ins
    Nbdl_Key:$key,
    Nbdl_Type:$lhs,
    Nbdl_Type:$rhs);
  let results = (outs Nbdl_Type:$result);
  let extraClassDeclaration = [{
    bool hasUnitKey() {
      return !getKey() ||
        ::llvm::isa<::nbdl_spec::UnitType>(getKey().getType());
    }
  }];
}

def Nbdl_DefineStructOp : Nbdl_Op<"define_struct",
                                  [Symbol, IsolatedFromAbove, SingleBlock,
                                   NoTerminator, Nbdl_StructLike]> {
  let description = [{
    Define a parameterized struct and expose its interface to the user
    (as a type.)

    The first block argument is the object under construction (self),
    an lvalue reference of the struct type, and the rest are the
    constructor parameters. Only a stable struct may use self in the
    init args of a member, and only as an operand of a ConstructOp
    (directly or through a CastArgOp), so no member reads a member that
    is not constructed yet. The body holds only ordered DefineMemberOps,
    and each member initializes its value in its own region.
    A struct with no members is a tag.

    The optional $init_fn names a function that takes only an lvalue
    reference of the struct and runs once every member is constructed.
    In C++, the constructor calls it with the object.

    If no region exists, then the operation is considered external.
    In C++, a struct type is created.
    Also in C++, the symbol should be a fully namespace qualified C++ type name.

    Mark a struct that is visible to C++ with `cpp`. We assume the semantics
    implemented by the struct are defined completely within the IR such that
    any manual definitions in C++ using the generated name like
    `match_impl<sym_name>` will have unspecified behaviour.

    Mark a struct with `stable` when an instance is never copied, moved,
    or replaced once constructed, so a reference to it stays valid for its
    lifetime (eg a context). A tag ignores `stable`, since it holds no
    state.
  }];

  let regions = (region MaxSizedRegion<1>:$body);
  let arguments = (ins StrAttr:$sym_name, UnitAttr:$cpp, UnitAttr:$stable,
                       OptionalAttr<FlatSymbolRefAttr>:$init_fn,
                       OptionalAttr<StrAttr>:$sym_visibility);
  let results = (outs);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    bool isExternal() { return getBody().empty(); }

    bool isAlias() { return false; }

    // Get the type of the self argument.
    ::nbdl_spec::QualType getSelfType();

    // Get the block argument of the object under construction.
    ::mlir::BlockArgument getSelf() { return getBody().getArgument(0); }

    // Get the block arguments of the constructor parameters.
    ::mlir::Block::BlockArgListType getParams() {
      return getBody().getArguments().drop_front(1);
    }

    // Get the member with a member name or null if there is none.
    ::nbdl_spec::DefineMemberOp lookupMember(::llvm::StringRef Name);

    // Get each member in order of definition.
    ::llvm::SmallVector<::nbdl_spec::DefineMemberOp, 4> getMembers();

    // Return true if the struct is defined and has no members.
    bool isTag() { return !isExternal() && getMembers().empty(); }

    // Get the name of the first member whose type is unresolved or
    // contains an incomplete struct, or nullopt if there is none.
    ::std::optional<::llvm::StringRef> findIncompleteMember();

    bool isComplete() { return !findIncompleteMember(); }
  }];
}

def Nbdl_DefineMemberOp : Nbdl_Op<"define_member", [SingleBlock]> {
  let description = [{
    Define a member of the parent struct with the member name $key. The operand
    $self is the self argument of that struct. The region holds the
    operations that initialize the member and ends with a ContOp whose
    operand is the value of the member, which may be of any type. The
    region may use the arguments of the parent struct but not the value
    of another member.

    Any other parent must end up in the init function of a struct (see
    DefineStructOp) once its match-fns and closures are inlined, and $self
    is then a store that must be that struct and not a node within it. The
    flatten pass moves the operation to the end of the body of that
    struct, so the member is constructed before the init function runs, and
    its region may not use a value of the init function. The order of
    the members that it moves is unspecified.

    A member that is defined in an overload of a match exists whichever
    overload is selected at run time, but not if inference removes the
    overload. A definition that is equivalent to a previous one of the same
    name is erased, and any other is an error.
  }];

  let regions = (region SizedRegion<1>:$init);
  let arguments = (ins AnyTypeOf<[Nbdl_Store, Nbdl_Qual]>:$self,
                       TypeAttrOf<Nbdl_MemberName>:$key);
  let results = (outs);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    ::llvm::StringRef getName() { return getKey().getName(); }

    // Get the value of the member.
    ::mlir::Value getValue();
  }];
}

def Nbdl_DefineAliasOp : Nbdl_Op<"define_alias",
                                 [Symbol, Nbdl_StructLike]> {
  let description = [{
    Define a strong alias, a type distinct from $aliased_type having
    the same interface except that an identity match will match
    to the alias itself.
  }];

  let arguments = (ins StrAttr:$sym_name, TypeAttr:$aliased_type,
                       UnitAttr:$cpp, OptionalAttr<StrAttr>:$sym_visibility);
  let results = (outs);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    bool isAlias() { return true; }

    bool getStable() { return false; }

    // Return true if the aliased type is complete.
    bool isComplete();
  }];
}

def Nbdl_DefineMatchFnOp : Nbdl_Op<"define_match_fn",
                                   [Symbol, IsolatedFromAbove]> {
  let description = [{
    Define a generic function whose parameters are unresolved stores
    that may be matched within its body.

    Let the flatten pass inline each visit on the function (as a nbdl.loop)
    so it needs no C++ translation or lowering. Require each visit on the
    function within its own body (ie a recursive visit) to be in tail
    position.
  }];

  let arguments = (ins SymbolNameAttr:$sym_name);
  let results = (outs);
  let regions = (region SizedRegion<1>:$body);
  let hasVerifier = 1;
  let hasCustomAssemblyFormat = 1;
}

def Nbdl_ClosureOp : Nbdl_Op<"closure", [Pure]> {
  let description = [{
    Create a function that captures values in scope with parameters
    like those of a DefineMatchFnOp. Let the flatten pass inline each
    visit on it.
  }];

  let arguments = (ins);
  let results = (outs Nbdl_Closure:$result);
  let regions = (region SizedRegion<1>:$body);
  let hasVerifier = 1;
}

def Nbdl_ReturnClosureOp : Nbdl_Op<"return_closure", [Pure]> {
  let description = [{
    Create a closure that returns its arguments from the function that
    it is inlined into. Let the flatten pass replace each visit on it
    in tail position with a nbdl.return of the arguments of the visit
    (unwrapping each store argument.)
    Name the func.func that it returns from with the function attribute.
  }];

  let arguments = (ins FlatSymbolRefAttr:$function);
  let results = (outs Nbdl_Closure:$result);
}

def Nbdl_ExtractOp : Nbdl_Op<"extract", [Nbdl_RestrictEffects]> {
  let description = [{
    Extract the value from a store passed as an argument to
    the provided callback (a block arg). If multiple types
    are yielded, then the result is a raw variant of those types.
  }];

  let arguments = (ins);
  let results = (outs AnyType:$result);
  let regions = (region SizedRegion<1>:$body);
  let hasVerifier = 1;
}

def Nbdl_ContOp : Nbdl_Op<"cont",
    [Terminator, HasParent<"::nbdl_spec::DefineMemberOp">]> {
  let description = [{
    Terminate the region of a DefineMemberOp with the value of the member.
    The value is captured, so a stable struct is the value only as a
    pure capture (see isPureCapture.)
  }];

  let arguments = (ins AnyType:$arg);
  let results = (outs);
  let hasVerifier = 1;
}

def Nbdl_ConstructOp : Nbdl_Op<"construct", []> {
  let description = [{
    Construct an object of the result type with the arguments.  a node in a
    state tree until it is lifted (see LiftStoreOp.) Note that the result is a
    raw value (not a store) since the object is not a node in a state tree
    until it is lifted (see LiftStoreOp.) The arguments are captured, so a
    stable struct is an argument only as a pure capture (see isPureCapture.)
  }];

  let arguments = (ins Variadic<AnyType>:$args);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
}

def Nbdl_TuplePackOp : Nbdl_Op<"tuple_pack", [Pure]> {
  let description = [{
    Create a tuple or struct from its elements.
  }];

  let arguments = (ins Variadic<AnyType>:$elements);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
}

def Nbdl_TupleExtractOp : Nbdl_Op<"tuple_extract", [Pure]> {
  let description = [{
    Get the element of a tuple at an index.
  }];

  let arguments = (ins Nbdl_Tuple:$tuple, I64Attr:$index);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
  let hasFolder = 1;
}

def Nbdl_EmptyOp : Nbdl_Op<"empty", []> {
  let description = [{
    An operation that produces an object of the empty type
    which is just absurd.
  }];

  let arguments = (ins);
  let results = (outs Nbdl_Empty:$result);
}

def Nbdl_UnitOp : Nbdl_Op<"unit", [Pure]> {
  let description = [{
    An operation that produces an object of the unit type.
  }];

  let arguments = (ins);
  let results = (outs Nbdl_Unit:$result);
}

def Nbdl_DiscardOp : Nbdl_Op<"discard", [Terminator]> {
  let description = [{
    Discard the result of a nbdl.visit call.

    Note:
    This is really only used to terminate the block
    and is the most command case for nbdl.visit.
    I don't know that we will ever want to "return"
    a value.
  }];

  let arguments = (ins AnyType:$arg);
  let results   = (outs);
}

def Nbdl_ReturnOp : Nbdl_Op<"return", [Terminator,
    DeclareOpInterfaceMethods<SchirCommon_InferableReturn,
                              ["getReturnedFunction"]>]> {
  let description = [{
    Return the results from a FuncOp. Each operand must be of the
    corresponding result type unless either is a placeholder type until
    it is inferred. It may be nested in the regions of match operations
    until they are inlined by the flatten pass. The operands are
    captured, so a stable struct is returned by value only as a pure
    capture (see isPureCapture.)
  }];

  let arguments = (ins Variadic<AnyType>:$args);
  let results = (outs);
  let hasVerifier = 1;
}

def Nbdl_VisitOp : Nbdl_Op<"visit", []> {
  let description = [{
    Call a function with resolved arguments returning a result.
    This is analogous to std::visit, but if any function parameter
    is not a store type then the corresponding argument must be of
    that exact type or a store type with a single alternative of
    that exact type.

    The result is not a store since the parent structure of the
    object is not described by the IR. Its type is !nbdl.unknown until
    it is inferred (or !nbdl.unit if it is discarded.)

    The Sfinae unit attribute indicates the call should
    be wrapped in a SFINAE check which only has meaning
    as the operand to a conditional.

    By default arguments are passed as const. Arguments are passed as mutable
    if they appear in the mutArgs or childStableMutArgs attribute lists. Child
    stores of an argument are considered invalidated when they appear in
    mutArgs.

    If arguments are verified to be a valid mapping from
    C++ types to MLIR types, then we set the ValidCppCrossMap
    unit attribute. This means a C++ function will call, by its
    C++ name, the wrapper of a FuncOp lowered to LLVM that will be
    injected into the LLVM module.
  }];
  let arguments = (ins AnyType:$fn,
                       Variadic<AnyType>:$args,
                       UnitAttr:$sfinae,
                       DefaultValuedOptionalAttr<DenseI32ArrayAttr, "{}">
                         :$mutArgs,
                       DefaultValuedOptionalAttr<DenseI32ArrayAttr, "{}">
                         :$childStableMutArgs,
                       UnitAttr:$validCppCrossMap);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    // Look up the FuncOp in the parent module if the callee
    // is a function name (possibly lifted to a store.)
    ::mlir::func::FuncOp lookupCallee();

    // Look up the DefineMatchFnOp in the parent module if the callee
    // is a function name (possibly lifted to a store.)
    DefineMatchFnOp lookupMatchFn();
  }];
}

def Nbdl_AssignOp : Nbdl_Op<"assign", [Terminator]> {
  let description = [{
    Assign the object of src to the object of dest
    invalidating the children of both. Neither operand may be a
    stable struct.
  }];

  let arguments = (ins AnyType:$dest, AnyType:$src);
  let results = (outs);
  let hasVerifier = 1;
}

def Nbdl_ListenOp : Nbdl_Op<"listen", [Terminator]> {
  let description = [{
    Register the function named by $handler (a nbdl.func_name)
    to receive each message of
    type $message that is notified on the root of $listener. The handler
    is visited with the node at the path of $listener and the message
    whenever that path matches in the current state.

    Each operation that encloses the listen up to its function must be a
    nbdl.scope or a match that selects a node on the path of $listener
    (ie its block argument has a prefix of that path.)

    The flatten pass appends the listener to the notify handler of the
    root type of $listener and $message (see NotifyOp) and replaces the
    listen with a nbdl.noop.
  }];

  let arguments = (ins TypeAttr:$message,
                       Nbdl_Store:$listener,
                       AnyType:$handler);
  let results = (outs);
}

def Nbdl_NotifyOp : Nbdl_Op<"notify", [Terminator]> {
  let description = [{
    Notify the listeners of the type of $message on the root of $subject.
    It is treated as a mutation of $subject since a listener may send
    another message.

    The root of $subject must have a single known type. The flatten pass
    replaces it with a visit on the notify handler of the root type and
    the type of $message, a func.func that the pass creates with the
    attribute `nbdl.notify_handler` and an anonymous mangled name. The handler
    takes the root as an lvalue reference and the message, and it matches the
    path of each listener of that pair from the root. A handler with no
    listeners is erased with each call on it once inference is done.
  }];

  let arguments = (ins AnyType:$message, Nbdl_Store:$subject);
  let results = (outs);
}

def Nbdl_ConsumerOp : Nbdl_Op<"consumer", []> {
  let description = [{
    A consumer is an object provided with an object
    to match a set of objects in a store.
    The $name should be a template that takes the
    type of $matchFn yielding the type to construct.
  }];

  let arguments = (ins
    FlatSymbolRefAttr:$name,
    AnyType:$matchFn);
  let results = (outs Nbdl_Type:$result);
}

def Nbdl_ConstOp : Nbdl_Op<"const", [
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let description = [{
    Cast an object to const likely using std::forward_like<int const&>.

    Notes:
    We don't modify the type in IR land but rely on C++
    to manage underlying types. This is analogous to an
    immutable borrow I think.
  }];

  let arguments = (ins Nbdl_Type:$arg);
  let results = (outs Nbdl_Type:$result);
}

def Nbdl_ScopeOp : Nbdl_Op<"scope", []> {
  let description = [{
    Terminating operations in a function may mutate a store
    thus invalidating any matched store with that object as
    a node in its root path.  We can nest intermediate operations
    in a nbdl.scope region to prevent subsequent uses of such
    objects.
  }];

  let arguments = (ins);
  let results = (outs);
  let regions = (region SizedRegion<1>:$body);

  let builders = [
    OpBuilder<(ins "std::unique_ptr<::mlir::Region>&&":$body)>
  ];
}

def Nbdl_MatchEachOp : Nbdl_Op<"match_each", [Terminator,
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let description = [{
    Match each element in a store that wraps a range-like object.
    The body is invoked for each element in the range with the
    element as a store.

    A C++ range is iterated in C++. A memref is iterated
    by lowering (with nbdl-lower) in row-major order.
  }];

  let arguments = (ins Nbdl_Store:$range);
  let results = (outs);
  let regions = (region SizedRegion<1>:$body);
}

def Nbdl_LoopOp : Nbdl_Op<"loop", [Terminator,
    DeclareOpInterfaceMethods<Nbdl_MatchLike>]> {
  let description = [{
    Let L be a nbdl.loop of a function F with initial values
    (x_1, ..., x_n) and let B be its body with block arguments
    (a_1, ..., a_n) where each a_i has the type of x_i. Define an
    iteration of L as an invocation of B with each a_i bound to a value
    v_i. Let the first iteration bind each a_i to x_i. If an iteration
    ends with a nbdl.continue of L with operands (y_1, ..., y_n), then
    let the next iteration bind each a_i to y_i. If an iteration ends
    with a nbdl.continue of a parent loop of L, then let it end L and
    continue that loop. Otherwise, let the iteration end L like the end
    of a match overload.

    Let the flatten pass create L when it inlines a visit on F with the
    arguments of the visit as the initial values. Let it replace a visit
    on F in tail position within L with a nbdl.continue of L. Once no
    visit within L may be inlined, inline the body of L if no nbdl.continue
    continues L, and remove each block argument that every nbdl.continue of
    L passes unchanged.
  }];

  let arguments = (ins FlatSymbolRefAttr:$fn, Variadic<AnyType>:$inits);
  let results = (outs);
  let regions = (region SizedRegion<1>:$body);
  let hasVerifier = 1;
}

def Nbdl_ContinueOp : Nbdl_Op<"continue", [Terminator]> {
  let description = [{
    Let C be a nbdl.continue of a function F with operands (y_1, ..., y_n)
    and let L be the nearest parent nbdl.loop of C whose function is F
    with block arguments (a_1, ..., a_n). Define C as the end of an iteration of L
    such that the next iteration binds each a_i to y_i. Require the type
    of each y_i to be the type of a_i unless either type is not yet
    inferred.
  }];

  let arguments = (ins FlatSymbolRefAttr:$fn, Variadic<AnyType>:$args);
  let results = (outs);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    // Get the loop to continue (ie the nearest parent nbdl.loop
    // of the same function.)
    LoopOp getLoop();
  }];
}

def Nbdl_UnwrapOp : Nbdl_Op<"unwrap"> {
  let description = [{
    Unwrap a value of store type to a value of the contained type.
    This require the input to be a single alternative.
  }];

  let arguments = (ins Nbdl_Store:$value);
  let results = (outs AnyType:$result);
}

def Nbdl_CastArgOp : Nbdl_Op<"cast_arg", [Pure]> {
  let description = [{
    Cast an argument to the type of the parameter it binds to.
    Neither type can be a store. Any argument may be cast to a placeholder.
    Otherwise the argument type must implement CastArgInput, which decides
    the legal result types.
    TODO Add a CastArgResult interface for result types to opt in to
         casts from other types.
  }];

  let arguments = (ins AnyType:$value);
  let results = (outs AnyType:$result);
  let hasVerifier = 1;
}

def Nbdl_LiftStoreOp : Nbdl_Op<"lift_store", [Pure,
    DeclareOpInterfaceMethods<InferTypeOpInterface>]> {
  let description = [{
    Lift a value of any type that is not a store to a store
    with that type as its single alternative.
    A !nbdl.raw_variant lifts to a store with its types as
    the alternatives. A qualified type lifts to a store of its
    unqualified type.
    This is the inverse of UnwrapOp and enables use of the
    value with Nbdl operations.

    If the value is of a placeholder type, the result
    is an unresolved store until the type of the value is inferred.
  }];

  let arguments = (ins AnyType:$value);
  let results = (outs Nbdl_Store:$result);
  let hasVerifier = 1;
  let extraClassDeclaration = [{
    static bool isCompatibleReturnTypes(mlir::TypeRange Inferred,
                                        mlir::TypeRange Actual);
  }];
}

#endif

// Copyright 2026 Jason Rice

#include <nbdl_spec/NbdlDialect.h>
#include <nbdl_spec/TranslateCpp.h>
#include <schir/Context.h>
#include <schir/MappableToCpp.h>
#include <schir/Value.h>
#include <schir/MlirHelper.h>
#include <schir/SchirClang.h>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SetVector.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/IR/BuiltinAttributes.h>
#include <mlir/IR/BuiltinDialect.h>
#include <mlir/IR/BuiltinTypes.h>
#include <mlir/Dialect/Arith/IR/Arith.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <mlir/Dialect/LLVMIR/LLVMDialect.h>
#include <mlir/Dialect/LLVMIR/LLVMTypes.h>
#include <mlir/Dialect/MemRef/IR/MemRef.h>
#include <mlir/Dialect/SPIRV/IR/SPIRVOps.h>
#include <mlir/Dialect/Vector/IR/VectorOps.h>
#include <mlir/Target/SPIRV/Serialization.h>
#include <llvm/Support/FileSystem.h>
#include <memory>
#include <optional>
#include <tuple>

using Context = schir::Context;
using ValueRefs = schir::ValueRefs;
using CaptureList = schir::CaptureList;
namespace mlir_helper = schir::mlir_helper;
using llvm::cast;
using llvm::cast_or_null;
using llvm::dyn_cast;
using llvm::dyn_cast_or_null;
using llvm::isa;
using llvm::isa_and_nonnull;

namespace {
// Write the C++ typename of a qualified type or return false if its
// unqualified type does not map to C++.
bool writeQualCppTypename(nbdl_spec::QualType QT, llvm::raw_ostream& OS) {
  llvm::SmallString<64> Typename;
  if (!schir::MappableToCpp::lookup(QT.getUnqualifiedType(), Typename))
    return false;
  if (!QT.getIsConst() && !QT.getIsVolatile() && !QT.isReference()) {
    OS << Typename;
    return true;
  }
  // Wrap the typename to apply the qualifiers to any type.
  OS << "::std::type_identity_t<" << Typename << '>';
  if (QT.getIsConst())
    OS << " const";
  if (QT.getIsVolatile())
    OS << " volatile";
  if (QT.getRefKind() == nbdl_spec::RefKind::LValue)
    OS << '&';
  else if (QT.getRefKind() == nbdl_spec::RefKind::RValue)
    OS << "&&";
  return true;
}

// Map nbdl types to C++ types.
struct NbdlMappableToCpp : schir::MappableToCpp {
  using MappableToCpp::MappableToCpp;

  bool getCppTypename(mlir::Type T,
                      llvm::SmallVectorImpl<char>& Result) const override {
    llvm::raw_svector_ostream OS(Result);
    // Map a C++ type to its typename as written.
    if (auto C = dyn_cast<nbdl_spec::CppLikeType>(T))
      OS << C.getCppTypename();
    else if (auto QT = dyn_cast<nbdl_spec::QualType>(T))
      return writeQualCppTypename(QT, OS);
    else if (isa<nbdl_spec::StringType>(T))
      OS << "::std::string_view";
    // Map a tag to its tag type.
    else if (auto Tag = dyn_cast<nbdl_spec::TagType>(T))
      return getCppTypename(Tag.getType().getValue(), Result);
    else if (auto RVT = dyn_cast<nbdl_spec::RawVariantType>(T))
      return getVariantCppTypename("::nbdl::raw_variant<", RVT.getTypes(),
                                   Result);
    else if (auto VHT = dyn_cast<nbdl_spec::VariantHolderType>(T))
      return getVariantCppTypename("::nbdl::variant_holder<", VHT.getTypes(),
                                   Result);
    // Map a struct that is visible to C++ to its qualified name.
    else if (auto StructT = dyn_cast<nbdl_spec::StructType>(T);
             StructT && StructT.getCpp())
      OS << StructT.getName().getValue();
    // Map a placeholder to a forwarding reference
    // (ie a parameter of an abbreviated function template.)
    else if (isa<nbdl_spec::UnknownType>(T))
      OS << "auto&&";
    else
      return false;
    return true;
  }

  // Map nonempty variant types to the C++ template that Prefix opens
  // if every type maps.
  static bool getVariantCppTypename(llvm::StringRef Prefix,
                                    llvm::ArrayRef<mlir::Type> Types,
                                    llvm::SmallVectorImpl<char>& Result) {
    if (Types.empty())
      return false;
    llvm::SmallString<128> Typename(Prefix);
    llvm::ListSeparator Sep;
    for (mlir::Type T : Types) {
      Typename += Sep;
      if (!MappableToCpp::lookup(T, Typename))
        return false;
    }
    Typename += '>';
    Result.append(Typename.begin(), Typename.end());
    return true;
  }
};

// Map LLVM types to C++ types.
struct LLVMMappableToCpp : schir::MappableToCpp {
  using MappableToCpp::MappableToCpp;

  bool getCppTypename(mlir::Type T,
                      llvm::SmallVectorImpl<char>& Result) const override {
    if (!isa<mlir::LLVM::LLVMPointerType>(T))
      return false;
    llvm::raw_svector_ostream(Result) << "void*";
    return true;
  }
};

// Map builtin types to the C++ types in nbdl/spec/mlir.hpp.
struct BuiltinMappableToCpp : schir::MappableToCpp {
  using MappableToCpp::MappableToCpp;

  bool getCppTypename(mlir::Type T,
                      llvm::SmallVectorImpl<char>& Result) const override {
    llvm::raw_svector_ostream OS(Result);
    if (T.isSignlessInteger(32))
      OS << "::std::int32_t";
    else if (T.isF32())
      OS << "float";
    else if (auto VT = dyn_cast<mlir::VectorType>(T))
      return getVectorCppTypename(VT, Result);
    else if (auto MT = dyn_cast<mlir::MemRefType>(T))
      return getMemRefCppTypename(MT, Result);
    else
      return false;
    return true;
  }

  static bool getVectorCppTypename(mlir::VectorType VT,
                                   llvm::SmallVectorImpl<char>& Result) {
    if (VT.getRank() != 1 || VT.isScalable())
      return false;
    llvm::StringRef Name;
    mlir::Type ElT = VT.getElementType();
    if (ElT.isF32())
      Name = "vec_f32";
    else if (ElT.isSignlessInteger(32))
      Name = "vec_i32";
    else
      return false;
    llvm::raw_svector_ostream(Result)
      << "::nbdl::" << Name << '<' << VT.getDimSize(0) << '>';
    return true;
  }

  // Only map fully dynamic memrefs since nbdl::memref
  // has run-time sizes, strides, and offset.
  // e.g. memref<?x?xi32, strided<[?, ?], offset: ?>>
  static bool getMemRefCppTypename(mlir::MemRefType MT,
                                   llvm::SmallVectorImpl<char>& Result) {
    if (MT.getRank() == 0 || MT.getMemorySpace() ||
        !llvm::all_of(MT.getShape(), mlir::ShapedType::isDynamic))
      return false;
    auto Layout = dyn_cast<mlir::StridedLayoutAttr>(MT.getLayout());
    if (!Layout || !mlir::ShapedType::isDynamic(Layout.getOffset()) ||
        !llvm::all_of(Layout.getStrides(), mlir::ShapedType::isDynamic))
      return false;
    llvm::SmallString<64> ElT;
    if (!MappableToCpp::lookup(MT.getElementType(), ElT))
      return false;
    llvm::raw_svector_ostream(Result)
      << "::nbdl::memref<" << ElT << ", " << MT.getRank() << '>';
    return true;
  }
};

// Create a !nbdl.cpp type with the typename canonicalized by SchirClang.
std::optional<nbdl_spec::CppType> createCppType(schir::Context& C,
                                                schir::SchirClangImpl* Impl,
                                                llvm::StringRef Typename) {
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  schir::SchirClang SchirClang(Impl);
  std::string Canonical = SchirClang.ParseType(C.getLoc(), Typename);
  if (SchirClang.HasError()) {
    C.RaiseError(SchirClang.ErrorMsg);
    return std::nullopt;
  }
  return nbdl_spec::CppType::get(Ctx, Canonical);
}

// (translate-cpp op [port])
// Currently the "port" has to be a tagged llvm::raw_ostream
// or a schir::LexerWriterFnRef.
void translateCpp(Context& C, ValueRefs Args, nbdl_spec::TranslateMode Mode) {
  if (Args.size() != 2 && Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto* Op = dyn_cast<mlir::Operation>(Args[0]);
  if (!Op)
    return C.RaiseError("expecting mlir.operation: {}", Args[0]);

  llvm::raw_ostream* OS = nullptr;

  using ResultTy = std::tuple<std::string,
                              schir::SourceLocationEncoding*,
                              mlir::Operation*>;
  auto Result = ResultTy();


  // Do not capture the emphemeral Any object.
  if (Args.size() == 2) {
    if (auto LWF = schir::any_cast<schir::LexerWriterFnRef>(Args[1])) {
      Result = nbdl_spec::translate_cpp(LWF, Op, Mode);
    } else if (auto* Raw = schir::any_cast<::llvm::raw_ostream>(&Args[1])) {
      OS = Raw;
    } else {
      return C.RaiseError("expecting llvm::raw_ostream"
                          " or schir::LexerWriterFnRef");
    }
  } else {
    OS = &llvm::outs();
  }
  if (OS) {
    auto LexerWriter = [&OS](schir::SourceLocation, llvm::StringRef Buffer) {
      *OS << Buffer;
    };
    Result = nbdl_spec::translate_cpp(LexerWriter, Op, Mode);
  }

  auto& [ErrMsg, ErrLoc, Irritant] = Result;
  if (!ErrMsg.empty()) {
    schir::SourceLocation Loc(ErrLoc);
    schir::Error* Err = C.CreateError(Loc, ErrMsg,
        Irritant ? schir::Value(Irritant) : schir::Value(schir::Undefined()));
    return C.Raise(Err);
  }
  C.Cont();
}

// Serialize the spirv.module in a module lowered by nbdl-to-spirv.
llvm::LogicalResult serializeSPIRV(mlir::ModuleOp M,
                                   llvm::SmallVectorImpl<uint32_t>& Words) {
  auto SPIRVModules = M.getOps<mlir::spirv::ModuleOp>();
  if (!llvm::hasSingleElement(SPIRVModules))
    return M.emitError("expecting a single spirv.module");
  return mlir::spirv::serialize(*SPIRVModules.begin(), Words);
}

// Define a constant global of the serialized words in a module and
// a function that returns it as a memref<?xi32, strided<[?], offset: ?>>.
mlir::func::FuncOp defineSPIRVBinary(mlir::ModuleOp M, mlir::Location Loc,
                                     llvm::StringRef SymName,
                                     llvm::ArrayRef<uint32_t> Words) {
  mlir::MLIRContext* Ctx = M.getContext();
  Ctx->getOrLoadDialect<mlir::func::FuncDialect>();
  Ctx->getOrLoadDialect<mlir::memref::MemRefDialect>();
  auto B = mlir::OpBuilder::atBlockEnd(M.getBody());
  mlir::Type I32 = B.getI32Type();
  int64_t Size = Words.size();
  auto GlobalT = mlir::MemRefType::get({Size}, I32);
  auto ResultT = mlir::MemRefType::get(
      {mlir::ShapedType::kDynamic}, I32,
      mlir::StridedLayoutAttr::get(Ctx, mlir::ShapedType::kDynamic,
                                   {mlir::ShapedType::kDynamic}));
  auto Init = mlir::DenseElementsAttr::get(
      mlir::RankedTensorType::get({Size}, I32), Words);
  std::string GlobalName = (SymName + ".spv").str();
  mlir::memref::GlobalOp::create(B, Loc, GlobalName,
                                 B.getStringAttr("private"), GlobalT, Init,
                                 /*constant=*/true, B.getI64IntegerAttr(4));

  auto FuncOp = mlir::func::FuncOp::create(
      B, Loc, SymName, B.getFunctionType({}, {ResultT}));
  FuncOp.setPrivate();
  B.setInsertionPointToStart(FuncOp.addEntryBlock());
  mlir::Value Global = mlir::memref::GetGlobalOp::create(B, Loc, GlobalT,
                                                         GlobalName);
  mlir::Value Result = mlir::memref::CastOp::create(B, Loc, ResultT, Global);
  mlir::func::ReturnOp::create(B, Loc, Result);
  return FuncOp;
}

// Create the !nbdl.struct type named by the symbol name Args[0] with the
// cpp and stable flags Args[1] and Args[2], or raise an error.
nbdl_spec::StructType createStructType(schir::Context& C,
                                       schir::ValueRefs Args) {
  if (Args.size() != 3) {
    C.RaiseError("invalid arity");
    return nullptr;
  }
  llvm::StringRef SymName = Args[0].getStringRef();
  if (SymName.empty()) {
    C.RaiseError("expecting nonempty string-like: {}", Args[0]);
    return nullptr;
  }
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  return nbdl_spec::StructType::get(
      Ctx, mlir::FlatSymbolRefAttr::get(Ctx, SymName),
      Args[1].isTrue(), Args[2].isTrue());
}

// Create a variant type VariantT of mlir.types in order.
template <typename VariantT>
void createVariantType(schir::Context& C, schir::ValueRefs Args) {
  llvm::SmallVector<mlir::Type, 4> Types;
  for (schir::Value Arg : Args) {
    auto T = schir::any_cast<mlir::Type>(Arg);
    if (!T)
      return C.RaiseError("expecting a mlir.type: {}", Arg);
    Types.push_back(T);
  }
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  VariantT T;
  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, C.getLoc(), [&] {
      mlir::Location Loc =
          mlir::OpaqueLoc::get(C.getLoc().getOpaqueEncoding(), Ctx);
      T = VariantT::getChecked(
          [&] { return mlir::emitError(Loc); }, Ctx, llvm::ArrayRef(Types));
      return llvm::success(T != nullptr);
    },
    "invalid variant type");
  if (llvm::failed(Result))
    return;
  C.Cont(C.CreateAny<mlir::Type>(T));
}
} // namespace

extern "C" {
// Translate a nbdl dialect operation to C++.
// (translate-cpp op [port])
void nbdl_spec_translate_cpp(Context& C, ValueRefs Args) {
  translateCpp(C, Args, nbdl_spec::TranslateMode::Definition);
}

// Declare a function (FuncOp) in C++ so it may be referenced by name.
// (declare-cpp op [port])
void nbdl_spec_declare_cpp(Context& C, ValueRefs Args) {
  translateCpp(C, Args, nbdl_spec::TranslateMode::Declaration);
}

// Define a C++ function that calls a function (FuncOp) lowered
// to LLVM via its C adapter.
// (define-llvm-wrapper op [port])
void nbdl_spec_define_llvm_wrapper(Context& C, ValueRefs Args) {
  translateCpp(C, Args, nbdl_spec::TranslateMode::LLVMWrapper);
}

// Mark a FuncOp to have a C adapter created by
// the nbdl-c-adapter pass once it is lowered to LLVM.
// (mark-c-adapter op)
void nbdl_spec_mark_c_adapter(Context& C, ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto FuncOp = dyn_cast_or_null<mlir::func::FuncOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!FuncOp)
    return C.RaiseError("expecting func.func: {}", Args[0]);
  FuncOp->setAttr(nbdl_spec::CAdapterAttrName,
                  mlir::TypeAttr::get(FuncOp.getFunctionType()));
  C.Cont();
}

// Mark a FuncOp to become a shader entry point described by a
// dictionary attribute in the nbdl-to-spirv pass.
// (mark-shader-entry op attr)
void nbdl_spec_mark_shader_entry(Context& C, ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto FuncOp = dyn_cast_or_null<mlir::func::FuncOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!FuncOp)
    return C.RaiseError("expecting func.func: {}", Args[0]);
  auto Attr = dyn_cast_or_null<mlir::DictionaryAttr>(
      schir::any_cast<mlir::Attribute>(Args[1]));
  if (!Attr)
    return C.RaiseError("expecting dictionary attribute: {}", Args[1]);
  FuncOp->setAttr(nbdl_spec::ShaderEntryAttrName, Attr);
  C.Cont();
}

// Serialize the SPIRV of a module lowered by nbdl-to-spirv and define a
// function in another module that returns the binary as a memref of words.
// (define-spirv-binary spirv-module llvm-module sym-name loc)
void nbdl_spec_define_spirv_binary(Context& C, ValueRefs Args) {
  if (Args.size() != 4)
    return C.RaiseError("invalid arity");
  auto SPIRVModule = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!SPIRVModule)
    return C.RaiseError("expecting builtin.module: {}", Args[0]);
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[1]));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args[1]);
  if (!isa<schir::String, schir::Symbol>(Args[2]))
    return C.RaiseError("expecting string-like: {}", Args[2]);
  llvm::StringRef SymName = Args[2].getStringRef();
  if (mlir::SymbolTable::lookupSymbolIn(Module, SymName))
    return C.RaiseError("spirv binary name is already defined: {}", Args[2]);

  llvm::SmallVector<uint32_t, 0> Words;
  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, C.getLoc(), [&] { return serializeSPIRV(SPIRVModule, Words); },
    "spirv serialization failed");
  if (llvm::failed(Result))
    return;
  mlir::Location Loc = mlir::OpaqueLoc::get(
      Args[3].getSourceLocation().getOpaqueEncoding(), Module.getContext());
  mlir::Operation* FuncOp = defineSPIRVBinary(Module, Loc, SymName, Words);
  C.Cont(schir::Value(FuncOp));
}

// Write the serialized SPIRV of a module lowered by nbdl-to-spirv to a file.
// (write-spirv-binary spirv-module path)
void nbdl_spec_write_spirv_binary(Context& C, ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto SPIRVModule = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!SPIRVModule)
    return C.RaiseError("expecting builtin.module: {}", Args[0]);
  if (!isa<schir::String>(Args[1]))
    return C.RaiseError("expecting path string: {}", Args[1]);

  llvm::SmallVector<uint32_t, 0> Words;
  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, C.getLoc(), [&] { return serializeSPIRV(SPIRVModule, Words); },
    "spirv serialization failed");
  if (llvm::failed(Result))
    return;
  std::error_code EC;
  llvm::raw_fd_ostream OS(Args[1].getStringRef(), EC, llvm::sys::fs::OF_None);
  if (EC)
    return C.RaiseError("unable to open spirv binary file: {}", Args[1]);
  OS.write(reinterpret_cast<char const*>(Words.data()),
           Words.size() * sizeof(uint32_t));
  C.Cont();
}

// If the current block has a terminator, wrap the
// entire block in a nbdl.scope. This supports the
// convention that only terminators may perform an
// operation that may invalidate child stores.
void nbdl_spec_close_previous_scope(Context& C, ValueRefs Args) {
  if (Args.size() != 0)
    return C.RaiseError("invalid arity");
  mlir::OpBuilder* Builder = mlir_helper::getCurrentBuilder(C);
  if (!Builder)
    return;  // error is already raised by getCurrentBuilder
  mlir::Block* Block = Builder->getBlock();
  if (Block->empty() || !Block->back().hasTrait<mlir::OpTrait::IsTerminator>())
    return C.Cont();

  mlir::Location Loc = Block->back().getLoc();

  // Create new Region for ScopeOp.
  auto ScopeBody = std::make_unique<mlir::Region>();
  mlir::Block& NewBlock = ScopeBody->emplaceBlock();
  while (!Block->empty())
    Block->front().moveBefore(&NewBlock, NewBlock.end());
  mlir::Operation* ScopeOp
    = nbdl_spec::ScopeOp::create(*Builder, Loc, std::move(ScopeBody));
  Builder->setInsertionPointAfter(ScopeOp);

  C.Cont();
}

// Check the recursive visits of a match-fn within its own body.
// Usage: (verify-recursive-visits op)
void nbdl_spec_verify_recursive_visits(Context& C, ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto* Op = dyn_cast<mlir::Operation>(Args[0]);
  auto MatchFn = dyn_cast_or_null<nbdl_spec::DefineMatchFnOp>(Op);
  if (!MatchFn)
    return C.RaiseError("expecting nbdl.define_match_fn: {}", Args[0]);
  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, schir::Value(Op).getSourceLocation(),
    [&] { return nbdl_spec::verifyRecursiveVisits(MatchFn); },
    "invalid recursive visit");
  if (llvm::failed(Result))
    return;
  C.Cont();
}

// Register the Nbdl MLIR dialect.
void nbdl_spec_register_nbdl_dialect(schir::Context& C,
                                     schir::ValueRefs Args) {
  if (Args.size() != 0)
    return C.RaiseError("invalid arity");
  C.DialectRegistry->insert<nbdl_spec::NbdlDialect>();
  nbdl_spec::registerValueAccess(*C.DialectRegistry);
  // Functions exported via export-c or export-shader may use arith,
  // memref, and vector operations.
  C.DialectRegistry->insert<mlir::arith::ArithDialect,
                            mlir::memref::MemRefDialect,
                            mlir::vector::VectorDialect>();
  C.DialectRegistry->addExtension(
    +[](mlir::MLIRContext*, nbdl_spec::NbdlDialect* D) {
      D->addInterfaces<NbdlMappableToCpp>();
    });
  C.DialectRegistry->addExtension(
    +[](mlir::MLIRContext*, mlir::BuiltinDialect* D) {
      D->addInterfaces<BuiltinMappableToCpp>();
    });
  C.DialectRegistry->addExtension(
    +[](mlir::MLIRContext*, mlir::LLVM::LLVMDialect* D) {
      D->addInterfaces<LLVMMappableToCpp>();
    });
  nbdl_spec::registerPasses();
  C.Cont();
}

// Map a mlir.type to an equivalent !nbdl.cpp type
// or #f if the type is not mappable to C++.
// (type->cpp-type type schir-clang)
void nbdl_spec_type_to_cpp_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto Type = schir::any_cast<mlir::Type>(Args[0]);
  if (!Type)
    return C.RaiseError("expecting mlir.type: {}", Args[0]);
  auto* Impl = schir::any_cast<schir::SchirClangImpl*>(Args[1]);
  if (!Impl)
    return C.RaiseError("expecting SchirClang object");

  llvm::SmallString<64> Typename;
  if (!schir::MappableToCpp::lookup(Type, Typename))
    return C.Cont(schir::Bool(false));

  std::optional<nbdl_spec::CppType> Result = createCppType(C, Impl, Typename);
  if (!Result)
    return;
  C.Cont(C.CreateAny<mlir::Type>(mlir::Type(*Result)));
}

// Create a !nbdl.cpp_alias type from a string-like C++ typename.
// Leave canonicalizing its typename to the flatten pass.
// (cpp-alias-type typename)
void nbdl_spec_cpp_alias_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  llvm::StringRef Typename = Args[0].getStringRef();
  if (Typename.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[0]);
  mlir::Type Result = nbdl_spec::CppAliasType::get(C.MLIRContext.get(),
                                                   Typename);
  C.Cont(C.CreateAny<mlir::Type>(Result));
}

// Create a !nbdl.qual_cpp_alias type from a string-like C++ typename
// that keeps its cvref qualifiers.
// (qual-cpp-alias-type typename)
void nbdl_spec_qual_cpp_alias_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  llvm::StringRef Typename = Args[0].getStringRef();
  if (Typename.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[0]);
  mlir::Type Result = nbdl_spec::QualCppAliasType::get(C.MLIRContext.get(),
                                                      Typename);
  C.Cont(C.CreateAny<mlir::Type>(Result));
}

// Create a !nbdl.qual type from Type.
// (nbdl_spec_qual_type Loc Type Qualifier1 ...)
void nbdl_spec_qual_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() < 2)
    return C.RaiseError("invalid arity");
  schir::SourceLocation Loc = Args[0].getSourceLocation();
  mlir::Type T = schir::any_cast<mlir::Type>(Args[1]);
  // Replace the qualifiers of a qualified type.
  if (auto QT = dyn_cast_or_null<nbdl_spec::QualType>(T))
    T = QT.getUnqualifiedType();
  auto StructT = dyn_cast_or_null<nbdl_spec::StructType>(T);
  if (!StructT)
    return C.RaiseError(Loc, "expecting a !nbdl.struct type: {}", Args[1]);
  bool IsConst = false;
  bool IsVolatile = false;
  nbdl_spec::RefKind Ref = nbdl_spec::RefKind::None;
  for (schir::Value Arg : Args.drop_front(2)) {
    llvm::StringRef Qual = Arg.getStringRef();
    if (Qual == "const" && !IsConst)
      IsConst = true;
    else if (Qual == "volatile" && !IsVolatile)
      IsVolatile = true;
    else if (Qual == "lvalue_ref" && Ref == nbdl_spec::RefKind::None)
      Ref = nbdl_spec::RefKind::LValue;
    else if (Qual == "rvalue_ref" && Ref == nbdl_spec::RefKind::None)
      Ref = nbdl_spec::RefKind::RValue;
    else
      return C.RaiseError(Loc, "unexpected qualifier: {}", Arg);
  }
  mlir::Type Result = nbdl_spec::QualType::get(
      C.MLIRContext.get(), StructT, IsConst, IsVolatile, Ref);
  C.Cont(C.CreateAny<mlir::Type>(Result));
}

// Create the !nbdl.struct type of a struct definition.
// (struct-type sym-name cpp stable)
void nbdl_spec_struct_type(schir::Context& C, schir::ValueRefs Args) {
  nbdl_spec::StructType StructT = createStructType(C, Args);
  if (!StructT)
    return;
  C.Cont(C.CreateAny<mlir::Type>(StructT));
}

// Get the !nbdl.struct type that a nbdl.define_struct or nbdl.define_alias
// defines.
// (struct-def-type op)
void nbdl_spec_struct_def_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto Def = dyn_cast_or_null<nbdl_spec::StructLike>(
      dyn_cast<mlir::Operation>(Args.front()));
  if (!Def)
    return C.RaiseError("expecting a struct definition: {}", Args.front());
  C.Cont(C.CreateAny<mlir::Type>(Def.getStructType()));
}

// Create the type of the self argument of a nbdl.define_struct from its
// symbol name and its cpp and stable flags.
// (struct-self-type sym-name cpp stable)
void nbdl_spec_struct_self_type(schir::Context& C, schir::ValueRefs Args) {
  nbdl_spec::StructType StructT = createStructType(C, Args);
  if (!StructT)
    return;
  C.Cont(C.CreateAny<mlir::Type>(nbdl_spec::QualType::get(
      C.MLIRContext.get(), StructT, /*IsConst=*/false, /*IsVolatile=*/false,
      nbdl_spec::RefKind::LValue)));
}

// Create a !nbdl.tag of an mlir.type.
// (tag-type type)
void nbdl_spec_tag_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto T = schir::any_cast<mlir::Type>(Args.front());
  if (!T)
    return C.RaiseError("expecting mlir.type: {}", Args.front());
  C.Cont(C.CreateAny<mlir::Type>(
      nbdl_spec::TagType::get(C.MLIRContext.get(), mlir::TypeAttr::get(T))));
}

// Return true if the object is a !nbdl.tag type.
void nbdl_spec_is_tag_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  mlir::Type T = schir::any_cast<mlir::Type>(Args.front());
  C.Cont(schir::Bool(T && isa<nbdl_spec::TagType>(T)));
}

// Return true if the object is a !nbdl.struct type.
void nbdl_spec_is_struct_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  mlir::Type T = schir::any_cast<mlir::Type>(Args.front());
  C.Cont(schir::Bool(T && isa<nbdl_spec::StructType>(T)));
}

// Create a !nbdl.store<alts...> from an arbitrary set of mlir.types.
void nbdl_spec_create_store_type(schir::Context& C, schir::ValueRefs Args) {
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  llvm::SmallVector<mlir::TypeAttr, 8> TypeAttrs;
  bool HasPlaceholder = false;
  for (schir::Value Arg : Args) {
    auto Type = schir::any_cast<mlir::Type>(Arg);
    if (!Type)
      return C.RaiseError("expecting a mlir.type: {}", Arg);
    if (llvm::isa<nbdl_spec::QualCppAliasType, nbdl_spec::QualType>(Type))
      return C.RaiseError(
          "a qualified type cannot be an alternative of a store: {}", Arg);
    HasPlaceholder |= schir_common::isPlaceholder(Type) ||
                      nbdl_spec::isRawVariantCppType(Type);
    if (auto RVT = llvm::dyn_cast<nbdl_spec::RawVariantType>(Type))
      for (mlir::Type AltT : RVT.getTypes())
        TypeAttrs.push_back(mlir::TypeAttr::get(AltT));
    else
      TypeAttrs.push_back(mlir::TypeAttr::get(Type));
  }
  // Leave the store unresolved until every type and the alternatives
  // of each ::nbdl::raw_variant are inferred.
  if (HasPlaceholder)
    TypeAttrs.clear();

  mlir::Type StoreT = nbdl_spec::StoreType::get(Ctx, TypeAttrs);
  schir::Value Result = C.CreateAny<mlir::Type>(StoreT);
  C.Cont(Result);
}

// Create a !nbdl.member_name from a string-like name without the leading dot.
// (member-name-type name)
void nbdl_spec_member_name_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  llvm::StringRef Name = Args[0].getStringRef();
  if (Name.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[0]);
  C.Cont(C.CreateAny<mlir::Type>(
      nbdl_spec::MemberNameType::get(C.MLIRContext.get(), Name)));
}

// Create a !nbdl.func_name from a string-like symbol name.
// (func-name-type name)
void nbdl_spec_func_name_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  llvm::StringRef SymName = Args[0].getStringRef();
  if (SymName.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[0]);
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  C.Cont(C.CreateAny<mlir::Type>(nbdl_spec::FuncNameType::get(
      Ctx, mlir::FlatSymbolRefAttr::get(Ctx, SymName))));
}

// Create a !nbdl.struct_name from a string-like symbol name.
// (struct-name-type name)
void nbdl_spec_struct_name_type(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  llvm::StringRef SymName = Args[0].getStringRef();
  if (SymName.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[0]);
  mlir::MLIRContext* Ctx = C.MLIRContext.get();
  C.Cont(C.CreateAny<mlir::Type>(nbdl_spec::StructNameType::get(
      Ctx, mlir::FlatSymbolRefAttr::get(Ctx, SymName))));
}

// Return true if the mlir.value is a !nbdl.member_name.
void nbdl_spec_is_member_name(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  mlir::Value V = schir::any_cast<mlir::Value>(Args.front());
  C.Cont(schir::Bool(V && isa<nbdl_spec::MemberNameType>(V.getType())));
}

// Return true if the mlir.value is a !nbdl.store.
void nbdl_spec_is_store(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  mlir::Value V = schir::any_cast<mlir::Value>(Args.front());
  C.Cont(schir::Bool(V && isa<nbdl_spec::StoreType>(V.getType())));
}

// Return true if the mlir.operation is a nbdl.define_struct
// or nbdl.define_alias with a delayed definition.
void nbdl_spec_has_delayed_def(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto* Op = dyn_cast<mlir::Operation>(Args.front());
  if (!Op)
    return C.RaiseError("expecting mlir.operation: {}", Args.front());
  auto Def = dyn_cast<nbdl_spec::StructLike>(Op);
  C.Cont(schir::Bool(Def && Def.hasDelayedDef()));
}

// Get the list of the notify handlers that the flatten pass created
// in a module in order.
// (notify-handlers module)
void nbdl_spec_notify_handlers(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args.front()));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args.front());
  llvm::SmallVector<schir::Value, 4> Handlers;
  for (auto Fn : Module.getOps<mlir::func::FuncOp>())
    if (Fn->hasAttr(nbdl_spec::NotifyHandlerAttrName))
      Handlers.push_back(schir::Value(Fn.getOperation()));
  C.Cont(C.CreateList(Handlers));
}

// Get the list of the external functions in a module that have the
// attribute AttrName in order.
// (external-fns module attr-name)
void nbdl_spec_external_fns(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args[0]);
  llvm::StringRef AttrName = Args[1].getStringRef();
  if (AttrName.empty())
    return C.RaiseError("expecting nonempty string-like: {}", Args[1]);
  llvm::SmallVector<schir::Value, 4> Fns;
  for (auto Fn : Module.getOps<mlir::func::FuncOp>())
    if (Fn.isExternal() && Fn->hasAttr(AttrName))
      Fns.push_back(schir::Value(Fn.getOperation()));
  C.Cont(C.CreateList(Fns));
}

// Get the list of the struct and alias definitions in a module that are
// visible to C++, or of those that are not, in order.
// (struct-ops module visible-to-cpp)
void nbdl_spec_struct_ops(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args[0]);
  if (!isa<schir::Bool>(Args[1]))
    return C.RaiseError("expecting a boolean: {}", Args[1]);
  bool VisibleToCpp = cast<schir::Bool>(Args[1]);
  llvm::SmallVector<schir::Value, 4> Defs;
  for (auto Def : Module.getOps<nbdl_spec::StructLike>())
    if (Def.getCpp() == VisibleToCpp)
      Defs.push_back(schir::Value(Def.getOperation()));
  C.Cont(C.CreateList(Defs));
}

// Copy each struct that is visible to C++ from the library modules, and each
// definition that a module refers to, directly or via another copy, from
// the first of the library modules that has it.
// (import-library-ops module library ...)
void nbdl_spec_import_library_ops(schir::Context& C,
                                  schir::ValueRefs Args) {
  if (Args.empty())
    return C.RaiseError("invalid arity");
  llvm::SmallVector<mlir::ModuleOp, 4> Modules;
  for (schir::Value Arg : Args) {
    auto M = dyn_cast_or_null<mlir::ModuleOp>(
        dyn_cast<mlir::Operation>(Arg));
    if (!M)
      return C.RaiseError("expecting builtin.module: {}", Arg);
    Modules.push_back(M);
  }
  mlir::ModuleOp Module = Modules.front();
  llvm::ArrayRef<mlir::ModuleOp> Libraries =
    llvm::ArrayRef(Modules).drop_front();

  mlir::SymbolTable Symbols(Module);
  auto Import = [&](mlir::StringAttr Name) {
    if (Symbols.lookup(Name))
      return;
    mlir::Operation* Def = nullptr;
    for (mlir::ModuleOp Library : Libraries)
      if ((Def = Library.lookupSymbol(Name)))
        break;
    if (!Def)
      return;
    mlir::Operation* Copy = Def->clone();
    Copy->setAttr(nbdl_spec::ImportedAttrName,
                  mlir::UnitAttr::get(Copy->getContext()));
    Symbols.insert(Copy, Module.getBody()->end());
  };

  // Allow a C++ typename to refer to any struct.
  for (mlir::ModuleOp Library : Libraries)
    for (auto Def : Library.getOps<nbdl_spec::StructLike>())
      if (Def.getCpp())
        Import(mlir::SymbolTable::getSymbolName(Def));

  // Find the symbols in attributes and in types.
  mlir::AttrTypeWalker Walker;
  Walker.addWalk([&](mlir::SymbolRefAttr Ref) {
    Import(Ref.getRootReference());
  });
  // Visit each copy that the loop adds to the end too.
  for (mlir::Operation& Op : *Module.getBody())
    Op.walk([&](mlir::Operation* Nested) {
      Walker.walk(Nested->getAttrDictionary());
      for (mlir::Type T : Nested->getResultTypes())
        Walker.walk(T);
      for (mlir::Region& R : Nested->getRegions())
        for (mlir::BlockArgument Arg : R.getArguments())
          Walker.walk(Arg.getType());
    });
  C.Cont();
}

// Create a module of the definitions in a module that other translation
// units need where Exports are the exported ops.
// Copy each function that is exported to C++ or C as an external function,
// leave out the other functions and the imported definitions, and copy
// everything else with the structs in the order of their C++ definitions.
// (create-library-module module exports)
void nbdl_spec_create_library_module(schir::Context& C,
                                     schir::ValueRefs Args) {
  if (Args.size() != 2)
    return C.RaiseError("invalid arity");
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args[0]));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args[0]);

  auto IsExternallyVisible = [](mlir::func::FuncOp Fn) {
    return Fn->hasAttr(nbdl_spec::ExportCppAttrName) ||
           Fn->hasAttr(nbdl_spec::ExportCAttrName);
  };

  // Raise an error at the location of User if Def is a function, or a struct
  // with an init function, that other translation units cannot link to.
  auto CheckError = [&](mlir::Operation* Def, mlir::Operation* User) {
    llvm::StringRef Message;
    auto Struct = dyn_cast<nbdl_spec::DefineStructOp>(Def);
    auto Fn = dyn_cast<mlir::func::FuncOp>(Def);
    if (Struct && Struct.getInitFn() && !Struct.getCpp())
      Message = "init function of library struct is not exported: {}";
    else if (!Fn)
      return false;
    else if (!IsExternallyVisible(Fn))
      Message = "library function is not exported to C++ or C: {}";
    else if (llvm::any_of(Fn.getArgumentTypes(), [](mlir::Type T) {
               return schir_common::isPlaceholder(T);
             }))
      Message = "library function must have known parameter types: {}";
    else
      return false;
    C.setLoc(schir::Value::getSourceLocation(User));
    C.RaiseError(Message, schir::Value(C.CreateString(
        mlir::SymbolTable::getSymbolName(Def).getValue())));
    return true;
  };

  // Check the exported ops and everything that they refer to.
  llvm::SetVector<mlir::Operation*> Worklist;
  schir::Value Exports = Args[1];
  while (auto* P = dyn_cast<schir::Pair>(Exports)) {
    auto* Op = dyn_cast<mlir::Operation>(P->Car);
    if (!Op)
      return C.RaiseError("expecting mlir.operation: {}", P->Car);
    if (CheckError(Op, Op))
      return;
    Worklist.insert(Op);
    Exports = P->Cdr;
  }
  for (unsigned I = 0; I < Worklist.size(); ++I) {
    // Leave out the body of a function since it is not copied.
    if (isa<mlir::func::FuncOp>(Worklist[I]))
      continue;
    auto Uses = mlir::SymbolTable::getSymbolUses(Worklist[I]);
    if (!Uses)
      continue;
    for (mlir::SymbolTable::SymbolUse const& Use : *Uses) {
      mlir::Operation* Def = Module.lookupSymbol(Use.getSymbolRef());
      if (!Def)
        continue;
      if (CheckError(Def, Use.getUser()))
        return;
      Worklist.insert(Def);
    }
  }

  auto Result = mlir::OwningOpRef<mlir::ModuleOp>(
      mlir::ModuleOp::create(Module.getLoc()));
  llvm::SmallVector<mlir::Operation*, 4> DelayedDefs;
  for (mlir::Operation& Op : *Module.getBody()) {
    if (Op.hasAttr(nbdl_spec::ImportedAttrName))
      continue;
    auto Fn = dyn_cast<mlir::func::FuncOp>(Op);
    if (Op.hasAttr(nbdl_spec::DelayedDefAttrName)) {
      DelayedDefs.push_back(&Op);
    } else if (!Fn) {
      Result->push_back(Op.clone());
    } else if (IsExternallyVisible(Fn)) {
      auto Decl = cast<mlir::func::FuncOp>(Fn->cloneWithoutRegions());
      Decl.setPrivate();
      Result->push_back(Decl);
    }
  }
  for (mlir::Operation* Op : DelayedDefs) {
    mlir::Operation* Copy = Op->clone();
    Copy->removeAttr(nbdl_spec::DelayedDefAttrName);
    Result->push_back(Copy);
  }
  C.Cont(schir::Value(Result.release().getOperation()));
}

// Get the list of the init functions of the C++-visible structs that a
// module defines in order.
// (struct-init-fns module)
void nbdl_spec_struct_init_fns(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto Module = dyn_cast_or_null<mlir::ModuleOp>(
      dyn_cast<mlir::Operation>(Args.front()));
  if (!Module)
    return C.RaiseError("expecting builtin.module: {}", Args.front());
  llvm::SmallVector<schir::Value, 4> Fns;
  for (auto Def : Module.getOps<nbdl_spec::DefineStructOp>()) {
    std::optional<llvm::StringRef> InitFn = Def.getInitFn();
    if (!Def.getCpp() || !InitFn ||
        Def->hasAttr(nbdl_spec::ImportedAttrName))
      continue;
    auto Fn = Module.lookupSymbol<mlir::func::FuncOp>(*InitFn);
    if (!Fn)
      return C.RaiseError("init function is not defined: {}",
                          schir::Value(Def.getOperation()));
    Fns.push_back(schir::Value(Fn.getOperation()));
  }
  C.Cont(C.CreateList(Fns));
}

// Create a !nbdl.raw_variant of mlir.types in order.
// (raw-variant-type type ...)
void nbdl_spec_raw_variant_type(schir::Context& C, schir::ValueRefs Args) {
  createVariantType<nbdl_spec::RawVariantType>(C, Args);
}

// Create a !nbdl.variant_holder of mlir.types in order.
// (variant-holder-type type ...)
void nbdl_spec_variant_holder_type(schir::Context& C, schir::ValueRefs Args) {
  createVariantType<nbdl_spec::VariantHolderType>(C, Args);
}

// Get the list of the types of the members of a nbdl.define_struct
// in order of definition.
// (struct-member-types op)
void nbdl_spec_struct_member_types(schir::Context& C,
                                   schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto* Op = dyn_cast<mlir::Operation>(Args.front());
  auto Def = dyn_cast_or_null<nbdl_spec::DefineStructOp>(Op);
  if (!Def)
    return C.RaiseError("expecting nbdl.define_struct: {}", Args.front());
  llvm::SmallVector<schir::Value, 4> Types;
  for (nbdl_spec::DefineMemberOp Member : Def.getMembers())
    Types.push_back(C.CreateAny<mlir::Type>(Member.getValue().getType()));
  C.Cont(C.CreateList(Types));
}

// Return true if the mlir.type is a memref.
void nbdl_spec_is_memref(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto T = schir::any_cast<mlir::Type>(Args.front());
  if (!T)
    return C.RaiseError("expecting mlir.type: {}", Args.front());
  C.Cont(schir::Bool(isa<mlir::MemRefType>(T)));
}

// Return true if the mlir.type is a memref with a dynamic size.
void nbdl_spec_is_dynamic_memref(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() != 1)
    return C.RaiseError("invalid arity");
  auto T = schir::any_cast<mlir::Type>(Args.front());
  if (!T)
    return C.RaiseError("expecting mlir.type: {}", Args.front());
  auto MemRefT = dyn_cast<mlir::MemRefType>(T);
  C.Cont(schir::Bool(MemRefT && MemRefT.getNumDynamicDims() > 0));
}

void nbdl_run_flatten_pass(schir::Context& C, schir::ValueRefs Args) {
  if (Args.empty() || Args.size() > 2)
    return C.RaiseError("invalid arity");

  mlir::Operation* Op = dyn_cast<mlir::Operation>(Args.front());
  Args = Args.drop_front();

  if (!Op)
    return C.RaiseError("expecting mlir.operation");

  schir::SchirClangImpl* Impl = nullptr;
  if (Args.size() == 1) {
    Impl = schir::any_cast<schir::SchirClangImpl*>(Args.front());
    if (!Impl)
      return C.RaiseError("expecting SchirClang object");
  }

  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, C.getLoc(),
    [&] { return nbdl_spec::runFlattenPass(Op, Impl); },
    "nbdl flatten pass failed");
  if (llvm::failed(Result))
    return;
  C.Cont();
}

// Run the flatten pass and the passes of each pipeline string
// until a fixed point is reached.
// (run-inference-passes op schir-clang pipeline ...)
void nbdl_run_inference_passes(schir::Context& C, schir::ValueRefs Args) {
  if (Args.size() < 2)
    return C.RaiseError("invalid arity");

  mlir::Operation* Op = dyn_cast<mlir::Operation>(Args[0]);
  if (!Op)
    return C.RaiseError("expecting mlir.operation");
  auto* Impl = schir::any_cast<schir::SchirClangImpl*>(Args[1]);
  if (!Impl)
    return C.RaiseError("expecting SchirClang object");

  llvm::SmallVector<std::string, 4> Pipelines;
  for (schir::Value Arg : Args.drop_front(2)) {
    if (!isa<schir::String>(Arg))
      return C.RaiseError("expecting pass pipeline string: {}", Arg);
    Pipelines.push_back(Arg.getStringRef().str());
  }

  llvm::LogicalResult Result = mlir_helper::WithDiagnosticsHandler(
    C, C.getLoc(),
    [&] { return nbdl_spec::runInferencePasses(Op, Impl, Pipelines); },
    "nbdl inference passes failed");
  if (llvm::failed(Result))
    return;
  C.Cont();
}

} //  extern "C"

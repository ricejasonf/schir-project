// Copyright Jason Rice 2025
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Define functions and classes for transpiling Nbdl dialect operations to
// C++ which tries to maintain source locations to declarations in DSL code.
//

#include <nbdl_spec/NbdlDialect.h>
#include <nbdl_spec/TranslateCpp.h>
#include <schir/MappableToCpp.h>
#include <schir/Source.h>
#include <schir/Value.h>
#include <llvm/ADT/APFloat.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/ScopedHashTable.h>
#include <llvm/ADT/ScopeExit.h>
#include <llvm/ADT/Sequence.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/Twine.h>
#include <llvm/ADT/TypeSwitch.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/raw_ostream.h>
#include <mlir/IR/Value.h>
#include <mlir/IR/Operation.h>
#include <mlir/Dialect/Func/IR/FuncOps.h>
#include <memory>
#include <string>
#include <tuple>

namespace schir {
class SourceLocationEncoding;
}

namespace {
using namespace nbdl_spec;
using llvm::isa;
using llvm::cast;
using llvm::dyn_cast;

template <typename Derived>
class NbdlSpecWriter {
public:
  // Map mlir values to names within a function scope.
  using ValueMapTy = llvm::ScopedHashTable<mlir::Value, llvm::StringRef>;
  using ValueMapScope = typename ValueMapTy::ScopeTy;

  ValueMapTy ValueMap;
  llvm::BumpPtrAllocator StringHeap;
  // Irritant may be nullptr even with error present.
  mlir::Operation* Irritant = nullptr;
  std::string ErrMsg;
  schir::SourceLocationEncoding* ErrLoc;
  schir::SourceLocation CurLoc;

  schir::LexerWriterFnRef LexerWriter;
  std::string OutputBuffer;
  // Hold the flushed output until it is committed.
  llvm::SmallVector<std::pair<schir::SourceLocation, std::string>, 0> Chunks;
  llvm::raw_string_ostream OS;

  // Track number of members of context
  // to generate anonymous identifiers if needed.
  unsigned CurrentMemberCount = 0;
  unsigned CurrentAnonVarCount = 0;
  NbdlSpecWriter(schir::LexerWriterFnRef LexerWriter)
    : LexerWriter(LexerWriter),
      OS(OutputBuffer)
  { }

  ValueMapScope MakeValueMapScope() {
    return ValueMapScope(ValueMap);
  }

  class LocRAII {
    NbdlSpecWriter& NW;
    schir::SourceLocation PrevLoc;

  public:
    LocRAII(NbdlSpecWriter& NW, mlir::Location NewLoc)
      : NW(NW),
        PrevLoc(NW.CurLoc)
    {
      NW.SetLoc(NewLoc);
    }

    LocRAII(NbdlSpecWriter& NW, mlir::Value V)
      : NW(NW),
        PrevLoc(NW.CurLoc)
    {
      NW.SetLocFromValue(V);
    }

    ~LocRAII() {
      NW.Flush();
      NW.CurLoc = PrevLoc;
    }
  };

  LocRAII MakeLocRAII(mlir::Location MLoc) {
    return LocRAII(*this, MLoc);
  }

  LocRAII MakeLocRAII(mlir::Value V) {
    return LocRAII(*this, V);
  }

  void SetLoc(mlir::Location MLoc) {
    auto Loc = schir::SourceLocation(mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(MLoc));
    assert(Loc.isValid() && "expecting valid source location");
    CurLoc = Loc;
  }

  void SetLocFromValue(mlir::Value V) {
    mlir::Operation* Op = nullptr;
    if (mlir::Operation* DefOp = V.getDefiningOp()) {
      Op = DefOp;
    } else if (auto BlockArg = dyn_cast<mlir::BlockArgument>(V)) {
      if (mlir::Block* Block = BlockArg.getOwner())
        Op = Block->getParentOp();
    }
    assert(Op && "expecting value attached to operation");
    SetLoc(Op->getLoc());
  }

  void Flush() {
    if (OutputBuffer.empty())
      return;
    Chunks.emplace_back(CurLoc, OutputBuffer);
    OutputBuffer.clear();
  }

  // Write the flushed output to the lexer unless there is an error.
  void Commit() {
    Flush();
    if (!CheckError())
      for (auto& [Loc, Buffer] : Chunks)
        LexerWriter(Loc, llvm::StringRef(Buffer));
    Chunks.clear();
  }

  Derived& getDerived() {
    return static_cast<Derived&>(*this);
  }

  bool CheckError() {
    //  - Returns true if there is an error.
    return !ErrMsg.empty();
  }

  void SetError(mlir::Location Loc, llvm::StringRef Msg) {
    if (!ErrMsg.empty())
      return;

    ErrMsg = Msg.str();
    ErrLoc = mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(Loc);
  }

  void SetError(llvm::StringRef Msg, mlir::Operation* Op) {
    if (!ErrMsg.empty())
      return;

    SetError(Op->getLoc(), Msg);
    Irritant = Op;
  }

  // Set an error if a type of Op, or of an operation in its regions if
  // CheckBody is true, contains a struct that is not visible to C++.
  void CheckLowerableStructs(mlir::Operation* Op, bool CheckBody) {
    auto Check = [&](mlir::Operation* User, mlir::Type T) {
      if (nbdl_spec::StructType StructT =
            nbdl_spec::findLowerableStruct(T))
        SetError(("lowerable struct cannot be used by C++: " +
                  StructT.getName().getValue()).str(), User);
    };
    if (auto FuncOp = dyn_cast<mlir::func::FuncOp>(Op))
      Check(Op, FuncOp.getFunctionType());
    if (auto Alias = dyn_cast<DefineAliasOp>(Op))
      Check(Op, Alias.getAliasedType());
    if (!CheckBody)
      return;
    Op->walk([&](mlir::Operation* Nested) {
      for (mlir::Type T : Nested->getResultTypes())
        Check(Nested, T);
      for (mlir::Region& R : Nested->getRegions())
        for (mlir::BlockArgument Arg : R.getArguments())
          Check(Nested, Arg.getType());
    });
  }

  void SetErrorV(llvm::StringRef Msg, mlir::Value V) {
    mlir::Operation* Op = V.getDefiningOp();
    if (!Op) {
      mlir::Region* R = V.getParentRegion();
      if (R)
        Op = R->getParentOp();
      assert(Op && "mlir.value has no parent operation");
    }
    SetError(Msg, Op);
  }

  llvm::StringRef GetLocalVal(mlir::Value V) {
    // ScopedHashTable has a weird interface.
    llvm::StringRef Name = ValueMap.lookup(V);
    if (Name.empty()) {
      SetError(V.getLoc(), "Name not in ValueMap");
      return "ERROR";
    }
    return Name;
  }

  // Stream the value with the source location from
  // a corresponding operation.
  void PrintLocalVal(mlir::Value V) {
    auto LocScope = MakeLocRAII(V);
    SetLocFromValue(V);
    OS << GetLocalVal(V);
  }

  llvm::StringRef SetLocalVal(mlir::Value V, llvm::Twine Twine) {
    llvm::SmallString<128> NameTemp;
    Twine.toVector(NameTemp);
    // Store the string to have a reliable llvm::StringRef.
    llvm::StringRef Name = NameTemp.str().copy(StringHeap);
    ValueMap.insert(V, Name);

    return Name;
  }

  // Use for variables names to suffix with a unique counter value.
  llvm::StringRef SetLocalVarName(mlir::Value V, llvm::StringRef Name) {
    return SetLocalVal(V,
      llvm::Twine(Name).concat(
          llvm::Twine(CurrentAnonVarCount++)));
  }

  llvm::StringRef SetLocalVarName(mlir::Value V) {
    // Create anonymous name for variable.
    return SetLocalVarName(V, "anon_");
  }

  llvm::StringRef DropNamespacePrefix(llvm::StringRef Name) const {
    // TODO Drop the namespace prefix that should be given to us
    //      (ie a member of this base class.)
    // Blindly, strip the namespace qualifiers.
    auto [Front, Back] = Name.rsplit("::");
    return (Back.empty()) ? Front : Back;
  }

  /************************************
   *********** Expr Printing **********
   ************************************/

  // Indicate if the value is printed directly or bound to variable.
  // The C++ object of a store with a single alternative
  // is its contained value so lifting and unwrapping
  // are the identity in C++.
  static mlir::Value StripStoreCasts(mlir::Value V) {
    while (isa_and_nonnull<LiftStoreOp, UnwrapOp>(V.getDefiningOp()))
      V = V.getDefiningOp()->getOperand(0);
    return V;
  }

  static constexpr
  auto  IsConstantLike = [](mlir::Value V) -> bool {
    V = StripStoreCasts(V);
    return isa_and_nonnull<LiteralOp, ConstexprOp, ConstOp, TagOp,
                           FuncNameOp>(V.getDefiningOp());
  };

  // Return true if the visit may mutate the argument at ArgIndex.
  static bool IsMutableArg(VisitOp Op, unsigned ArgIndex) {
    auto I = static_cast<int32_t>(ArgIndex);
    return llvm::is_contained(Op.getMutArgs(), I) ||
           llvm::is_contained(Op.getChildStableMutArgs(), I);
  }

  // Write a visit argument as const unless the visit may mutate it.
  void WriteVisitArg(VisitOp Op, unsigned Index) {
    mlir::Value V = Op.getArgs()[Index];
    if (IsConstantLike(V) || IsMutableArg(Op, Index))
      return WriteExpr(V);
    OS << "::std::as_const(";
    WriteExpr(V);
    OS << ")";
  }

  void WriteExpr(mlir::Value V, bool IsFwd = false) {
    if (StripStoreCasts(V) != V) {
      WriteExpr(StripStoreCasts(V), IsFwd);
    } else if (auto Op = V.getDefiningOp<LiteralOp>()) {
      WriteExpr(Op);
    } else if (auto Op = V.getDefiningOp<ConstexprOp>()) {
      WriteExpr(Op);
    } else if (auto Op = V.getDefiningOp<ConstOp>()) {
      WriteExpr(Op);
    } else if (auto Op = V.getDefiningOp<FuncNameOp>()) {
      WriteExpr(Op);
    } else if (auto Op = V.getDefiningOp<TagOp>()) {
      WriteExpr(Op);
    } else {
      if (IsFwd) {
        OS << "static_cast<decltype(";
        PrintLocalVal(V);
        OS << ")>(";
        PrintLocalVal(V);
        OS << ")";
      } else {
        PrintLocalVal(V);
      }
    }
  }

  // Write the name expr possibly as a forwarded expr.
  void WriteNameExpr(mlir::Value V) {
    if (V.hasOneUse())
      return WriteExpr(V, /*IsFwd=*/true);

    // TODO
    // Check that V has exactly one use that is not borrowed
    // and that it appears last in... the block??
    WriteExpr(V, /*IsFwd=*/false);
  }

  // Special function to denote that we already checked for multiple uses.
  void WriteLastUseForwardedExpr(mlir::Value V) {
    WriteExpr(V, /*IsFwd=*/true);
  }

  void WriteExpr(TagOp Op) {
    auto LocScope = MakeLocRAII(Op.getLoc());
    WriteCppTypename(Op, Op.getResult().getType());
    OS << "{}";
  }

  void WriteExpr(ConstexprOp Op) {
    auto LocScope = MakeLocRAII(Op.getLoc());
    llvm::StringRef Expr = Op.getExpr();
    if (Expr.empty())
      SetError("expecting expr", Op);
    OS << Expr;
  }

  void WriteExpr(LiteralOp Op) {
    auto LocScope = MakeLocRAII(Op.getLoc());
    mlir::Attribute Attr = Op.getValue();
    if (auto IA = dyn_cast<mlir::IntegerAttr>(Attr);
        IA &&
        (IA.getType().isIndex() || IA.getType().isSignlessInteger())) {
      OS << IA.getInt();
    } else if (auto FA = dyn_cast<mlir::FloatAttr>(Attr);
               FA && FA.getType().isF32()) {
      WriteFloatLiteral(Op, FA.getValue());
    } else if (auto SA = dyn_cast<mlir::StringAttr>(Attr)) {
      OS << '"' << llvm::StringRef(SA) << '"';
    } else {
      SetError("unknown literal type", Op);
    }
  }

  // Write a float literal that round trips to the same value.
  void WriteFloatLiteral(LiteralOp Op, llvm::APFloat const& Val) {
    if (!Val.isFinite()) {
      SetError("float literal is not finite", Op);
      return;
    }
    llvm::SmallString<32> Str;
    Val.toString(Str);
    if (llvm::StringRef(Str).find_first_of(".eE") == llvm::StringRef::npos)
      Str += ".0";
    OS << Str << 'f';
  }

  void WriteExpr(ConstOp Op) {
    auto LocScope = MakeLocRAII(Op.getLoc());
    OS << "::std::as_const(";
    WriteExpr(Op.getArg());
    OS << ")";
  }

  void WriteExpr(FuncNameOp Op) {
    auto LocScope = MakeLocRAII(Op.getLoc());
    llvm::StringRef Expr = Op.getName();
    if (Expr.empty())
      SetError("expecting func name", Op);
    OS << Expr;
  }

  /************************************
   *********** Type Printing **********
   ************************************/

  void VisitType(mlir::Value Val) {
    Val = StripStoreCasts(Val);
    auto LocScope = MakeLocRAII(Val);
    if (mlir::Operation* Op = Val.getDefiningOp()) {
      if (isa<ContextOp>(Op))
        return VisitType(cast<ContextOp>(Op));
      else if (isa<ConstructOp>(Op))
        return VisitType(cast<ConstructOp>(Op));
      else if (isa<StoreComposeOp>(Op))
        return VisitType(cast<StoreComposeOp>(Op));
      else if (isa<ConstexprOp>(Op))
        return VisitType(cast<ConstexprOp>(Op));
      else
        SetError("unhandled operation (VisitType): {}", Op);
    } else {
      // Handle mlir::BlockArgument.
      // Arguments cannot be `decltype(auto)`
      return SetErrorV("unsupported type for argument", Val);
    }
  }

  void VisitType(ContextOp Op) {
    OS << Op.getSymName();
  }

  void VisitType(ConstructOp Op) {
    WriteCppTypename(Op, Op.getResult().getType());
  }

  // Write the C++ typename that a type maps to.
  void WriteCppTypename(mlir::Operation* Op, mlir::Type T) {
    llvm::SmallString<64> Typename;
    if (!schir::MappableToCpp::lookup(T, Typename))
      return SetError("type is not mappable to C++", Op);
    OS << Typename;
  }

  void VisitType(StoreComposeOp Op) {
    OS << "::nbdl::store_composite<";
    assert(!Op.hasUnitKey() &&
      "unit key for store compose currently not supported");
    VisitTypeOrUnitType(Op.getKey());
    OS << ", ";
    VisitType(Op.getLhs());
    OS << ", ";
    VisitType(Op.getRhs());
    OS << ">";
  }

  void VisitType(ConstexprOp Op) {
    VisitType(Op.getLoc(), Op.getResult().getType());
  }

  void VisitTypeOrUnitType(mlir::Value V) {
    assert(V && isa<nbdl_spec::UnitType>(V.getType())
        && "printing unit type currently not supported");

    if (!V || !isa<nbdl_spec::UnitType>(V.getType()))
      VisitType(V);
  }

  void VisitType(mlir::Location, mlir::Type) {
    OS << "auto&&";
  }

  // Print SameAs constraint given an argument name.
  void PrintCppTypeConstraint(mlir::Value Arg, mlir::Type T) {
    // Name a C++-visible struct by its symbol.
    if (auto StructT = dyn_cast<nbdl_spec::StructType>(T);
        StructT && StructT.getCpp())
      return PrintSameAsConstraint(Arg, StructT.getName().getValue());
    auto CppType = dyn_cast<nbdl_spec::CppType>(T);
    if (!CppType) {
      mlir::Operation* Op = Arg.getDefiningOp();
      if (!Op)
        Op = cast<mlir::BlockArgument>(Arg).getOwner()->getParentOp();
      return SetError("expecting a C++ type: {}", Op);
    }
    llvm::StringRef TypeStr = llvm::StringRef(CppType.getCppTypename());
    assert(!TypeStr.empty() && "!nbdl.cpptype should not contain empty string");
    PrintSameAsConstraint(Arg, TypeStr);
  }

  void PrintSameAsConstraint(mlir::Value Arg, llvm::StringRef TypeStr) {
    llvm::StringRef ArgStr = GetLocalVal(Arg);
    OS << "::nbdl::SameAs<decltype(" << ArgStr << "), " << TypeStr << "> ";
  }
};

class FuncWriter : public NbdlSpecWriter<FuncWriter> {
  public:
  using NbdlSpecWriter<FuncWriter>::NbdlSpecWriter;

  // Write C++ forward declarations.
  bool IsDeclaration = false;
  // Write a function that calls a function lowered to LLVM via its C adapter.
  bool IsLLVMWrapper = false;
  // Map each loop to the name of its recursive lambda.
  llvm::DenseMap<mlir::Operation*, std::string> LoopNames;

  void Visit(mlir::Operation* Op) {
    Flush();
    if (CheckError()) return;
    auto LocScope = MakeLocRAII(Op->getLoc());

         if (isa<MatchOp>(Op))        return Visit(cast<MatchOp>(Op));
    else if (isa<MemberNameOp>(Op))   return Visit(cast<MemberNameOp>(Op));
    else if (isa<FuncNameOp>(Op))     return Visit(cast<FuncNameOp>(Op));
    else if (isa<GetOp>(Op))          return Visit(cast<GetOp>(Op));
    else if (isa<DiscardOp>(Op))      return Visit(cast<DiscardOp>(Op));
    else if (isa<VisitOp>(Op))        return Visit(cast<VisitOp>(Op));
    else if (isa<AssignOp>(Op))       return Visit(cast<AssignOp>(Op));
    else if (isa<NoOp>(Op))           return Visit(cast<NoOp>(Op));
    else if (isa<MatchIfOp>(Op))      return Visit(cast<MatchIfOp>(Op));
    else if (isa<MatchEachOp>(Op))    return Visit(cast<MatchEachOp>(Op));
    else if (isa<LoopOp>(Op))         return Visit(cast<LoopOp>(Op));
    else if (isa<ContinueOp>(Op))     return Visit(cast<ContinueOp>(Op));
    else if (isa<FuncOp>(Op))         return Visit(cast<FuncOp>(Op));
    else if (isa<ReturnOp>(Op))       return Visit(cast<ReturnOp>(Op));
    else if (isa<CallOp>(Op))         return Visit(cast<CallOp>(Op));
    else if (isa<UnwrapOp>(Op))       return Visit(cast<UnwrapOp>(Op));
    else if (isa<LiftStoreOp>(Op))    return Visit(cast<LiftStoreOp>(Op));
    else if (isa<StoreComposeOp>(Op)) return Visit(cast<StoreComposeOp>(Op));
    else if (isa<ConstructOp>(Op))    return Visit(cast<ConstructOp>(Op));
    else if (isa<ScopeOp>(Op))
      return VisitRegion(cast<ScopeOp>(Op).getBody());
    else if (isa<ConstexprOp, LiteralOp, TagOp>(Op)) return;
    else if (isa<UnitOp>(Op)) return;
    else if (isa<GetParentOp>(Op))
      return SetError("nbdl.get_parent is not resolved", Op);
    else if (isa<GetPathOp>(Op))
      return SetError("nbdl.get_path does not map to c++", Op);
    else if (isa<EmptyOp>(Op))
      return SetError("empty type does not map to c++ "
                      "because that would be absurd", Op);
    else
      return SetError("unhandled operation: {}", Op);
  }

  void VisitRegion(mlir::Region& R) {
    if (!R.hasOneBlock())
      return SetError("expecting a region with a single block",
                      R.getParentOp());
    for (mlir::Operation& Op : R.front())
      Visit(&Op);
  }

  // Write a FuncOp as a normal function.
  void Visit(FuncOp Op) {
    mlir::FunctionType FT = Op.getFunctionType();
    llvm::StringRef Name = Op.getSymName();
    Name = DropNamespacePrefix(Name);

    if (FT.getNumResults() > 1)
      return SetError("multiple return types are not supported in C++", Op);

    mlir::Region& Body = Op.getBody();
    if (Body.empty())
      return SetError("empty function body", Op);

    if (IsLLVMWrapper)
      return WriteLLVMWrapper(Op, Name);
    VisitNormalFunc(Op, Name);
  }

  // Write a normal function for a FuncOp
  // whose types are all mappable to C++.
  void VisitNormalFunc(FuncOp Op, llvm::StringRef Name) {
    if (IsDeclaration)
      return WriteNormalFuncDecl(Op, Name);
    mlir::FunctionType FT = Op.getFunctionType();
    mlir::Region& Body = Op.getBody();

    // Write the return type.
    OS << "inline ";
    if (FT.getNumResults() == 0) {
      OS << "void";
    } else {
      llvm::SmallString<64> ResultTypename;
      if (!schir::MappableToCpp::lookup(FT.getResult(0), ResultTypename))
        return SetError("result type is not mappable to C++", Op);
      OS << ResultTypename;
    }
    OS << ' ' << Name;

    ValueMapScope Scope(ValueMap);
    // Write parameters.
    OS << '(';
    for (mlir::BlockArgument Arg : Body.getArguments()) {
      llvm::SmallString<64> ArgTypename;
      if (!schir::MappableToCpp::lookup(Arg.getType(), ArgTypename))
        return SetError("parameter type is not mappable to C++", Op);
      if (Arg.getArgNumber() != 0)
        OS << ", ";
      OS << ArgTypename << ' ' << SetLocalVarName(Arg, "arg_");
    }
    OS << ") {\n";
    VisitRegion(Body);
    OS << "}";
  }

  // Declare a normal function.
  //  inline R name(T...);
  void WriteNormalFuncDecl(FuncOp Op, llvm::StringRef Name) {
    mlir::FunctionType FT = Op.getFunctionType();
    OS << "inline ";
    if (FT.getNumResults() == 0) {
      OS << "void";
    } else {
      llvm::SmallString<64> ResultTypename;
      if (!schir::MappableToCpp::lookup(FT.getResult(0), ResultTypename))
        return SetError("result type is not mappable to C++", Op);
      OS << ResultTypename;
    }
    OS << ' ' << Name << '(';

    llvm::ListSeparator Sep;
    for (mlir::Type T : FT.getInputs()) {
      llvm::SmallString<64> Typename;
      if (!schir::MappableToCpp::lookup(T, Typename))
        return SetError("parameter type is not mappable to C++", Op);
      OS << Sep << Typename;
    }
    OS << ");";
  }

  // Define a function with the C++ types mapped from the MLIR types of
  // a function lowered to LLVM that calls the LLVM function via
  // its C adapter. The adapter receives a pointer to the result and
  // each argument so the C++ objects are passed the same way regardless
  // of how the LLVM prototype maps to the C ABI.
  //  extern "C" void nbdl_c_3foo4name(void*, void*, ...);
  //  [[maybe_unused]] inline R name(T arg_0, ...) {
  //    R result{};
  //    nbdl_c_3foo4name(&result, &arg_0, ...);
  //    return result;
  //  }
  void WriteLLVMWrapper(FuncOp Op, llvm::StringRef Name) {
    mlir::FunctionType FT = Op.getFunctionType();
    mlir::Region& Body = Op.getBody();
    std::string AdapterName = getCAdapterName(Op.getSymName());

    // Declare the adapter.
    OS << "extern \"C\" void " << AdapterName << '(';
    llvm::interleaveComma(
        llvm::seq(FT.getNumResults() + FT.getNumInputs()), OS,
        [&](unsigned) { OS << "void*"; });
    OS << ");\n";

    // Write the return type.
    llvm::SmallString<64> ResultTypename;
    if (FT.getNumResults() == 1 &&
        !schir::MappableToCpp::lookup(FT.getResult(0), ResultTypename))
      return SetError("result type is not mappable to C++", Op);
    OS << "[[maybe_unused]] inline "
       << (ResultTypename.empty() ? "void" : ResultTypename.str())
       << ' ' << Name;

    // Write parameters.
    ValueMapScope Scope(ValueMap);
    OS << '(';
    for (mlir::BlockArgument Arg : Body.getArguments()) {
      llvm::SmallString<64> ArgTypename;
      if (!schir::MappableToCpp::lookup(Arg.getType(), ArgTypename))
        return SetError("parameter type is not mappable to C++", Op);
      if (Arg.getArgNumber() != 0)
        OS << ", ";
      OS << ArgTypename << ' ' << SetLocalVarName(Arg, "arg_");
    }
    OS << ") {\n";

    // Call the adapter.
    if (!ResultTypename.empty())
      OS << ResultTypename << " result{};\n";
    OS << AdapterName << '(';
    llvm::ListSeparator Sep;
    if (!ResultTypename.empty())
      OS << Sep << "&result";
    for (mlir::BlockArgument Arg : Body.getArguments()) {
      OS << Sep << '&';
      PrintLocalVal(Arg);
    }
    OS << ");\n";
    if (!ResultTypename.empty())
      OS << "return result;\n";
    OS << "}";
  }

  void Visit(ReturnOp Op) {
    // Reject a return that would return from a lambda.
    for (mlir::Operation* Parent = Op->getParentOp();
         !isa<mlir::func::FuncOp>(Parent); Parent = Parent->getParentOp())
      if (!isa<MatchIfOp, MatchEachOp, ScopeOp>(Parent))
        return SetError("nbdl.return is nested in an operation"
                        " that is translated to a lambda", Op);
    if (Op.getArgs().size() > 1)
      return SetError("nbdl.return of multiple values cannot be translated"
                      " to C++", Op);
    OS << "return";
    if (!Op.getArgs().empty()) {
      OS << ' ';
      WriteNameExpr(Op.getArgs().front());
    }
    OS << ";\n";
  }

  void Visit(GetOp Op) {
    bool HasUnitKey = Op.hasUnitKey();
    nbdl_spec::MemberNameOp MemberNameOp;
    if (!HasUnitKey)
      MemberNameOp = Op.getKey().getDefiningOp<nbdl_spec::MemberNameOp>();

    OS << "auto&& "
       << SetLocalVarName(Op.getResult(), "get_")
       << " = ";
    if (MemberNameOp) {
      WriteExpr(Op.getState());
      OS << '.' << MemberNameOp.getName()
         << ";\n";
    } else {
      OS << "::nbdl::get(";
      WriteExpr(Op.getState());
      if (!HasUnitKey) {
        OS << ", ";
        WriteExpr(Op.getKey());
      }
      OS << ");\n";
    }
  }

  void Visit(VisitOp Op) {
    if (!isa<nbdl_spec::UnitType>(Op.getResult().getType())) {
      // Bind the result to a reference variable on the stack.
      OS << "auto&& "
         << SetLocalVarName(Op.getResult(), "result_")
         << " = ";
    }

    // Write the RHS which might also need to be in a requires clause.
    WriteVisitExpr(Op);
    OS << ";\n";
  }

  void WriteVisitExpr(VisitOp Op) {
    //nbdl_spec::WriteExprFn WriteExprFn = [&](mlir::Value V) { WriteExpr(V); };
    if (Op.getSfinae()) {
      // Make a sfinae thunk callable wrapper.
      mlir::Value Fn = Op.getFn();
      mlir::OperandRange Args = Op.getArgs();
      // Map the values that are written (ie without store casts.)
      llvm::SmallVector<mlir::Value, 8> WrapperArgs;
      if (!Fn.getDefiningOp<nbdl_spec::MemberNameOp>())
        WrapperArgs.push_back(StripStoreCasts(Fn));
      for (mlir::Value Arg : Args)
        WrapperArgs.push_back(StripStoreCasts(Arg));
      // Remove constant values that are written directly.
      llvm::erase_if(WrapperArgs, IsConstantLike);
      bool IsMemberCall = Fn.getDefiningOp<nbdl_spec::MemberNameOp>();

      { // Begin scope for lambda param vars.
        ValueMapScope Scope(ValueMap);
        OS << "::nbdl::detail::sfinae{[](";
        llvm::interleave(WrapperArgs, OS,
            [&](mlir::Value V) {
              OS << "auto&& " << SetLocalVarName(V, "thunk_arg_");
            }, ", ");
        OS << ") -> decltype(auto)\n requires(requires { ";
        WriteVisitExprBare(Op); // Inside requires clause
        OS << "; })\n"; // End requires clause.

        OS << "{ return ";
        WriteVisitExprBare(Op);  // Evaluated expression
        OS << "; }}";
      } // End lambda args scope.

      // Call args
      OS << '(';
      llvm::interleave(WrapperArgs, OS,
          [&](mlir::Value V) {
            WriteExpr(V);
          }, ", ");
      OS << ')';
    } else {
      WriteVisitExprBare(Op);
    }
  }

  void WriteVisitExprBare(VisitOp Op) {
    mlir::Value Fn = Op.getFn();
    unsigned NumArgs = Op.getArgs().size();
    unsigned FirstArg = 0;
    if (auto MemberNameOp = Fn.getDefiningOp<nbdl_spec::MemberNameOp>()) {
      assert(NumArgs > 0 && "member call should have at least one argument");
      WriteVisitArg(Op, 0);
      OS << '.' << MemberNameOp.getName();
      FirstArg = 1;
    } else {
      WriteExpr(Op.getFn());
    }
    OS << '(';
    llvm::interleave(llvm::seq(FirstArg, NumArgs), OS,
          [&](unsigned Index) {
            WriteVisitArg(Op, Index);
          }, ", ");
    OS << ")";
  }

  // Write an assign from a temporary of the forwarded source.
  void Visit(AssignOp Op) {
    WriteExpr(Op.getDest());
    OS << " = auto(";
    WriteExpr(Op.getSrc(), /*IsFwd=*/true);
    OS << ");\n";
  }

  void Visit(DiscardOp) {
    // Do nothing.
  }

  // Call a function by its C++ name.
  void Visit(CallOp Op) {
    if (Op.getNumResults() > 1)
      return SetError("call should have less than 2 results", Op);
    if (Op.getNumResults() == 1 && !Op.getResult(0).use_empty()) {
      OS << "auto&& "
         << SetLocalVarName(Op.getResult(0), "result_")
         << " = ";
    }
    OS << Op.getCallee() << '(';
    llvm::interleaveComma(Op.getOperands(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ");\n";
  }

  void Visit(UnwrapOp) {
    // The unwrapped value is written at each use (see WriteExpr).
  }

  void Visit(LiftStoreOp) {
    // The lifted value is written at each use (see WriteExpr).
  }

  void Visit(StoreComposeOp Op) {
    // Note the C++ function does (Key, Rhs, Lhs) for some reason.
    OS << "auto ";
    OS << SetLocalVarName(Op.getResult(), "result_");
    OS << " = ::nbdl::store_compose(";
    if (!Op.hasUnitKey()) {
      WriteExpr(Op.getKey());
      OS << ",";
    }
    WriteExpr(Op.getLhs());
    OS << ",";
    WriteExpr(Op.getRhs());
    OS << ");\n";
  }

  void Visit(ConstructOp Op) {
    OS << "auto " << SetLocalVarName(Op.getResult(), "construct_") << " = ";
    VisitType(Op);
    OS << '(';
    llvm::interleaveComma(Op.getArgs(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ");\n";
  }

  void Visit(NoOp Op) {
    OS << "(void)";
    WriteExpr(Op.getArg());
    OS << ";\n";
  }

  void Visit(MatchOp Op) {
    OS << "::nbdl::match(";
    WriteExpr(Op.getStore());
    if (!Op.hasUnitKey()) {
      OS << ", ";
      WriteExpr(Op.getKey());
    }
    OS << ", ";

    mlir::RegionRange Overloads = Op.getOverloads();
    if (Overloads.size() == 1) {
      VisitOverload(*Overloads.front());
    } else {
      OS << "boost::hana::overload(";
      llvm::interleave(Overloads, OS,
          [&](mlir::Region* Overload) {
            VisitOverload(*Overload);
          }, ",\n");
      OS << ")";
    }

    OS << ");\n";
  }

  void VisitOverload(mlir::Region& Body) {
    if (Body.empty())
      return;

    mlir::BlockArgument& Arg = Body.getArguments().front();
    auto ST = dyn_cast<nbdl_spec::StoreType>(Arg.getType());
    llvm::ArrayRef<mlir::TypeAttr> Alts = ST.getAlts();
    // TODO Generate constraints here via disjunction.
    //      if we get a noncpp type that is supported,
    //      we check the specified concept and perform
    //      a conversion. (memref)
    if (Alts.size() == 1) {
      // Allow MemRefType if it is the only alternative.
      mlir::MemRefType MRT
        = dyn_cast<mlir::MemRefType>(ST.getAlts().front().getValue());
      if (MRT)
        return VisitMemRefOverload(Body, MRT);
    }

    // Print unary lambda that handles C++ type alternatives.
    ValueMapScope Scope(ValueMap);
    OS << "[&]";
    // Write parameters.
    OS << "([[maybe_unused]] ";
    OS << "auto&& " << SetLocalVarName(Arg, "arg_") << ") ";

    // Print the first constraint.
    if (Alts.size() > 0) {
      OS << "requires ";
      PrintCppTypeConstraint(Arg, Alts.front().getValue());
      Alts = Alts.drop_front();
    }

    // Print possible subsequent alternative constraints.
    for (mlir::TypeAttr TA : Alts) {
      OS << "|| ";
      PrintCppTypeConstraint(Arg, TA.getValue());
    }

    OS << "{\n";
    VisitRegion(Body);
    OS << '}';
  }

  void VisitMemRefOverload(mlir::Region& Body, mlir::MemRefType MRT) {
    llvm_unreachable("TODO");
  }

  void Visit(MatchIfOp Op) {
    mlir::Region& Then = Op.getThenRegion();
    mlir::Region& Else = Op.getElseRegion();
    mlir::Value Cond = Op.getCond();
    mlir::Value ThenArg = Then.getArgument(0);
    OS << "if (";
    WriteExpr(Cond);
    OS << ") {\n";

    // Then Region

    // Bind ThenArg to a new var (without finishing the statement).
    auto WriteThenArg = [&] {
      OS << "auto&& "
         << SetLocalVarName(ThenArg, "sfinae_arg_")
         << " = ";
      WriteExpr(Cond);
    };


    auto VOp = Cond.getDefiningOp<VisitOp>();
    bool IsSfinae = VOp && VOp.getSfinae();
    if (IsSfinae) {
      // Guard substitution failure with `if constexpr`.
      OS << "if constexpr("
         << "!::nbdl::SameAs<::nbdl::detail::sfinae_invalid , decltype(";
      WriteExpr(Cond);
      OS << ")>) {";
      // Unwrap the sfinae result and bind it to the Then region's block arg.
      WriteThenArg();
      OS << ".sfinae_result_value;";
    } else {
      // Bind ThenArg to the same value as Cond.
      WriteThenArg();
      OS << ";";
    }
    VisitRegion(Then);
    if (IsSfinae) {
      // Finish the constexpr block.
      OS << "}\n";
    }

    // Else Region
    // Every operation in the body of the else region must be in the
    // translated else statement so it must be a compound statement
    // and not directly chained with another if statement.
    OS << "} else {\n";
    VisitRegion(Op.getElseRegion());
    OS << "}\n";
  }

  void Visit(MatchEachOp Op) {
    mlir::Region& Body = Op.getBody();
    mlir::BlockArgument& Arg = Body.getArguments().front();
    mlir::Value Range = Op.getRange();
    llvm::ArrayRef<mlir::TypeAttr> RangeAlts =
      cast<StoreType>(Range.getType()).getAlts();
    if (RangeAlts.size() == 1 &&
        isa<mlir::MemRefType>(RangeAlts.front().getValue()))
      return SetError("match_each on a memref is not supported in C++ "
                      "(see export-c)", Op);

    ValueMapScope Scope(ValueMap);
    OS << "for ([[maybe_unused]] auto&& "
       << SetLocalVarName(Arg, "arg_")
       << " : ";
    WriteExpr(Range);
    OS << ") {\n";
    VisitRegion(Body);
    OS << "}\n";
  }

  // Write a loop as a recursive lambda invoked with the initial values.
  // Bind each loop-carried value to a parameter so any temporary passed
  // to a continue outlives the iteration that it is passed to.
  //  [&](this auto&& loop_0, auto&& arg_1) -> void {
  //    ...
  //    loop_0(next_arg);
  //  }(init_arg);
  void Visit(LoopOp Op) {
    mlir::Region& Body = Op.getBody();
    std::string LoopName = ("loop_" +
                            llvm::Twine(CurrentAnonVarCount++)).str();
    LoopNames[Op] = LoopName;
    {
      ValueMapScope Scope(ValueMap);
      OS << "[&](this auto&& " << LoopName;
      for (mlir::BlockArgument Arg : Body.getArguments())
        OS << ", [[maybe_unused]] auto&& " << SetLocalVarName(Arg, "arg_");
      OS << ") -> void {\n";
      VisitRegion(Body);
      OS << '}';
    }
    OS << '(';
    llvm::interleaveComma(Op.getInits(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ");\n";
  }

  void Visit(ContinueOp Op) {
    auto Itr = LoopNames.find(Op.getLoop());
    if (Itr == LoopNames.end())
      return SetError("expecting a parent loop", Op);
    OS << Itr->second << '(';
    llvm::interleaveComma(Op.getArgs(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ");\n";
  }

  void Visit(MemberNameOp) {
    // Member name is meaningless without the parent object
    // so we print it in GetOp.
    // We could implement in MatchOp, but it is a very
    // unlikely use case.
  }

  void Visit(FuncNameOp) {
    // Like MemberNameOp, FuncNameOp is printed at the call site.
  }

};

class ContextWriter : public NbdlSpecWriter<ContextWriter> {
public:
  using NbdlSpecWriter<ContextWriter>::NbdlSpecWriter;

  void VisitContext(ContextOp Op) {
    SetLoc(Op.getLoc());

    llvm::StringRef ClassName = Op.getName();
    llvm::StringRef ImplName = Op.getImplName();

    OS << "class " << ClassName << " : nbdl::context_alias<";
    OS << ImplName;
    OS << ", /*is_moveable=*/false> {\n"
          "using Base = nbdl::context_alias<";
    OS << ImplName;
    OS << ">;\n using Base::Base;\n";
    OS << "};\n";
    Flush();
  }
};

class DefineStructWriter : public NbdlSpecWriter<DefineStructWriter> {
public:
  // Record the values for each member in order.
  llvm::SmallVector<mlir::Value, 8> Members;

  using NbdlSpecWriter<DefineStructWriter>::NbdlSpecWriter;

  // Define a complete struct or alias or forward declare an incomplete one
  // marking it with ForwardDeclaredAttrName.
  void DeclareStructLike(StructLike Op) {
    auto StructDef = dyn_cast<DefineStructOp>(Op.getOperation());
    if ((StructDef && StructDef.isExternal()) || Op.isComplete())
      return VisitStructLike(Op);
    SetLoc(Op.getLoc());
    llvm::StringRef ClassKey = "class";
    if (StructDef) {
      auto ContOp = getContOp(StructDef);
      if (!ContOp)
        return;
      mlir::Value Result = StripStoreCasts(ContOp.getArg());
      if (isa_and_nonnull<UnitOp>(Result.getDefiningOp()))
        ClassKey = "struct";
    }
    OS << ClassKey << ' '
       << DropNamespacePrefix(mlir::SymbolTable::getSymbolName(Op)) << ";\n";
    Flush();
    Op->setAttr(ForwardDeclaredAttrName,
                mlir::UnitAttr::get(Op.getContext()));
  }

  // Define a struct or alias.
  void VisitStructLike(StructLike Op) {
    if (auto Alias = dyn_cast<DefineAliasOp>(Op.getOperation()))
      return VisitDefineAlias(Alias);
    VisitDefineStruct(cast<DefineStructOp>(Op.getOperation()));
  }

  void VisitDefineStruct(DefineStructOp Op) {
    // Skip externally defined structs.
    if (Op.isExternal())
      return;
    if (std::optional<llvm::StringRef> Member = Op.findIncompleteMember())
      return SetError(("struct " + Op.getSymName() +
                       " has a member whose type is not inferred: " +
                       *Member).str(), Op);

    SetLoc(Op.getLoc());
    ValueMapScope Scope(ValueMap);

    // Set the arg names first.
    for (mlir::BlockArgument BlockArg : Op.getBody().getArguments())
      SetLocalVarName(BlockArg, "arg_");

    auto ContOp = getContOp(Op);
    mlir::Value Result = StripStoreCasts(ContOp.getArg());
    llvm::TypeSwitch<mlir::Operation*>(Result.getDefiningOp())
      .Case<UnitOp>([&, this](auto) {
          this->CreateTag(Op.getSymName());
        })
      .Case<ConstructOp>([&, this](auto ResultOp) {
          this->CreateStrongAlias(Op.getSymName(), ResultOp.getResult());
        })
      .Case<StoreComposeOp>([&, this](auto) {
          this->CreateClass(Op);
        });
    Flush();
  }

  void VisitDefineAlias(DefineAliasOp Op) {
    if (!Op.isComplete())
      return SetError(("alias " + Op.getSymName() +
                       " has a type that is not inferred").str(), Op);
    SetLoc(Op.getLoc());
    llvm::SmallString<64> Typename;
    if (!schir::MappableToCpp::lookup(Op.getAliasedType(), Typename))
      return SetError("type is not mappable to C++", Op);
    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    OS << "class " << Name << " : public nbdl::strong_alias<" << Typename
       << "> {\n"
          "public:\n"
          "using Base = nbdl::strong_alias<" << Typename << ">;\n"
          "using Base::Base;\n"
          "using Base::operator=;\n"
          "};\n";
    Flush();
  }

  void CreateTag(llvm::StringRef Name) {
    Name = DropNamespacePrefix(Name);
    OS << "struct " << Name << " { };\n";
  }

  void CreateStrongAlias(llvm::StringRef Name, mlir::Value V) {
    Name = DropNamespacePrefix(Name);
    OS << "class " << Name << " : public nbdl::strong_alias<";
    VisitType(V);
    OS << "> {\n"
          "public:\n"
          "using Base = nbdl::strong_alias<";
    VisitType(V);
    OS << ">;\n";
    OS << "using Base::Base;\n";
    OS << "using Base::operator=;\n";
    OS << "};\n";
  }

  void CreateClass(DefineStructOp Op) {
    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    OS << "class " << Name << " {\n";
    OS << "public:\n";
    WriteMemberDecls(Op);
    WriteConstructor(Op);
    OS << "};\n";
    Flush();
  }

  nbdl_spec::ContOp getContOp(DefineStructOp Op) {
    mlir::Operation* Terminator = Op.getBody().front().getTerminator();
    auto ContOp = dyn_cast<nbdl_spec::ContOp>(Terminator);
    if (!ContOp)
      SetError("expecting nbdl.cont as terminator", Op);
    return ContOp;
  }

  void WriteMemberDecls(DefineStructOp Op) {
    // Get the ContOp and work backwards
    // saving the member names as we go.
    auto ContOp = getContOp(Op);
    if (!ContOp)
      return;

    WriteMemberDeclRec(ContOp.getArg());
  }

  void WriteMemberDeclRec(mlir::Value Val) {
    if (CheckError())
      return;

    if (auto SCO = Val.getDefiningOp<nbdl_spec::StoreComposeOp>()) {
      WriteMemberDeclRec(SCO);
    } else if (auto EO = Val.getDefiningOp<nbdl_spec::UnitOp>();
               EO || isa<mlir::BlockArgument>(Val)) {
      return;
    } else {
      mlir::Operation* Irr = Val.getDefiningOp();
      SetError("unhandled operation: (WriteMemberDecl) {}", Irr);
    }
  }

  void WriteMemberDeclRec(StoreComposeOp Op) {
    WriteMemberDeclRec(Op.getRhs());

    schir::SourceLocation PrevLoc = CurLoc;
    SetLoc(Op.getLoc());

    mlir::Value Key = Op.getKey();  // Could be mlir::Value().
    mlir::Value Lhs = Op.getLhs();
    llvm::StringRef Name;

    if (Key && Key.getDefiningOp<nbdl_spec::MemberNameOp>()) {
      auto MemberNameOp = Key.getDefiningOp<nbdl_spec::MemberNameOp>();
      // It would be more consistent with our definition of StoreCompose
      // to support shadowing here, but since it is more work to check
      // and very suboptimal for the C++ compiler
      // and very likely to be a result of programming error,
      // we allow it to slip by and the C++ compiler will present the
      // user with an error.
      Name = SetLocalVal(Lhs, MemberNameOp.getName());
    } else {
      Name = SetLocalVarName(Lhs);
    }

    Members.push_back(Lhs);
    VisitType(Lhs);
    OS << ' ' << Name << ";\n";

    Flush();
    CurLoc = PrevLoc;
  }

  void WriteConstructor(DefineStructOp Op) {
    auto ContOp = getContOp(Op);
    if (!ContOp)
      return;

    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    OS << "explicit " << Name;
    OS << '(';
    llvm::interleaveComma(Op.getBody().getArguments(), OS,
        [&](mlir::BlockArgument const& Arg) {
          OS << "auto&& ";
          PrintLocalVal(Arg);
        });
    OS << ")";
    // Do not let a single parameter hide the copy and move constructors.
    if (Op.getBody().getNumArguments() == 1) {
      OS << " requires (!";
      PrintSameAsConstraint(Op.getBody().getArgument(0), Name);
      OS << ")";
    }
    OS << " \n: ";

    llvm::interleaveComma(Members, OS,
        [&](mlir::Value M) {
          PrintLocalVal(M);
          OS << '(';
          WriteInitArgs(M);
          OS << ')';
        });
    OS << "\n{ }\n";
  }

  void WriteInitArgs(mlir::Value Member) {
    if (auto Construct =
          StripStoreCasts(Member).getDefiningOp<ConstructOp>()) {
      llvm::interleaveComma(Construct.getArgs(), OS,
        [&](mlir::Value Arg) {
          // Check for later use or possibly later use
          // (due to unspecified order of evaluation)
          if (Arg.hasOneUse() ||
              (llvm::count(Construct.getArgs(), Arg) == 1 &&
                !findLaterUse(Arg, Member)))
            WriteLastUseForwardedExpr(Arg);
          else
            WriteExpr(Arg);  // Not forwarded
        });
    } else {
      SetErrorV("unsupported operation (WriteInitArgs)", Member);
    }
  }

  // Find any use of Arg in subsequent stores composed of Store
  // (not including Store itself.)
  ConstructOp findLaterUse(mlir::Value Arg, mlir::Value Store) {
    assert(Store.hasOneUse() && "store result should be used exactly once");
    mlir::OpOperand StoreUse = *Store.getUsers().begin();

    return llvm::TypeSwitch<mlir::Operation*, ConstructOp>(StoreUse.getOwner())
    .Case<StoreComposeOp>([&](StoreComposeOp SC) {
        // Check that Arg is not used in LHS.
        if (SC.getLhs() != Store)
          if (ConstructOp Result = findUse(Arg, SC.getLhs()))
            return Result;
        return findLaterUse(Arg, SC.getResult());
      })
    .Case<ContOp>([](auto) { return ConstructOp(); })
    .Default([](auto) {
        llvm_unreachable("unexpected use of store");
        return ConstructOp();
      });
  }

  // Find any use of Arg in a Store.
  ConstructOp findUse(mlir::Value Arg, mlir::Value Store) {
    return llvm::TypeSwitch<mlir::Operation*, ConstructOp>(
        StripStoreCasts(Store).getDefiningOp())
    .Case<ConstructOp>([&](ConstructOp S) {
        return llvm::is_contained(S.getArgs(), Arg) ? S : ConstructOp();
      })
    .Case<StoreComposeOp>([&](StoreComposeOp SC) {
        // Check both sides.
        if (ConstructOp Result = findUse(Arg, SC.getLhs()))
          return Result;
        else
          return findUse(Arg, SC.getRhs());
      })
    .Default([](auto) {
        llvm_unreachable("unexpected result for store");
        return ConstructOp();
      });
  }
};

}  // end namespace

namespace nbdl_spec {
// Return [ErrorMessage, SourceLoc, IrritantOp]
std::tuple<std::string, schir::SourceLocationEncoding*, mlir::Operation*>
translate_cpp(schir::LexerWriterFnRef LexerWriter, mlir::Operation* Op,
              TranslateMode Mode) {
  if (auto FuncOp = dyn_cast<mlir::func::FuncOp>(Op)) {
    FuncWriter Writer(LexerWriter);
    Writer.IsDeclaration = Mode != TranslateMode::Definition;
    Writer.IsLLVMWrapper = Mode == TranslateMode::LLVMWrapper;
    Writer.CheckLowerableStructs(Op,
        /*CheckBody=*/Mode == TranslateMode::Definition);
    if (!Writer.CheckError())
      Writer.Visit(Op);
    Writer.Commit();
    return std::make_tuple(std::move(Writer.ErrMsg),
                           Writer.ErrLoc, Writer.Irritant);
  } else if (auto Def = dyn_cast<nbdl_spec::StructLike>(Op);
             Def && Mode != TranslateMode::LLVMWrapper) {
    DefineStructWriter Writer(LexerWriter);
    Writer.CheckLowerableStructs(Op, /*CheckBody=*/!Def.isAlias());
    if (!Writer.CheckError() && Mode == TranslateMode::Declaration)
      Writer.DeclareStructLike(Def);
    else if (!Writer.CheckError())
      Writer.VisitStructLike(Def);
    Writer.Commit();
    return std::make_tuple(std::move(Writer.ErrMsg),
                           Writer.ErrLoc, Writer.Irritant);
  } else if (Mode != TranslateMode::Definition) {
    return std::make_tuple(std::string("only functions and structs may be"
                                       " declared"),
                static_cast<schir::SourceLocationEncoding*>(nullptr), Op);
  } else if (auto ContextOp = dyn_cast<nbdl_spec::ContextOp>(Op)) {
    ContextWriter Writer(LexerWriter);
    Writer.VisitContext(ContextOp);
    Writer.Commit();
    return std::make_tuple(std::move(Writer.ErrMsg),
                           Writer.ErrLoc, Writer.Irritant);
  } else {
    return std::make_tuple(std::string("unhandled operation"),
                static_cast<schir::SourceLocationEncoding*>(nullptr), Op);
  }
}

// Print visit expr including possible sfinae wrapper.
std::pair<llvm::LogicalResult, std::string /*ErrMsg*/>
writeVisitExpr(nbdl_spec::VisitOp Op, llvm::raw_ostream& OS) {
  auto LexerWriter = [&OS](schir::SourceLocation, llvm::StringRef Buffer) {
    OS << Buffer;
  };

  FuncWriter Writer(LexerWriter);

  // Populate the input args with declvals.
  auto Scope = Writer.MakeValueMapScope();
  for (mlir::Value Arg : Op.getArgs()) {
    mlir::Type T = Arg.getType();
    if (auto ST = dyn_cast<StoreType>(T); ST && ST.getAlts().size() == 1)
      T = ST.getAlts().front().getValue();
    llvm::SmallString<64> Typename;
    if (isa<CppType, RawVariantType, StructType>(T) &&
        schir::MappableToCpp::lookup(T, Typename))
      Writer.SetLocalVal(Writer.StripStoreCasts(Arg),
          "::nbdl::detail::declval<" + Typename + "&>()");
  }

  Writer.WriteVisitExpr(Op);
  Writer.Commit(); // Writer has its own buffer.
  return {llvm::failure(Writer.CheckError()), std::move(Writer.ErrMsg)};
}
} // namespace nbdl_spec

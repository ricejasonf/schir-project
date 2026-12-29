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

class NbdlSpecWriter {
  schir::LexerWriterFnRef LexerWriter;
  std::string OutputBuffer;
  // Hold the flushed output until it is committed.
  llvm::SmallVector<std::pair<schir::SourceLocation, std::string>, 0> Chunks;
  llvm::BumpPtrAllocator StringHeap;
  unsigned CurrentAnonVarCount = 0;

public:
  // Map mlir values to names within a function scope.
  using ValueMapTy = llvm::ScopedHashTable<mlir::Value, llvm::StringRef>;
  using ValueMapScope = ValueMapTy::ScopeTy;

  // Irritant may be nullptr even with error present.
  mlir::Operation* Irritant = nullptr;
  std::string ErrMsg;
  schir::SourceLocationEncoding* ErrLoc;

  NbdlSpecWriter(schir::LexerWriterFnRef LexerWriter)
    : LexerWriter(LexerWriter),
      OS(OutputBuffer)
  { }

  ValueMapScope MakeValueMapScope() {
    return ValueMapScope(ValueMap);
  }

  // Write the flushed output to the lexer unless there is an error.
  void Commit() {
    Flush();
    if (!CheckError())
      for (auto& [Loc, Buffer] : Chunks)
        LexerWriter(Loc, llvm::StringRef(Buffer));
    Chunks.clear();
  }

  bool CheckError() {
    //  - Returns true if there is an error.
    return !ErrMsg.empty();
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

  llvm::StringRef SetLocalVal(mlir::Value V, llvm::Twine Twine) {
    llvm::SmallString<128> NameTemp;
    Twine.toVector(NameTemp);
    // Store the string to have a reliable llvm::StringRef.
    llvm::StringRef Name = NameTemp.str().copy(StringHeap);
    ValueMap.insert(V, Name);

    return Name;
  }

  // Indicate if the value is printed directly or bound to variable.
  // The C++ object of a store with a single alternative
  // is its contained value so lifting and unwrapping
  // are the identity in C++.
  static mlir::Value StripStoreCasts(mlir::Value V) {
    while (isa_and_nonnull<LiftStoreOp, UnwrapOp, CastArgOp>(V.getDefiningOp()))
      V = V.getDefiningOp()->getOperand(0);
    return V;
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
        OS << "::nbdl::detail::sfinae{[]";
        // Make a lambda without parameters a template to allow its
        // requires clause.
        if (WrapperArgs.empty())
          OS << "<typename = void>";
        OS << '(';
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

protected:
  ValueMapTy ValueMap;
  schir::SourceLocation CurLoc;
  llvm::raw_string_ostream OS;

  void SetLoc(mlir::Location MLoc) {
    auto Loc = schir::SourceLocation(mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(MLoc));
    assert(Loc.isValid() && "expecting valid source location");
    CurLoc = Loc;
  }

  void Flush() {
    if (OutputBuffer.empty())
      return;
    Chunks.emplace_back(CurLoc, OutputBuffer);
    OutputBuffer.clear();
  }

  void SetError(llvm::StringRef Msg, mlir::Operation* Op) {
    if (!ErrMsg.empty())
      return;

    SetError(Op->getLoc(), Msg);
    Irritant = Op;
  }

  // Stream the value with the source location from
  // a corresponding operation.
  void PrintLocalVal(mlir::Value V) {
    auto LocScope = MakeLocRAII(V);
    SetLocFromValue(V);
    OS << GetLocalVal(V);
  }

  // Use for variables names to suffix with a unique counter value.
  llvm::StringRef SetLocalVarName(mlir::Value V, llvm::StringRef Name) {
    return SetLocalVal(V,
      llvm::Twine(Name).concat(
          llvm::Twine(CurrentAnonVarCount++)));
  }

  llvm::StringRef DropNamespacePrefix(llvm::StringRef Name) const {
    // TODO Drop the namespace prefix that should be given to us
    //      (ie a member of this base class.)
    // Blindly, strip the namespace qualifiers.
    auto [Front, Back] = Name.rsplit("::");
    return (Back.empty()) ? Front : Back;
  }

  // Write the linkage specifier of a function.
  void WriteLinkage(FuncOp Op) {
    if (hasInternalLinkage(Op))
      OS << "[[maybe_unused]] static ";
    else if (!Op->hasAttr(nbdl_spec::ExportCppAttrName))
      OS << "inline ";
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
    } else if (ValueMap.lookup(V).empty() && isPureCapture(V)) {
      WritePureCapture(V);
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

  // Write a pure capture as an inline expression
  void WritePureCapture(mlir::Value V) {
    if (auto Op = V.getDefiningOp<ConstructOp>())
      WriteConstructExpr(Op);
    else if (auto Op = V.getDefiningOp<VisitOp>())
      WriteVisitExpr(Op);
    else
      WriteCallExpr(V.getDefiningOp<CallOp>());
  }

  // Special function to denote that we already checked for multiple uses.
  void WriteLastUseForwardedExpr(mlir::Value V) {
    WriteExpr(V, /*IsFwd=*/true);
  }

  // Write the C++ typename that a type maps to.
  void WriteCppTypename(mlir::Operation* Op, mlir::Type T) {
    llvm::SmallString<64> Typename;
    if (!schir::MappableToCpp::lookup(T, Typename))
      return SetError("type is not mappable to C++", Op);
    OS << Typename;
  }

  void PrintSameAsConstraint(mlir::Value Arg, llvm::StringRef TypeStr) {
    llvm::StringRef ArgStr = GetLocalVal(Arg);
    OS << "::nbdl::SameAs<decltype(" << ArgStr << "), " << TypeStr << "> ";
  }

private:
  void SetError(mlir::Location Loc, llvm::StringRef Msg) {
    if (!ErrMsg.empty())
      return;

    ErrMsg = Msg.str();
    ErrLoc = mlir::OpaqueLoc
      ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(Loc);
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

  /************************************
   *********** Expr Printing **********
   ************************************/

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
    OS << "::std::forward_like<int const&>(";
    WriteExpr(V);
    OS << ")";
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

  // Write the name expr possibly as a forwarded expr.
  void WriteNameExpr(mlir::Value V) {
    if (V.hasOneUse())
      return WriteExpr(V, /*IsFwd=*/true);

    // TODO
    // Check that V has exactly one use that is not borrowed
    // and that it appears last in... the block??
    WriteExpr(V, /*IsFwd=*/false);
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
    OS << "::std::forward_like<int const&>(";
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
      if (isa<ConstructOp>(Op))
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

  void VisitType(ConstructOp Op) {
    WriteCppTypename(Op, Op.getResult().getType());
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

  /************************************
   ******** Statement Printing ********
   ************************************/

protected:
  // Write an operation as a C++ statement.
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
    else if (isa<ReturnOp>(Op))       return Visit(cast<ReturnOp>(Op));
    else if (isa<CallOp>(Op))         return Visit(cast<CallOp>(Op));
    else if (isa<UnwrapOp>(Op))       return Visit(cast<UnwrapOp>(Op));
    else if (isa<LiftStoreOp>(Op))    return Visit(cast<LiftStoreOp>(Op));
    else if (isa<CastArgOp>(Op))         return Visit(cast<CastArgOp>(Op));
    else if (isa<StoreComposeOp>(Op)) return Visit(cast<StoreComposeOp>(Op));
    else if (isa<ConstructOp>(Op))    return Visit(cast<ConstructOp>(Op));
    else if (isa<ScopeOp>(Op))
      return VisitRegion(cast<ScopeOp>(Op).getBody());
    else if (isa<ConstexprOp, LiteralOp, TagOp>(Op)) return;
    else if (isa<UnitOp>(Op)) return;
    else if (isa<GetParentOp>(Op))
      return SetError("nbdl.get_parent is not resolved", Op);
    else if (isa<GetRootOp>(Op))
      return SetError("nbdl.get_root is not resolved", Op);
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

private:
  // Map each loop to the name of its recursive lambda.
  llvm::DenseMap<mlir::Operation*, std::string> LoopNames;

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
    // Write a pure capture where it is captured.
    if (isPureCapture(Op.getResult()))
      return;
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
    // Write a pure capture where it is captured.
    if (Op.getNumResults() == 1 && isPureCapture(Op.getResult(0)))
      return;
    if (Op.getNumResults() == 1 && !Op.getResult(0).use_empty()) {
      OS << "auto&& "
         << SetLocalVarName(Op.getResult(0), "result_")
         << " = ";
    }
    WriteCallExpr(Op);
    OS << ";\n";
  }

  void WriteCallExpr(CallOp Op) {
    OS << Op.getCallee() << '(';
    llvm::interleaveComma(Op.getOperands(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ')';
  }

  void Visit(UnwrapOp) {
    // The unwrapped value is written at each use (see WriteExpr).
  }

  void Visit(LiftStoreOp) {
    // The lifted value is written at each use (see WriteExpr).
  }

  void Visit(CastArgOp) {
    // Write the cast value at each use (see WriteExpr).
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
    WriteRefExpr(Op.getLhs());
    OS << ",";
    WriteRefExpr(Op.getRhs());
    OS << ");\n";
  }

  // Write a local value wrapped in std::ref and any other value as is.
  void WriteRefExpr(mlir::Value V) {
    if (isa_and_nonnull<LiteralOp, ConstexprOp, FuncNameOp, TagOp>(
          StripStoreCasts(V).getDefiningOp()))
      return WriteExpr(V);
    OS << "::std::ref(";
    WriteExpr(V);
    OS << ")";
  }

  void Visit(ConstructOp Op) {
    // Write a pure capture where it is captured.
    if (isPureCapture(Op.getResult()))
      return;
    OS << "auto " << SetLocalVarName(Op.getResult(), "construct_") << " = ";
    WriteConstructExpr(Op);
    OS << ";\n";
  }

  void WriteConstructExpr(ConstructOp Op) {
    VisitType(Op);
    OS << '(';
    llvm::interleaveComma(Op.getArgs(), OS,
        [&](mlir::Value V) {
          WriteExpr(V);
        });
    OS << ')';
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

class FuncWriter : public NbdlSpecWriter {
public:
  using NbdlSpecWriter::NbdlSpecWriter;

  // Write C++ forward declarations.
  bool IsDeclaration = false;
  // Write a function that calls a function lowered to LLVM via its C adapter.
  bool IsLLVMWrapper = false;

  // Write a FuncOp as a normal function.
  void VisitFunc(FuncOp Op) {
    mlir::FunctionType FT = Op.getFunctionType();
    llvm::StringRef Name = Op.getSymName();
    Name = DropNamespacePrefix(Name);

    if (FT.getNumResults() > 1)
      return SetError("multiple return types are not supported in C++", Op);

    if (IsLLVMWrapper)
      return WriteLLVMWrapper(Op, Name);
    if (IsDeclaration)
      return WriteNormalFuncDecl(Op, Name);
    if (Op.isExternal())
      return SetError("empty function body", Op);
    VisitNormalFunc(Op, Name);
  }

private:
  // Write a normal function for a FuncOp
  // whose types are all mappable to C++.
  void VisitNormalFunc(FuncOp Op, llvm::StringRef Name) {
    mlir::FunctionType FT = Op.getFunctionType();
    mlir::Region& Body = Op.getBody();

    // Write the return type.
    WriteLinkage(Op);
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
  //  [[maybe_unused]] static R name(T...);
  void WriteNormalFuncDecl(FuncOp Op, llvm::StringRef Name) {
    mlir::FunctionType FT = Op.getFunctionType();
    WriteLinkage(Op);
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
  //  [[maybe_unused]] static R name(T arg_0, ...) {
  //    R result{};
  //    nbdl_c_3foo4name(&result, &arg_0, ...);
  //    return result;
  //  }
  void WriteLLVMWrapper(FuncOp Op, llvm::StringRef Name) {
    mlir::FunctionType FT = Op.getFunctionType();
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
    OS << "[[maybe_unused]] "
       << (hasInternalLinkage(Op) ? "static " : "inline ")
       << (ResultTypename.empty() ? "void" : ResultTypename.str())
       << ' ' << Name;

    // Write parameters.
    OS << '(';
    for (auto [I, T] : llvm::enumerate(FT.getInputs())) {
      llvm::SmallString<64> ArgTypename;
      if (!schir::MappableToCpp::lookup(T, ArgTypename))
        return SetError("parameter type is not mappable to C++", Op);
      if (I != 0)
        OS << ", ";
      OS << ArgTypename << " arg_" << I;
    }
    OS << ") {\n";

    // Call the adapter.
    if (!ResultTypename.empty())
      OS << ResultTypename << " result{};\n";
    OS << AdapterName << '(';
    llvm::ListSeparator Sep;
    if (!ResultTypename.empty())
      OS << Sep << "&result";
    for (unsigned I : llvm::seq(FT.getNumInputs()))
      OS << Sep << "&arg_" << I;
    OS << ");\n";
    if (!ResultTypename.empty())
      OS << "return result;\n";
    OS << "}";
  }
};

// Return true if T and its nested types are resolved and every struct
// among them has a C++ definition.
static bool isDefinedInCpp(mlir::Operation* From, mlir::Type T) {
  if (schir_common::isPlaceholder(T))
    return false;
  if (auto StructT = dyn_cast<StructType>(T))
    return !getDefinedStructCppTypename(From, StructT).empty();
  auto HasNested = dyn_cast<HasNestedTypes>(T);
  if (!HasNested)
    return true;
  llvm::SmallVector<mlir::Type, 4> Nested;
  HasNested.getNestedTypes(From->getParentOfType<mlir::ModuleOp>(), Nested);
  return llvm::all_of(Nested, [&](mlir::Type SubT) {
    return isDefinedInCpp(From, SubT);
  });
}

class DefineStructWriter : public NbdlSpecWriter {
public:
  using NbdlSpecWriter::NbdlSpecWriter;

  // Forward declare a struct or alias and mark an incomplete one, one that
  // holds an undefined class by value, or one whose init function is not
  // external, with DelayedDefAttrName.
  void DeclareStructLike(StructLike Op) {
    auto StructDef = dyn_cast<DefineStructOp>(Op.getOperation());
    if (StructDef && StructDef.isExternal())
      return;
    SetLoc(Op.getLoc());
    llvm::StringRef ClassKey = StructDef && StructDef.isTag() ? "struct"
                                                              : "class";
    WriteLinkageBegin(Op);
    OS << ClassKey << ' '
       << DropNamespacePrefix(mlir::SymbolTable::getSymbolName(Op)) << ";\n";
    WriteLinkageEnd(Op);
    Flush();
    FuncOp InitFn = StructDef ? lookupInitFn(StructDef) : FuncOp();
    if (!Op.isComplete() || holdsUndefinedClass(Op) ||
        (InitFn && !InitFn.isExternal()))
      Op->setAttr(DelayedDefAttrName,
                  mlir::UnitAttr::get(Op.getContext()));
  }

  // Define a struct or alias.
  void VisitStructLike(StructLike Op) {
    if (auto Alias = dyn_cast<DefineAliasOp>(Op.getOperation()))
      return VisitDefineAlias(Alias);
    VisitDefineStruct(cast<DefineStructOp>(Op.getOperation()));
  }

private:
  // Open an anonymous namespace if Op has internal linkage.
  void WriteLinkageBegin(StructLike Op) {
    if (hasInternalLinkage(Op))
      OS << "namespace {\n";
  }

  // Close the namespace of WriteLinkageBegin.
  void WriteLinkageEnd(StructLike Op) {
    if (hasInternalLinkage(Op))
      OS << "}\n";
  }

  // Return true if Op holds a value of a class without a C++ definition.
  static bool holdsUndefinedClass(StructLike Op) {
    llvm::SmallVector<mlir::Type, 4> Nested;
    Op.getStructType().getNestedTypes(Op->getParentOfType<mlir::ModuleOp>(),
                                      Nested);
    return llvm::any_of(Nested, [&](mlir::Type T) {
      auto QT = dyn_cast<QualType>(T);
      bool IsRef = QT && QT.getRefKind() != RefKind::None;
      return !IsRef && !isDefinedInCpp(Op, T);
    });
  }

  // Look up the init function of a struct or return null if it has none.
  static FuncOp lookupInitFn(DefineStructOp Op) {
    std::optional<llvm::StringRef> Name = Op.getInitFn();
    auto M = Op->getParentOfType<mlir::ModuleOp>();
    return Name && M ? M.lookupSymbol<FuncOp>(*Name) : FuncOp();
  }

  void VisitDefineStruct(DefineStructOp Op) {
    // Skip externally defined structs.
    if (Op.isExternal())
      return;

    SetLoc(Op.getLoc());
    ValueMapScope Scope(ValueMap);

    // Set the arg names first.
    SetLocalVal(Op.getSelf(), "(*this)");
    for (mlir::BlockArgument BlockArg : Op.getParams())
      SetLocalVarName(BlockArg, "arg_");

    if (Op.isTag())
      CreateTag(Op);
    else
      CreateClass(Op);
    Flush();
  }

  void VisitDefineAlias(DefineAliasOp Op) {
    SetLoc(Op.getLoc());
    llvm::SmallString<64> Typename;
    if (!schir::MappableToCpp::lookup(Op.getAliasedType(), Typename))
      return SetError("type is not mappable to C++", Op);
    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    WriteLinkageBegin(Op);
    OS << "class " << Name << " : public nbdl::strong_alias<" << Typename
       << "> {\n"
          "public:\n"
          "using Base = nbdl::strong_alias<" << Typename << ">;\n"
          "using Base::Base;\n"
          "using Base::operator=;\n"
          "};\n";
    WriteLinkageEnd(Op);
    Flush();
  }

  void CreateTag(DefineStructOp Op) {
    WriteLinkageBegin(Op);
    OS << "struct " << DropNamespacePrefix(Op.getSymName()) << " { };\n";
    WriteLinkageEnd(Op);
  }

  void CreateClass(DefineStructOp Op) {
    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    if (FuncOp InitFn = lookupInitFn(Op)) {
      WriteLinkage(InitFn);
      OS << "void " << DropNamespacePrefix(InitFn.getSymName()) << '(' << Name
         << "&);\n";
    }
    WriteLinkageBegin(Op);
    OS << "class " << Name << " {\n";
    OS << "public:\n";
    WriteMemberDecls(Op);
    WriteConstructor(Op);
    if (Op.getStable())
      WriteDeletedCopy(Name);
    OS << "};\n";
    WriteLinkageEnd(Op);
    Flush();
  }

  // Delete the copy and move constructors and assignments.
  void WriteDeletedCopy(llvm::StringRef Name) {
    OS << Name << '(' << Name << " const&) = delete;\n";
    OS << Name << "& operator=(" << Name << " const&) = delete;\n";
  }

  void WriteMemberDecls(DefineStructOp Op) {
    for (DefineMemberOp Member : Op.getMembers()) {
      if (CheckError())
        return;
      schir::SourceLocation PrevLoc = CurLoc;
      SetLoc(Member.getLoc());
      WriteCppTypename(Member, Member.getValue().getType());
      OS << ' ' << Member.getName() << ";\n";
      Flush();
      CurLoc = PrevLoc;
    }
  }

  void WriteConstructor(DefineStructOp Op) {
    llvm::StringRef Name = DropNamespacePrefix(Op.getSymName());
    OS << "explicit " << Name;
    OS << '(';
    llvm::interleaveComma(Op.getParams(), OS,
        [&](mlir::BlockArgument const& Arg) {
          if (schir_common::isPlaceholder(Arg.getType()))
            OS << "auto&&";
          else
            WriteCppTypename(Op, Arg.getType());
          OS << ' ';
          PrintLocalVal(Arg);
        });
    OS << ")";
    // Do not let a single untyped parameter hide the copy and move
    // constructors.
    if (Op.getParams().size() == 1 &&
        schir_common::isPlaceholder(Op.getParams().front().getType())) {
      OS << " requires (!";
      PrintSameAsConstraint(Op.getParams().front(), Name);
      OS << ")";
    }
    OS << " \n: ";

    llvm::interleaveComma(Op.getMembers(), OS,
        [&](DefineMemberOp Member) {
          OS << Member.getName() << '(';
          if (isInlineInit(Member))
            WriteInitArgs(Member);
          else
            WriteInitLambda(Member);
          OS << ')';
        });
    OS << "\n{";
    if (std::optional<llvm::StringRef> InitFn = Op.getInitFn())
      OS << ' ' << DropNamespacePrefix(*InitFn) << "(*this);";
    OS << " }\n";
  }

  // Return true if the init-args of Member are written without its ops.
  static bool isInlineInit(DefineMemberOp Member) {
    mlir::Operation* Value = Member.getValue().getDefiningOp();
    return llvm::all_of(Member.getInit().front(), [&](mlir::Operation& Op) {
      return &Op == Value ||
             isa<ContOp, LiteralOp, ConstexprOp, ConstOp, FuncNameOp, TagOp,
                 LiftStoreOp, UnwrapOp, CastArgOp>(Op);
    });
  }

  // Write an immediately invoked lambda that runs the ops of Member and
  // returns its constructed value.
  //  [&]() -> T {
  //    ...
  //    return T(init_arg...);
  //  }()
  void WriteInitLambda(DefineMemberOp Member) {
    auto Construct = Member.getValue().getDefiningOp<ConstructOp>();
    if (!Construct)
      return SetError("unsupported member value (WriteInitLambda)", Member);
    mlir::Block& Init = Member.getInit().front();
    if (Construct->getNextNode() != Init.getTerminator())
      return SetError("expecting the member value to be constructed last",
                      Member);
    ValueMapScope Scope(ValueMap);
    OS << "[&]() -> ";
    WriteCppTypename(Member, Construct.getType());
    OS << " {\n";
    for (mlir::Operation& Op : llvm::make_range(Init.begin(),
                                                Construct->getIterator()))
      Visit(&Op);
    OS << "return ";
    WriteCppTypename(Member, Construct.getType());
    OS << '(';
    WriteInitArgs(Member);
    OS << ");\n}()";
  }

  void WriteInitArgs(DefineMemberOp Member) {
    auto Construct = Member.getValue().getDefiningOp<ConstructOp>();
    if (!Construct)
      return SetError("unsupported member value (WriteInitArgs)", Member);
    llvm::interleaveComma(Construct.getArgs(), OS,
      [&](mlir::Value Arg) {
        // Check for later use or possibly later use
        // (due to unspecified order of evaluation)
        if (Arg.hasOneUse() ||
            (llvm::count(Construct.getArgs(), Arg) == 1 &&
              !hasLaterUse(Arg, Member)))
          WriteLastUseForwardedExpr(Arg);
        else
          WriteExpr(Arg);  // Not forwarded
      });
  }

  // Return true if a member after Member uses Arg.
  static bool hasLaterUse(mlir::Value Arg, DefineMemberOp Member) {
    mlir::Block* Body = Member->getBlock();
    return llvm::any_of(Arg.getUsers(), [&](mlir::Operation* User) {
      mlir::Operation* Op = Body->findAncestorOpInBlock(*User);
      return Op && Member->isBeforeInBlock(Op);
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
      Writer.VisitFunc(FuncOp);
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
  } else {
    return std::make_tuple(std::string("unhandled operation"),
                static_cast<schir::SourceLocationEncoding*>(nullptr), Op);
  }
}

std::string getMappedCppTypename(mlir::Value V) {
  mlir::Type T = V.getType();
  if (auto ST = dyn_cast<StoreType>(T))
    T = ST.getAlts().size() == 1 ? ST.getAlts().front().getValue()
                                 : mlir::Type();
  if (!T || !isDefinedInCpp(V.getParentRegion()->getParentOp(), T))
    return {};
  llvm::SmallString<64> Typename;
  if (!schir::MappableToCpp::lookup(T, Typename))
    return {};
  return Typename.str().str();
}

// Print visit expr including possible sfinae wrapper.
std::pair<llvm::LogicalResult, std::string /*ErrMsg*/>
writeVisitExpr(nbdl_spec::VisitOp Op, llvm::raw_ostream& OS) {
  auto LexerWriter = [&OS](schir::SourceLocation, llvm::StringRef Buffer) {
    OS << Buffer;
  };

  NbdlSpecWriter Writer(LexerWriter);

  // Populate the input args with declvals.
  auto Scope = Writer.MakeValueMapScope();
  for (mlir::Value Arg : Op.getArgs()) {
    std::string Typename = getMappedCppTypename(Arg);
    if (Typename.empty())
      continue;
    Writer.SetLocalVal(Writer.StripStoreCasts(Arg),
        "::nbdl::detail::declval<" + Typename + ">()");
  }

  Writer.WriteVisitExpr(Op);
  Writer.Commit(); // Writer has its own buffer.
  return {llvm::failure(Writer.CheckError()), std::move(Writer.ErrMsg)};
}
} // namespace nbdl_spec

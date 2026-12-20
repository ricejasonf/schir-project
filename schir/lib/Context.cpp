//===--- Context.cpp - SchirScheme Context Implementation -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implementations for schir scheme Context.
//
//===----------------------------------------------------------------------===//

#include "schir/Builtins.h"
#include "schir/Context.h"
#include "schir/Dialect.h"
#include "schir/Lexer.h"
#include "schir/Mangle.h"
#include "schir/Mlir.h"
#include "schir/OpGen.h"
#include "schir/Parser.h"
#include "schir/Source.h"
#include "schir/SourceManager.h"
#include "schir/Value.h"
#include "schir/ValueVisitor.h"
#include "mlir/Bytecode/BytecodeReader.h"
#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h" // TODO move to OpGen
#include "mlir/Parser/Parser.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/FormatAdapters.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/IOSandbox.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Unicode.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <string>

#if __has_include(<dlfcn.h>)
#include <dlfcn.h>
#define SCHIR_HAS_DLADDR 1
#else
#define SCHIR_HAS_DLADDR 0
#endif

using namespace schir;

void ValueBase::dump() {
  write(llvm::errs(), this);
  llvm::errs() << '\n';
}

void Value::dump() {
  write(llvm::errs(), *this);
  llvm::errs() << '\n';
}

schir::SourceLocation Value::getSourceLocation(mlir::Operation* Op) {
  return schir::SourceLocation(mlir::OpaqueLoc
    ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(Op->getLoc()));
}

// NameForImportVar - Because we use String* for storing mangled
//                    names, we need to create one for "import"
//                    which is special. We also give it a relatively
//                    simple, readable symbol name.
schir::ExternString<20> NameForImportVar;
schir::ExternSyntax<> _SCHIR_import;
schir::ExternString<20> NameForLoadModuleVar;
schir::ExternFunction _SCHIR_load_module;

Context::Context()
  : ContinuationStack<Context>(),
    ContextLocalLookup(),
    Heap(MiB),
    CurrentEnv(Empty()),
    DialectRegistry(std::make_unique<mlir::DialectRegistry>()),
    MLIRContext(std::make_unique<mlir::MLIRContext>(*DialectRegistry)),
    SourceManager(nullptr),
    OpGen(nullptr)
{
  NameForImportVar = SCHIR_IMPORT_VAR;
  _SCHIR_import = schir::builtins::import_;
  NameForLoadModuleVar = SCHIR_LOAD_MODULE_VAR;
  _SCHIR_load_module = schir::builtins::load_module;
  AddKnownAddress(NameForLoadModuleVar.Value.getStringRef(),
                  _SCHIR_load_module);
  RegisterModule(SCHIR_BASE_LIB_STR, SCHIR_BASE_LOAD_MODULE);
  RegisterModule(SCHIR_MLIR_LIB_STR, SCHIR_MLIR_LOAD_MODULE);
  SCHIR_BASE_INIT(*this);
}

Context::~Context() {
  // Destroy shared objects while the MLIR context they may refer to lives.
  SharedPtrs.clear();
}

bool Context::CheckError() {
  return OpGen && OpGen->CheckError();
}

Environment::Environment(Context& C, schir::Symbol* ModulePrefix)
  : ValueBase(ValueKind::Environment),
    OpGen(std::make_unique<schir::OpGen>(C, ModulePrefix)),
    EnvMap(0)
{ }
Environment::~Environment() = default;

Module* Context::RegisterModule(llvm::StringRef MangledName,
                                schir::ModuleLoadNamesFn* LoadNames) {
  auto Result = Modules.try_emplace(MangledName,
        std::make_unique<Module>(*this, LoadNames));
  auto Itr = Result.first;
  bool DidInsert = Result.second;

  assert(DidInsert && "module should be created only once");
  return Itr->second.get();
}

void Context::Import(schir::ImportSet* ImportSet) {
  OpGen->Import(ImportSet);
  if (OpGen->CheckError())
    return;

  Cont();
}

EnvFrame* Context::PushLambdaFormals(Value Formals,
                                     bool& HasRestParam) {
  llvm::SmallVector<Value, 8> Ids;
  HasRestParam = false;
  if (CheckLambdaFormals(Formals, Ids,
                         HasRestParam)) return nullptr;

  llvm::SmallSet<std::pair<uintptr_t, uintptr_t>, 8> IdSet;
  // ensure uniqueness of names
  for (Value Id : Ids) {
    auto Result = IdSet.insert(GetIdentifierUniqueId(Id));
    if (!Result.second) {
      OpGen->SetError("duplicate parameter name", Id);
    }
  }

  return PushEnvFrame(Ids, /*IsLambdaScope=*/true);
}

std::pair<uintptr_t, uintptr_t> Context::GetIdentifierUniqueId(Value V) {
  assert(isIdentifier(V) && "expecting identifier");
  if (auto* S = dyn_cast<Symbol>(V))
    return {Value(S->getString()).getOpaqueValue(), 0};

  auto* SC = cast<SyntaxClosure>(V);
  return {Value(unwrapIdentifier(SC)->getString()).getOpaqueValue(),
          Value(SC).getOpaqueValue()};
}

EnvFrame* Context::PushEnvFrame(llvm::ArrayRef<Value> Ids,
                                bool IsLambdaScope) {
  EnvFrame* E = CreateEnvFrame(Ids, IsLambdaScope, CurrentEnv);
  CurrentEnv = E;
  return E;
}

void Context::PushLocalBinding(Binding* B) {
  AddBinding(cast<EnvFrame>(CurrentEnv), B);
}

void Context::AddBinding(EnvFrame* EF, Binding* B) {
  EF->AddedBindings = CreatePair(B, EF->AddedBindings);
}

// Restore the parent of PopOff as the current environment.
void Context::PopEnvFrame(EnvFrame* PopOff) {
  CurrentEnv = PopOff->Parent;
}

// CheckLambdaFormals - Returns true on error
bool Context::CheckLambdaFormals(Value Formals,
                                 llvm::SmallVectorImpl<Value>& Names,
                                 bool& HasRestParam) {
  Value V = Formals;
  if (isa<Empty>(V))
    return false;

  if (isIdentifier(V)) {
    // If the formals are just a Symbol
    // or an improper list ending with a
    // Symbol, then that Symbol is a "rest"
    // parameter that binds remaining
    // arguments as a list.
    Names.push_back(V);
    HasRestParam = true;
    return false;
  }
  Pair* P = dyn_cast<Pair>(V);
  if (!P || !isIdentifier(P->Car)) {
    OpGen->SetError("invalid formals syntax", V);
    return true;
  }
  V = P->Car;
  Names.push_back(V);
  return CheckLambdaFormals(P->Cdr, Names, HasRestParam);
}

EnvEntry Context::Lookup(Value Id, Value Env) {
  while (auto* EF = dyn_cast<EnvFrame>(Env)) {
    if (EnvEntry Result = EF->LookupBindings(Id))
      return Result;
    Env = EF->Parent;
  }

  if (auto* E = dyn_cast<Environment>(Env)) {
    if (auto* Name = dyn_cast<Symbol>(Id)) {
      if (EnvEntry Result = E->Lookup(*this, Name))
        return Result;
      if (Name->Equiv("import"))
        return EnvEntry{_SCHIR_import, NameForImportVar};
      if (Name->Equiv("load_module"))
        return EnvEntry{_SCHIR_load_module, NameForLoadModuleVar};
    }
    return EnvEntry();
  }

  assert(isa<Empty>(Env) && "invalid environment");
  return EnvEntry();
}

mlir::Operation* Context::getModuleOp() {
  return ModuleOp;
}
void Context::printModuleOp() {
  return cast<mlir::ModuleOp>(ModuleOp).print(llvm::outs());
}

void Context::verifyModule() {
  mlir::ModuleOp M = cast<mlir::ModuleOp>(ModuleOp);
  if (mlir::failed(mlir::verify(M))) {
    llvm::errs() << "error: verfication failed\n";
  }
}

namespace {
class Writer : public ValueVisitor<Writer> {
  friend class ValueVisitor<Writer>;
  using Base = ValueVisitor<Writer>;
  unsigned IndentationLevel = 0;
  llvm::raw_ostream &OS;

  bool isIdentifier(schir::String* Str) {
    // Use the lexer to identify an identifier.
    schir::Lexer Lexer(Str->getView());
    schir::Token Tok;
    Lexer.Lex(Tok);
    return (Tok.Kind == tok::identifier &&
            Tok.getLength() == Str->size());
  }

public:
  Writer(llvm::raw_ostream& OS)
    : OS(OS)
  { }

  void Visit(Value V) {
    if (!V)
      OS << "#<NULLPTR>";
    else
      Base::Visit(V);
  }

private:
  void PrintFormattedWhitespace() {
    // We could handle indentation and new lines
    // more dynamically here probably
    assert(IndentationLevel < 100 && "IndentationLevel overflow suspected");

    OS << '\n';
    for (unsigned i = 0; i < IndentationLevel; ++i) {
      OS << ' ';
    }
  }

  void VisitValue(Value V) {
    OS << "#<Value of Kind:"
       << getKindName(V.getKind())
       << ">";
  }

  void VisitSourceValue(SourceValue* SV) {
    schir::SourceLocation Loc = SV->getSourceLocation();
    OS << "#<SourceValue {"
       << Loc.getEncoding()
       << "}>";
  }

  void VisitUndefined(Undefined U) {
    OS << "#<Undefined";
    if (Value Tracer = U.getTracer()) {
      OS << " {";
      Visit(Tracer);
      OS << '}';
    }
    OS << ">";
  }

  void VisitForwardRef(ForwardRef* F) {
    OS << "#<ForwardRef {";
    Visit(F->Val);
    OS << "}>";
  }

  void VisitBool(Bool V) {
    if (V)
      OS << "#t";
    else
      OS << "#f";
  }

  void VisitByteVector(ByteVector* BV) {
    OS << "#u8(";
    llvm::StringRef Bytes = BV->getView();
    llvm::SmallVector<char, 4> HexCode;
    auto encode_hex = [&HexCode](unsigned char c) {
      detail::encode_hex(c, HexCode);
      if (HexCode.size() == 1)
        HexCode.insert(HexCode.begin(), '0');
    };
    if (!Bytes.empty()) {
      unsigned char c = Bytes[0];
      encode_hex(c);
      OS << "#x" << HexCode;
      Bytes = Bytes.drop_front();
    }
    for (unsigned char c : Bytes) {
      HexCode.clear();
      encode_hex(c);
      OS << " #x" << HexCode;
    }
    OS << ")";
  }

  void VisitEmpty(Empty) {
    OS << "()";
  }

  void VisitError(Error* E) {
    OS << "(error ";
    Visit(E->getMessage());
    OS << " ";
    VisitCdr(E->getIrritants());
  }

  void VisitExternName(ExternName* E) {
    OS << "#_" << E->getView();
  }

  void VisitInt(Int V) { OS << int32_t{V}; }
  void VisitFloat(Float* V) {
    llvm::SmallVector<char, 16> Buffer;
    llvm::APFloat Val = V->getVal();
    if (!Val.isInfinity() && !Val.isNaN()) {
      Val.toString(Buffer);
      llvm::transform(Buffer, Buffer.begin(), llvm::toLower);
      // Distinguish from exact integers so it reads back as inexact.
      if (!llvm::is_contained(Buffer, '.') && !llvm::is_contained(Buffer, 'e'))
        llvm::append_range(Buffer, llvm::StringRef(".0"));
      OS << Buffer;
    } else if (Val.isInfinity() && !Val.isNegative()) {
      OS << "+inf.0";
    } else if (Val.isInfinity()) {
      OS << "-inf.0";
    } else if (Val.isNegative()) {
      OS << "-nan.0";
    } else {
      OS << "+nan.0";
    }
  }

  void VisitPair(Pair* P) {
    // Iterate the whole list to print
    // in standard list notation
    ++IndentationLevel;
    OS << '(';
    Visit(P->Car);
    VisitCdr(P->Cdr);
    --IndentationLevel;
  }

  // VisitCdr - Print the rest of a list
  void VisitCdr(Value Cdr) {
    while (Pair* P = dyn_cast<Pair>(Cdr)) {
      OS << ' ';
      //PrintFormattedWhitespace();
      Visit(P->Car);
      Cdr = P->Cdr;
    };

    if (!isa<Empty>(Cdr)) {
      OS << " . ";
      Visit(Cdr);
    }
    OS << ')';
  }

  void VisitQuote(Quote* Q) {
    OS << "(quote ";
    Visit(Q->Val);
    OS << ")";
  }

  void VisitVector(Vector* Vec) {
    OS << "#(";
    ArrayRef<Value> Xs = Vec->getElements();
    if (!Xs.empty()) {
      Visit(Xs[0]);
      Xs = Xs.drop_front(1);
      for (Value X : Xs) {
        OS << ' ';
        Visit(X);
      }
    }
    OS << ')';
  }

  // Write the record type symbol and the fields.
  void VisitRecord(Record* R) {
    OS << "#<record " << R->getType()->getStringRef();
    for (Value X : R->getFields()) {
      OS << ' ';
      Visit(X);
    }
    OS << '>';
  }

  void VisitEnvFrame(EnvFrame* E) {
    OS << "#<EnvFrame {";
    if (E->isLambdaScope())
      OS << "IsLambda, ";
    OS << "Bindings: {";
    // Print the name of each binding.
    llvm::interleaveComma(E->getBindings(), OS,
      [&](Value B) {
        VisitBinding(cast<Binding>(B));
      });
    OS << "} AddedBindings: {";
    Visit(E->getAddedBindings());
    OS << "}}>";

  }

  void VisitBinding(Binding* B) {
    OS << "#<Binding {";
    Visit(B->getIdentifier());
    OS << ", ";
    Visit(B->getValue());
    OS << "}>";
  }

  void WriteLiteral(llvm::StringRef Str, char Delimiter) {
    OS << Delimiter;
    while (Str.size() > 0) {
      unsigned ConsumeLen = 1;
      // Escape all special characters.
      switch(Str[0]) {
        case '\a':
          OS << "\\a";
          break;
        case '\b':
          OS << "\\b";
          break;
        case '\t':
          OS << "\\t";
          break;
        case '\n':
          OS << "\\n";
          break;
        case '\r':
          OS << "\\r";
          break;
        case '"':
          if (Delimiter == '"')
            OS << "\\\"";
          else
            OS << '"';
          break;
        case '\\':
          // Output an escaped backslash.
          // ie Output 2 backslashes.
          OS << "\\\\";
          break;
        case '|':
          if (Delimiter == '|')
            OS << "\\|";
          else
            OS << '|';
          break;
        default: {
          auto [Decoded, Length] = detail::Utf8View(Str).decode_front();
          if (llvm::sys::unicode::isPrintable(Decoded)) {
            OS << Str.take_front(Length);
            ConsumeLen = Length;
          } else {
            // Handle non-printable characters as escaped
            // hexadecimal codes.
            llvm::SmallVector<char, 8> HexCode;
            detail::encode_hex(Decoded, HexCode);
            OS << "\\x" << HexCode << ';';
          }

        }
      }
      Str = Str.drop_front(ConsumeLen);
    }
    OS << Delimiter;
  }

  void VisitSymbol(Symbol* S) {
    // If the symbol is a valid identifer then print it raw.
    if (isIdentifier(S->getString())) {
      OS << S->getView();
    } else {
      // Otherwise it must be escaped via | |
      WriteLiteral(S->getView(), '|');
    }
  }

  void VisitString(String* S) {
    WriteLiteral(S->getView(), '"');
  }

  void VisitChar(schir::Char Char) {
    uint32_t C = uint32_t(Char);
    OS << "#\\";
    switch (char(C)) {
      case '\0':
        OS << "null";
        break;
      case '\a':
        OS << "alarm";
        break;
      case '\b':
        OS << "backspace";
        break;
      case '\x7F':
        OS << "delete";
        break;
      case '\x1B':
        OS << "escape";
        break;
      case '\n':
        OS << "newline";
        break;
      case '\r':
        OS << "return";
        break;
      case ' ':
        OS << "space";
        break;
      case '\t':
        OS << "tab";
        break;
      default:
        if (llvm::sys::unicode::isPrintable(C) &&
            !llvm::sys::unicode::isFormatting(C)) {
          llvm::SmallVector<char, 4> ByteSequence;
          detail::encode_utf8(C, ByteSequence);
          OS << ByteSequence;
        } else {
          // Handle non-printable characters as escaped
          // hexadecimal codes.
          llvm::SmallVector<char, 8> HexCode;
          detail::encode_hex(C, HexCode);
          OS << "x" << HexCode;
        }
        break;
    }
  }

  void VisitAny(Any* A) {
    if (mlir::Value V = schir::any_cast<mlir::Value>(A)) {
      OS << "#mlir.value{";
      V.print(OS);
      OS << '}';
    } else if (mlir::Type T = schir::any_cast<mlir::Type>(A)) {
      OS << "#mlir.type{";
      T.print(OS);
      OS << '}';
    } else {
      OS << "#any{";
      OS << uintptr_t(A->getOpaquePtr())
         << '}';
    }
  }

  void VisitOperation(Operation* Op) {
    OS << "#op{";
    Op->print(OS);
    OS << '}';
  }

  void VisitSyntaxClosure(SyntaxClosure* E) {
    // The context of closure is lost when printing this.
    OS << "#<SyntaxClosure {";
    Visit(E->Node);
    OS << "}>";
  }
};

} // end anon namespace

namespace schir {
void write(llvm::raw_ostream& OS, Value V) {
  Writer W(OS);
  return W.Visit(V);
}

void compile(Context& C, Value V, Value Env, Value Handler) {
  schir::Value Args[3] = {V, Env, Handler};
  C.Apply(SCHIR_BASE_VAR(compile), ValueRefs(Args));
}

void eval(Context& C, Value V, Value Env) {
  schir::Value Args[2] = {V, Env};
  C.Apply(SCHIR_BASE_VAR(eval), ValueRefs(Args));
}

// this handles non-immediate values
// and assumes the values have the same kind
bool equal_slow(Value V1, Value V2) {
  assert(isCommonKind(V1, V2) &&
      "inputs are expected to have same kind");

  switch (V1.getKind()) {
  case ValueKind::String:
    return cast<String>(V1)->Equiv(cast<String>(V2));
  case ValueKind::Pair:
  case ValueKind::PairWithSource: {
    Pair* P1 = cast<Pair>(V1);
    Pair* P2 = cast<Pair>(V2);
    // FIXME this does not handle cyclic refs
    return equal(P1->Car, P2->Car) &&
           equal(P1->Cdr, P2->Cdr);
  }
  case ValueKind::Vector:
    llvm_unreachable("TODO");
    return false;
  case ValueKind::SyntaxClosure: {
    auto* SC1 = cast<SyntaxClosure>(V1);
    auto* SC2 = cast<SyntaxClosure>(V2);
    return equal(SC1->Node, SC2->Node) &&
           equal(SC1->Env, SC2->Env);
  }
  default:
      return eqv(V1, V2);
  }
}

// this handles non-immediate values
// and assumes the values have the same kind
bool eqv_slow(Value V1, Value V2) {
  assert(V1.getKind() == V2.getKind() &&
      "inputs are expected to have same kind");
  switch (V1.getKind()) {
  case ValueKind::Symbol:
    return cast<Symbol>(V1)->Equiv(
              cast<Symbol>(V2));
  case ValueKind::String:
    return cast<String>(V1)->Equiv(
              cast<String>(V2));
  case ValueKind::Float:
    return cast<Float>(V1)->getVal() ==
              cast<Float>(V2)->getVal();
  case ValueKind::Any:
    return cast<Any>(V1)->equal(cast<Any>(V2));
  default:
      return false;
  }
}

} // end namespace schir

void Context::EmitStackSpaceError() {
  // TODO We should probably clear the stack
  //      and run this as a continuation
  RaiseError("insufficient stack space");
}

// ImportValue returns false if the name already exists
// and points to a different location.
bool Environment::ImportValue(String* Name, String* MangledName) {
  assert(Name && "name should point to a string in identifier table");
  assert(MangledName && "import requires external name");
  String*& MangledNameEntry = EnvMap[Name];
  if (MangledNameEntry == nullptr) {
    MangledNameEntry = MangledName;
    return true;
  }
  // Do nothing if the value is the same "location".
  return MangledName == MangledNameEntry;
}

EnvEntry Environment::Lookup(schir::Context& C, Symbol* S) {
  String* MangledName = EnvMap.lookup(S->getString());
  if (!MangledName)
    return EnvEntry();
  Value Val = C.GetKnownValue(MangledName->getStringRef());
  if (!Val) {
    auto* EN = C.CreateExternName(S->getSourceLocation(), MangledName);
    Val = Undefined(EN);
  }
  return EnvEntry{Val, MangledName};
}

EnvEntry Module::Lookup(schir::Context& C, String* S) {
  String* MangledName = Map.lookup(S);
  if (!MangledName)
    return EnvEntry();
  Value Val = C.GetKnownValue(MangledName->getStringRef());
  if (!Val) {
    auto* EN = C.CreateExternName(S->getSourceLocation(), MangledName);
    Val = Undefined(EN);
  }
  return EnvEntry{Val, MangledName};
}

EnvEntry ImportSet::Lookup(schir::Context& C, Symbol* S) {
  switch(Kind) {
  case ImportKind::Library:
    return cast<Module>(Specifier)->Lookup(C, S);
  case ImportKind::Only:
    // Specifier is a list of Symbols
    return isInIdentiferList(S) ? Parent->Lookup(C, S) : EnvEntry{};
  case ImportKind::Except:
    // Specifier is a list of Symbols
    return !isInIdentiferList(S) ? Parent->Lookup(C, S) : EnvEntry{};
  case ImportKind::Prefix: {
    llvm::StringRef Str = S->getVal();
    // Specifier is just a Symbol
    llvm::StringRef Prefix = cast<Symbol>(Specifier)->getVal();
    if (!Str.consume_front(Prefix)) return {};
    S = C.CreateSymbol(Str, S->getSourceLocation());
    return Parent->Lookup(C, S);
  }
  case ImportKind::Rename:
    // Specifier is a list of pairs of symbols
    return LookupFromPairs(C, S);
  }
  llvm_unreachable("invalid import kind");
}

EnvEntry ImportSet::LookupFromPairs(schir::Context& C, Symbol* S) {
  // The syntax of Specifier should be checked already
  assert(Kind == ImportKind::Rename && "expecting import rename");
  Value CurrentRow = Specifier;
  while (Pair* P = dyn_cast<Pair>(CurrentRow)) {
    Pair* Row = cast<Pair>(P->Car);
    Symbol* Key   = cast<Symbol>(Row->Car);
    Symbol* Value = cast<Symbol>(cast<Pair>(Row->Cdr)->Car);
    if (S->Equiv(Value)) return Parent->Lookup(C, Key);
    CurrentRow = P->Cdr;
  }
  return {};
}

String* ImportSet::FilterName(schir::Context& C, String* S) {
  // recurse all the way to the module and
  // traverse back down removing or replacing the String
  if (Kind == ImportKind::Library) {
    Module* M = cast<Module>(Specifier);
    assert(M->Lookup(C, S) && "filtered name not in library");
    return S;
  }
  S = Parent->FilterName(C, S);
  if (!S)
    return nullptr;
  switch(Kind) {
  case ImportKind::Only:
    // filter if not in the list
    return isInIdentiferList(S) ? S : nullptr;
  case ImportKind::Except:
    // filter if its in the list
    return !isInIdentiferList(S) ? S : nullptr;
  case ImportKind::Prefix: {
    // add the prefix
    llvm::StringRef Str = S->getView();
    llvm::StringRef Prefix = cast<Symbol>(Specifier)->getVal();
    return C.CreateIdTableEntry(Prefix, Str);
  }
  case ImportKind::Rename:
    return FilterFromPairs(C, S);
  default:
    llvm_unreachable("invalid import kind");
  }
}

String* ImportSet::FilterFromPairs(schir::Context& C, String* S) {
  assert(Kind == ImportKind::Rename && "expecting import rename");
  for (Value El : Specifier) {
    Pair* Row = cast<Pair>(El);
    String* Key   = cast<Symbol>(Row->Car)->getString();
    String* Value = cast<Symbol>(cast<Pair>(Row->Cdr)->Car)->getString();
    if (S->Equiv(Key)) return Value;
  }
  return S;
}

// CreateImportSet - Return a created import set from an import-spec,
//                   or nullptr if a continuation was called
//                   (ie for an error or LoadModule).
//
void Context::CreateImportSet(Value Spec) {
  ImportSet::ImportKind Kind;
  Symbol* Keyword = dyn_cast_or_null<Symbol>(Spec.car());
  if (!Keyword) {
    OpGen->SetError("expecting import set", Spec);
    return;
  }
  // TODO perhaps we could intern these keywords in the IdTable
  if (Keyword->Equiv("only")) {
    Kind = ImportSet::ImportKind::Only;
  } else if (Keyword->Equiv("except")) {
    Kind = ImportSet::ImportKind::Except;
  } else if (Keyword->Equiv("rename")) {
    Kind = ImportSet::ImportKind::Rename;
  } else if (Keyword->Equiv("prefix")) {
    Kind = ImportSet::ImportKind::Prefix;
  } else {
    // ImportSet::ImportKind::Library;
    PushCont([this](Context& C, ValueRefs Args) {
      Module* M = cast<schir::Module>(Args[0]);
      C.Cont(new (*this) ImportSet(M));
    });
    schir::Mangler Mangler;
    std::string ModuleNameStr = Mangler.mangleModule(schir::ManglePrefix, Spec);
    if (ModuleNameStr.empty())
      return RaiseError(Mangler.getError());
    Symbol* ModuleName = CreateSymbol(ModuleNameStr, Spec.getSourceLocation());

    // Insert a call to load_module for transitive imports.
    OpGen->createLoadModule(Spec.getSourceLocation(), ModuleName);

    LoadModule(ModuleName);
    return;
  }

  Value ParentSpec = cadr(Spec);
  Spec = cddr(Spec);

  PushCont([this, Kind](Context& C, ValueRefs Args) {
    ImportSet* Parent = cast<ImportSet>(Args[0]);
    Value Spec = C.getCapture(0);

    if (Kind == ImportSet::ImportKind::Prefix) {
      Symbol* Prefix = dyn_cast_or_null<Symbol>(C.car(Spec));
      if (!Prefix) {
        C.RaiseError("expected identifier for prefix", Spec);
        return;
      }
      if (!isa_and_nonnull<Empty>(C.cdr(Spec))) {
        C.RaiseError("expected end of list", Spec);
        return;
      }
      C.Cont(new (*this) ImportSet(Kind, Parent, Prefix));
      return;
    }

    // Identifier (pairs) list
    // Check the syntax and that each provided name
    // exists in the parent import set
    if (!isa_and_nonnull<Pair>(Spec)) {
      C.RaiseError("expecting list");
      return;
    }

    // Spec is now the list of ids to be used by ImportSet
    Value Name;
    for (auto [Loc, El] : WithSource(Spec)) {
      C.setLoc(Loc);
      switch (Kind) {
      case ImportSet::ImportKind::Only:
      case ImportSet::ImportKind::Except:
        Name = El;
        break;
      case ImportSet::ImportKind::Rename: {
        Pair* P2 = dyn_cast<Pair>(El);
        if (!P2)
         return C.RaiseError("expected pair", El);
        Name = P2->Car;
        Value Rename = Value(P2).cadr();
        if (!Rename || !isIdentifier(Name) || !isIdentifier(Rename))
          return C.RaiseError("expected pair of identifiers",
                              schir::Value(P2));
        break;
      }
      default:
        llvm_unreachable("invalid import set kind");
      }

      if (!isIdentifier(Name))
        return C.RaiseError("expected identifier", Name);

      // TODO Support syntactic closures.
      EnvEntry LookupResult;
      if (auto* S = dyn_cast<Symbol>(Name))
        LookupResult = Parent->Lookup(C, S);
      if (!LookupResult)
        return C.RaiseError("name does not exist in import set");
    }
    C.Cont(new (*this) ImportSet(Kind, Parent, Spec));
  }, CaptureList{Spec});
  CreateImportSet(ParentSpec);
}

namespace {
  bool checkPortableFilename(llvm::StringRef Filename) {
    for (char c : Filename) {
      if ((c < 'a' || c > 'z') &&
          (c < '0' || c > '9') &&
          (c != '.') &&
          (c != '_') &&
          (c != '-'))
        return false;
    }
    return true;
  }

  // Append to Output the relative path to a module sans any file extension.
  void getModulePath(schir::Context& C, llvm::StringRef MangledName,
                     llvm::SmallVectorImpl<char>& Output) {
    MangledName.consume_front(schir::ManglePrefix);
    llvm::StringRef Input = MangledName;
    while (!Input.empty()) {
      unsigned PrevLen = Output.size();
      if (!Mangler::parseModuleNameNode(Input, Output))
        return C.RaiseError("invalid module mangling");
      // Check characters
      auto LibraryNamePart
        = llvm::StringRef(Output.begin(), Output.size()).drop_front(PrevLen);
      // Check for weird stuff.
      if (!checkPortableFilename(LibraryNamePart))
        return C.RaiseError("nonportable filename characters for module path");
      Output.push_back('/');
    }

    // Disallow relative path weirdness after the module root path.
    llvm::sys::path::remove_dots(Output, /*remove_dot_dot*/true);
  }

  // Name the attribute that lists the source files of a prebuilt library.
  constexpr llvm::StringLiteral SourcesAttrName = "schir.sources";

  // Append to Output the prebuilt module filename of a library.
  void getPrebuiltModuleFilename(llvm::StringRef Dir,
                                 llvm::StringRef MangledName,
                                 llvm::SmallVectorImpl<char>& Output) {
    Output.append(Dir.begin(), Dir.end());
    llvm::sys::path::append(Output, llvm::Twine(MangledName, ".sld.bc"));
  }

  // Get the prebuilt module directory or an empty string when it is unset.
  llvm::StringRef getPrebuildModulePath(schir::Context& C) {
    auto* Path = dyn_cast<String>(SCHIR_BASE_VAR(prebuild_module_path).get(C));
    return Path ? Path->getView() : llvm::StringRef();
  }

  // Get the modification time of the binary that contains the compiler.
  std::optional<llvm::sys::TimePoint<>> getCompilerModificationTime() {
    std::string Path;
#if SCHIR_HAS_DLADDR
    Dl_info Info;
    if (dladdr(reinterpret_cast<void*>(&getCompilerModificationTime), &Info) &&
        Info.dli_fname)
      Path = Info.dli_fname;
#endif
    llvm::sys::fs::file_status Status;
    if (Path.empty() || llvm::sys::fs::status(Path, Status))
      Path = llvm::sys::fs::getMainExecutable(nullptr, nullptr);
    if (Path.empty() || llvm::sys::fs::status(Path, Status))
      return std::nullopt;
    return Status.getLastModificationTime();
  }

  // Check that a prebuilt library is newer than its sources and the compiler.
  // Treat equal times as stale since file times are coarse.
  bool isPrebuiltFresh(mlir::ModuleOp Lib, llvm::sys::TimePoint<> BuildTime,
                       llvm::StringRef SourcePath) {
    auto Sources = Lib->getAttrOfType<mlir::ArrayAttr>(SourcesAttrName);
    if (!Sources)
      return SourcePath.empty();
    // Do not use a library built from a different source file.
    if (!SourcePath.empty() &&
        (Sources.empty() ||
         llvm::cast<mlir::StringAttr>(Sources[0]).getValue() != SourcePath))
      return false;
    std::optional<llvm::sys::TimePoint<>> CompilerTime
      = getCompilerModificationTime();
    if (CompilerTime && *CompilerTime >= BuildTime)
      return false;
    for (llvm::StringRef Source : Sources.getAsValueRange<mlir::StringAttr>()) {
      llvm::sys::fs::file_status Status;
      if (!llvm::sys::fs::status(Source, Status) &&
          Status.getLastModificationTime() >= BuildTime)
        return false;
    }
    return true;
  }

  // Make a path absolute and remove its dots.
  std::string normalizePath(llvm::StringRef Path) {
    llvm::SmallString<128> Result(Path);
    llvm::sys::fs::make_absolute(Result);
    llvm::sys::path::remove_dots(Result, /*remove_dot_dot=*/true);
    return std::string(Result);
  }

  // Replace mlir::OpaqueLocs with mlir::FileLineColLocs
  void convertToFileLocations(schir::Context& C, mlir::Operation* Op) {
    if (!C.SourceManager)
      return;
    struct Entry {
      mlir::StringAttr Path;
      SourceLineTable Lines;
    };
    llvm::DenseMap<unsigned, std::optional<Entry>> Files;
    mlir::AttrTypeReplacer Replacer;
    Replacer.addReplacement([&](mlir::OpaqueLoc OLoc) -> mlir::Attribute {
      schir::SourceLocation Loc(mlir::OpaqueLoc
        ::getUnderlyingLocationOrNull<schir::SourceLocationEncoding*>(OLoc));
      schir::SourceFile File = C.SourceManager->getFile(Loc);
      if (!File.isValid())
        return OLoc.getFallbackLocation();
      std::optional<Entry>& E = Files[File.StartLoc.getEncoding()];
      if (!E)
        E = Entry{
            mlir::StringAttr::get(Op->getContext(), normalizePath(File.Name)),
            SourceLineTable(File)};
      auto [Line, Column] = E->Lines.getLineAndColumn(Loc);
      return mlir::FileLineColLoc::get(E->Path, Line, Column);
    });
    Replacer.recursivelyReplaceElementsIn(Op, /*replaceAttrs=*/false,
                                          /*replaceLocs=*/true);
  }

  // Replace mlir::FileLineColLocs with mlir::OpaqueLocs
  // Leave the locations of files that cannot be opened.
  void convertToSourceLocations(schir::Context& C, mlir::Operation* Op) {
    if (!C.OpenSourceFileFn)
      return;
    llvm::DenseMap<mlir::StringAttr, std::optional<SourceLineTable>> Files;
    mlir::AttrTypeReplacer Replacer;
    Replacer.addReplacement([&](mlir::FileLineColLoc FLoc) -> mlir::Attribute {
      auto [Itr, IsNew] = Files.try_emplace(FLoc.getFilename());
      if (IsNew) {
        schir::SourceFile File
          = C.OpenSourceFileFn(normalizePath(FLoc.getFilename()));
        if (File.isValid())
          Itr->second = SourceLineTable(File);
      }
      if (!Itr->second)
        return FLoc;
      schir::SourceLocation Loc
        = Itr->second->getLocation(FLoc.getLine(), FLoc.getColumn());
      if (!Loc.isValid())
        return FLoc;
      return mlir::OpaqueLoc::get(Loc.getOpaqueEncoding(), FLoc.getContext());
    });
    Replacer.recursivelyReplaceElementsIn(Op, /*replaceAttrs=*/false,
                                          /*replaceLocs=*/true);
  }

  // Read a module file as bytecode or text without verifying it.
  mlir::OwningOpRef<mlir::ModuleOp> readModuleFile(mlir::MLIRContext* MCtx,
                                                   llvm::StringRef Filename) {
    return mlir::parseSourceFile<mlir::ModuleOp>(
        Filename, mlir::ParserConfig(MCtx, /*verifyAfterParse=*/false));
  }

  // Move the libraries of a module file that are not loaded into TopOp.
  void mergeModuleFile(schir::Context& C, mlir::ModuleOp TopOp,
                       mlir::ModuleOp File) {
    for (mlir::Operation& Op : llvm::make_early_inc_range(*File.getBody())) {
      auto Sym = dyn_cast<mlir::SymbolOpInterface>(Op);
      if (Sym && TopOp.lookupSymbol(Sym.getName()))
        continue;
      convertToSourceLocations(C, &Op);
      Op.moveBefore(TopOp.getBody(), TopOp.getBody()->end());
    }
  }
}

void Context::InitModule(Symbol* MangledName) {
  llvm::StringRef Name = MangledName->getStringRef();
  std::unique_ptr<Module>& M = Modules[Name];
  if (!M)
    return RaiseError("module is not loaded (init_module)");
  if (M->IsInitialized)
    return Cont();

  mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(ModuleOp);
  auto Op = dyn_cast_or_null<mlir::ModuleOp>(TopOp.lookupSymbol(Name));
  if (!Op)
    return Cont();

  M->IsInitialized = true;
  // Init the module by calling op_eval on it.
  Value Args = {Op.getOperation()};
  Apply(SCHIR_BASE_VAR(op_eval), Args);
}


// - Load a module by its mangled name which may involve
//   loading from a file.
// - Load the module exports for dynamic name lookup.
void Context::LoadModule(Symbol* MangledName, bool IsFileLoaded) {
  schir::SourceLocation Loc = MangledName->getSourceLocation();
  llvm::StringRef Name = MangledName->getStringRef();
  setLoc(Loc);
  std::unique_ptr<Module>& M = Modules[Name];
  if (M) {
    // Idempotently register the names of the globals.
    // (For external modules)
    M->LoadNames();
    Cont(M.get());
    return;
  }

  // Lookup the Module in ModuleOp
  mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(ModuleOp);
  if (auto Op = dyn_cast_or_null<mlir::ModuleOp>(TopOp.lookupSymbol(Name))) {
    auto M = std::make_unique<Module>(*this);
    Module* MPtr = M.get();
    Modules[Name] = std::move(M);
    PushCont([](Context& C, ValueRefs Args) {
      Module* MPtr = cast<Module>(C.getCapture(0));
      auto Op = cast<mlir::Operation>(C.getCapture(1));
      C.LoadExports(MPtr, Op);
    }, CaptureList{MPtr, Op.getOperation()});
    return Cont();
  }

  // Load the module from a prebuilt module file or an sld file.
  schir::String* Filename = nullptr;
  {
    llvm::SmallString<64> FilenameBuffer;
    getModulePath(*this, Name, FilenameBuffer);
    FilenameBuffer += ".sld";
    Filename = CreateString(FilenameBuffer);
  }

  if (IsFileLoaded) {
    // The file was already loaded, but we still do not have a module.
    schir::String* ErrMsg = CreateString(Filename->getView(),
                              ": library was not defined");
    return RaiseError(ErrMsg, Value(Filename));
  }

  String* SourcePath = CreateString(FindIncludeFile(Filename->getView()));
  if (TryLoadPrebuiltModule(Name, SourcePath->getView()))
    return LoadModule(MangledName, /*IsFileLoaded=*/true);

  PushCont(
    [](schir::Context& C, schir::ValueRefs Args) {
      auto* MangledName = cast<Symbol>(C.getCapture(0));
      auto* SourcePath = cast<String>(C.getCapture(1));
      if (C.WritePrebuiltModule(MangledName->getStringRef(),
                                SourcePath->getView()))
        return;
      // Require the module this time.
      C.LoadModule(MangledName, /*IsFileLoaded=*/true);
    }, CaptureList{Value(MangledName), Value(SourcePath)});

  IncludeModuleFile(Loc, Filename, MangledName);
}

void Context::LoadExports(schir::Module* M, mlir::Operation* ModuleOp_) {
  auto ModuleOp = cast<mlir::ModuleOp>(ModuleOp_);

  PushCont([](Context& C, ValueRefs) {
    // Pass the Module along to the import stuff that called this.
    schir::Module* M = cast<schir::Module>(C.getCapture(0));
    C.Cont(M);
  }, CaptureList{M});

  auto& Ops = ModuleOp.getBody()->getOperations();
  for (mlir::Operation& TL : Ops) {
    if (auto IdOp = dyn_cast<ExportIdOp>(TL))
      registerModuleVar(*this, M, IdOp.getSymbolName(), IdOp.getId());
    // Load syntax objects including those that exported templates use.
    if (auto GS = dyn_cast<schir::GlobalSyntaxOp>(TL)) {
      PushCont([GS](Context& C, ValueRefs) {
        Value Args[] = {Value(&(*GS))};
        C.Apply(SCHIR_BASE_VAR(op_eval), Args);
      });
    }
  }

  // Load the imported libraries first.
  for (LoadModuleOp Load : ModuleOp.getOps<LoadModuleOp>()) {
    PushCont([](Context& C, ValueRefs) {
      C.LoadModule(cast<Symbol>(C.getCapture(0)));
    }, CaptureList{CreateSymbol(Load.getName())});
  }
  Cont();
}

// Allow the user to add cleanup routines to unload a module/library.
// TODO expose this via run-time function accessible in scheme land.
void Context::PushModuleCleanup(llvm::StringRef MangledName, Value Fn) {
  std::unique_ptr<Module>& M = Modules[MangledName];
  if (!M) {
    return RaiseError("module not loaded",
        Value(CreateString(MangledName)));
  }
  if (schir::Lambda* Lambda = dyn_cast<schir::Lambda>(Fn)) {
    M->PushCleanup(Lambda);
  } else {
    return RaiseError("expecting function", Fn);
  }
}

// IncludeModuleFile - Fulfill loading a module for `import`.
//                   - Create a temporary environment with
//                     the define-library syntax and library
//                     declarations already defined.
void Context::IncludeModuleFile(schir::SourceLocation Loc,
                                schir::String* Filename,
                                schir::Symbol* ModuleMangledName) {
  schir::Value Thunk = CreateLambda(
    [Loc](schir::Context& C, schir::ValueRefs Args) {
      C.PushCont([](schir::Context& C, schir::ValueRefs Args) {
        // Compile and evaluate each command in the file.
        C.OpGen->SetTopLevelHandler(SCHIR_BASE_VAR(op_eval));
        C.OpGen->VisitTopLevelSequence(Args[0]);
      });
      // Load and parse the file.
      schir::Value Parse = SCHIR_BASE_VAR(parse_source_file).get(C);
      schir::Value SourceVal = C.CreateSourceValue(Loc);
      schir::Value Filename = C.getCapture(0);
      std::array<schir::Value, 2> NewArgs = {SourceVal, Filename};
      C.Apply(Parse, NewArgs);
    }, CaptureList{Filename});

  // Make a new environment with `define-library`
  // and related syntax preloaded.
  schir::Module* Base = Modules[SCHIR_BASE_LIB_STR].get();
  // The ModuleMangledName becomes the name of the module that
  // is generated from the top level of the file.
  Symbol* MetaModuleName = CreateSymbol(
      ModuleMangledName->getStringRef().str() + "__module_file",
      ModuleMangledName->getSourceLocation());
  auto Env = std::make_unique<schir::Environment>(*this, MetaModuleName);
  for (llvm::StringRef Name : {"define-library",
                               "export",
                               "begin",
                               "include",
                               "include-ci",
                               "include-library-declarations",
                               "cond-expand"}) {
    String* Id = CreateIdTableEntry(Name);
    EnvEntry Entry = Base->Lookup(*this, Id);
    if (Entry.MangledName != nullptr)
      Env->ImportValue(Id, Entry.MangledName);
  }

  PushCont([](schir::Context& C, ValueRefs) {
    // Delete the meta module file module.
    schir::Symbol* MetaModuleName = cast<schir::Symbol>(C.getCapture(0));
    mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(C.ModuleOp);
    mlir::Operation* Op = TopOp.lookupSymbol(MetaModuleName->getStringRef());
    if (Op)
      Op->erase();

    C.Cont();
  }, CaptureList{MetaModuleName});
  WithEnv(std::move(Env), Thunk);
}

bool Context::TryLoadPrebuiltModule(llvm::StringRef MangledName,
                                    llvm::StringRef SourcePath) {
  llvm::StringRef PrebuildModulePath = getPrebuildModulePath(*this);
  if (PrebuildModulePath.empty())
    return false;
  auto SandboxScope = llvm::sys::sandbox::scopedDisable();
  llvm::SmallString<128> Filename;
  getPrebuiltModuleFilename(PrebuildModulePath, MangledName, Filename);
  llvm::sys::fs::file_status Status;
  if (llvm::sys::fs::status(Filename, Status))
    return false;

  mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(this->ModuleOp);
  mlir::OwningOpRef<mlir::ModuleOp> File
    = readModuleFile(TopOp->getContext(), Filename);
  if (!File)
    return false;
  auto Lib = dyn_cast_or_null<mlir::ModuleOp>(File->lookupSymbol(MangledName));
  if (!Lib ||
      !isPrebuiltFresh(Lib, Status.getLastModificationTime(), SourcePath))
    return false;

  mergeModuleFile(*this, TopOp, *File);
  return true;
}

bool Context::WritePrebuiltModule(llvm::StringRef MangledName,
                                  llvm::StringRef SourcePath) {
  llvm::StringRef PrebuildModulePath = getPrebuildModulePath(*this);
  if (PrebuildModulePath.empty() ||
      !SCHIR_BASE_VAR(prebuild_module_writable).get(*this).isTrue())
    return false;
  mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(this->ModuleOp);
  auto Lib = dyn_cast_or_null<mlir::ModuleOp>(TopOp.lookupSymbol(MangledName));
  if (!Lib)
    return false;
  auto SandboxScope = llvm::sys::sandbox::scopedDisable();

  // Record the sources of the library and of the libraries it loads.
  mlir::Builder Builder(Lib.getContext());
  llvm::SetVector<mlir::Attribute> Sources;
  if (!SourcePath.empty())
    Sources.insert(Builder.getStringAttr(SourcePath));
  for (LoadModuleOp Load : Lib.getOps<LoadModuleOp>()) {
    auto Dep = dyn_cast_or_null<mlir::ModuleOp>(
        TopOp.lookupSymbol(Load.getName()));
    if (!Dep)
      continue;
    if (auto DepSources = Dep->getAttrOfType<mlir::ArrayAttr>(SourcesAttrName))
      Sources.insert(DepSources.begin(), DepSources.end());
  }
  Lib->setAttr(SourcesAttrName, Builder.getArrayAttr(Sources.getArrayRef()));

  llvm::SmallString<128> Filename;
  getPrebuiltModuleFilename(PrebuildModulePath, MangledName, Filename);
  if (std::error_code EC
        = llvm::sys::fs::create_directories(PrebuildModulePath)) {
    RaiseError(CreateString(PrebuildModulePath, ": ", EC.message()), {});
    return true;
  }

  // Write a top level module that contains only the library.
  mlir::OwningOpRef<mlir::ModuleOp> File = mlir::ModuleOp::create(Lib.getLoc());
  File->push_back(Lib.clone());
  convertToFileLocations(*this, *File);
  llvm::Error Err = llvm::writeToOutput(Filename,
      [&](llvm::raw_ostream& OS) -> llvm::Error {
    if (mlir::failed(mlir::writeBytecodeToFile(*File, OS)))
      return llvm::createStringError("failed to write bytecode");
    return llvm::Error::success();
  });
  if (Err) {
    std::string Message = llvm::toString(std::move(Err));
    RaiseError(CreateString(Filename, ": ", Message), {});
    return true;
  }
  return false;
}

bool Context::LoadModuleFile(llvm::StringRef Filename) {
  auto SandboxScope = llvm::sys::sandbox::scopedDisable();
  mlir::ModuleOp TopOp = cast<mlir::ModuleOp>(this->ModuleOp);
  mlir::OwningOpRef<mlir::ModuleOp> File
    = readModuleFile(TopOp->getContext(), Filename);
  if (!File)
    return true;
  mergeModuleFile(*this, TopOp, *File);
  return false;
}

std::string Context::FindIncludeFile(llvm::StringRef Filename) {
  if (LookupIncludeFileFn) {
    std::string Path = LookupIncludeFileFn(Filename);
    return Path.empty() ? Path : normalizePath(Path);
  }

  schir::Value IncludePaths = SCHIR_BASE_VAR(include_paths).get(*this);
  for (schir::Value Path : IncludePaths) {
    llvm::SmallString<128> FullPath(Path.getStringRef());
    if (FullPath.empty())
      continue;
    llvm::sys::path::append(FullPath, Filename);
    std::string Result = normalizePath(FullPath);
    if (llvm::sys::fs::exists(Result))
      return Result;
  }
  return std::string();
}

void Context::AddKnownAddress(llvm::StringRef MangledName, schir::Value Value) {
  assert(!MangledName.empty() && "expecting valid mangled name");
  String* Name = CreateIdTableEntry(MangledName);
  KnownAddresses[Name] = Value;
}

Value Context::GetKnownValue(llvm::StringRef MangledName) {
  String* Name = CreateIdTableEntry(MangledName);
  // Could we possibly use dlsym or something here
  // for actual external values?
  schir::Value Result = KnownAddresses.lookup(Name);
  return Result;
}

void schir::registerModuleVar(schir::Context& C,
                              schir::Module* M,
                              llvm::StringRef VarSymbol,
                              llvm::StringRef VarId) {
  String* Id = C.CreateIdTableEntry(VarId);
  String* MangledName = C.CreateIdTableEntry(VarSymbol);
  M->Insert(Id, MangledName);
}

void schir::initModuleNames(schir::Context& C, llvm::StringRef ModuleMangledName,
                            ModuleInitListTy InitList) {
  Module* M = C.Modules[ModuleMangledName].get();
  assert(M && "module must be registered");
  schir::Mangler Mangler;
  for (ModuleInitListPairTy const& X : InitList) {
    Value Val = X.second;
    llvm::StringRef Id = X.first;
    std::string MangledName = Mangler.mangleVariable(ModuleMangledName, Id);
    if (MangledName.empty())
      return C.RaiseError(Mangler.getError());
    registerModuleVar(C, M, MangledName, Id);
    // Track valid values by their mangled names
    if (Val)
      C.AddKnownAddress(MangledName, Val);
  }
}

bool Context::CheckKind(ValueKind VK, Value V) {
  if (V.getKind() == VK) return false;
  String* S = CreateString(llvm::StringRef("invalid type "),
                           getKindName(V.getKind()),
                           llvm::StringRef(", expecting "),
                           getKindName(VK));
  RaiseError(S, V);
  return true;
}
bool Context::CheckNumber(Value V) {
  if (V.isNumber()) return false;
  RaiseError("expecting number: {}", V);
  return true;
}

void Context::SetErrorHandler(Value Handler) {
  assert((isa<Empty>(ExceptionHandlers) ||
          isa<Empty>(ExceptionHandlers.cdr())) &&
    "error handler may only be set at the bottom of the handler stack");

  ExceptionHandlers = Handler;
}

void Context::WithExceptionHandlers(Value NewHandlers, Value Thunk) {
  Value PrevHandlers = ExceptionHandlers;
  Value Before = CreateLambda([this](Context& C, ValueRefs) {
    Value NewHandlers = C.getCapture(0);
    this->ExceptionHandlers = NewHandlers;
    C.Cont();
  }, {NewHandlers});
  Value After = CreateLambda([this](Context& C, ValueRefs) {
    Value PrevHandlers = C.getCapture(0);
    this->ExceptionHandlers = PrevHandlers;
    C.Cont();
  }, {PrevHandlers});
  DynamicWind(Before, Thunk, After);
}

void Context::WithExceptionHandler(Value Handler, Value Thunk) {
  Value NewHandlers = CreatePair(Handler, ExceptionHandlers);
  WithExceptionHandlers(NewHandlers, Thunk);
}

void Context::Raise(Value Obj) {
  ClearContinuation();
  if (isa<Empty>(ExceptionHandlers)) {
    ClearStack();
    return UnwindToBottom();
  }
  if (!isa<Pair>(ExceptionHandlers)) {
    if (isa<schir::Error>(Obj)) {
      Value BottomHandler = ExceptionHandlers;
      PushCont([](Context& C, ValueRefs) {
        C.Apply(C.getCapture(0), C.getCapture(1));
      }, CaptureList{BottomHandler, Obj});
      return UnwindToBottom();
    } else {
      std::string Msg;
      llvm::raw_string_ostream Stream(Msg);
      write(Stream << "uncaught exception: ", Obj);
      return RaiseError(Msg, Obj);
    }
  }
  Pair* P = cast<Pair>(ExceptionHandlers);
  Value Handler = P->Car;
  Value PrevHandlers = P->Cdr;
  WithExceptionHandlers(PrevHandlers,
                        CreateLambda([](Context& C, ValueRefs) {
    Value Handler = C.getCapture(0);
    Value Obj = C.getCapture(1);
    C.PushCont([](Context& C, ValueRefs Args) {
      if (Args.size() != 1)
        C.RaiseError("exception handler expecting single argument");
      else
        C.Raise(Args[0]);
    });
    C.Apply(Handler, Obj);
  }, {Handler, Obj}));
}

void Context::RaiseContinuable(Value Obj) {
  // Defer to Raise when only the bottom error handler remains.
  if (!isa<Pair>(ExceptionHandlers))
    return Raise(Obj);
  Pair* P = cast<Pair>(ExceptionHandlers);
  // Call the handler with the outer handlers installed and return its result.
  WithExceptionHandlers(P->Cdr, CreateLambda([](Context& C, ValueRefs) {
    C.Apply(C.getCapture(0), C.getCapture(1));
  }, {P->Car, Obj}));
}

void Context::RaiseError(SourceLocation Loc, String* Msg,
                         llvm::ArrayRef<Value> IrrArgs) {
  Value IrrList = Empty();
  for (Value Irr : llvm::reverse(IrrArgs))
    IrrList = CreatePair(Irr, IrrList);
  Value Error = CreateError(Loc, Msg, IrrList);
  Raise(Error);
}

Error* Context::CreateError(Value Msg, llvm::ArrayRef<Value> IrrArgs) {
  SourceLocation Loc;
  Value IrrList = Empty();
  for (Value Irr : llvm::reverse(IrrArgs)) {
    IrrList = CreatePair(Irr, IrrList);
    if (!Loc.isValid())
      Loc = Irr.getSourceLocation();
  }

  return CreateError(Loc, Msg, IrrList);
}

FullSourceLocation Context::getFullSourceLocation(SourceLocation Loc) const {
  if (SourceManager && Loc.isValid())
    return SourceManager->getFullSourceLocation(Loc);
  return {};
}

// ManagedObjectWind - Manage the lifetime of a C++ object within a dynamic
// extent via a provided type-erased desctructor.
void Context::ManagedObjectWind(void* Ptr, DestructorTy Destructor,
                       Value Before, Value Thunk, Value After) {
  // Sentinel is referenced by each lambda
  // to share the state of the object's lifetime.
  // This is checked everytime we enter the dynamic extent.
  Value Sentinel = CreateVector(std::initializer_list<Value>{
      /*IsAlive=*/Bool{true}, /*IsError=*/Bool{false}});

  Value Destroy = CreateLambda([Ptr, Destructor](Context& C, ValueRefs Args) {
    Vector* Sentinel = dyn_cast<Vector>(C.getCapture(0));
    if (!Sentinel || !Sentinel->get(0)) {
      // We could only get here if the user saved an escape proc
      // in the After thunk.
      return C.RaiseError("managed object is already destroyed");
    }

    // Clear the sentinel value and delete the managed object.
    Sentinel->get(0) = Value();
    Destructor(Ptr);
    // Forward the return args from Thunk.
    C.Cont(Args);
  }, CaptureList{Sentinel});

  Value SafeBefore = CreateLambda([](Context& C, ValueRefs) {
    Vector* Sentinel = cast<Vector>(C.getCapture(0));
    Value Before = C.getCapture(1);
    // Check that the object is still alive.
    if (!Sentinel->get(0)) {
      C.RaiseError("unable to enter extent when managed object is destroyed");
      return;
    }
    C.Apply(Before, {});
  }, CaptureList{Sentinel, Before});

  Value SafeAfter = CreateLambda([](Context& C, ValueRefs) {
    Vector* Sentinel = cast<Vector>(C.getCapture(0));
    Value After = C.getCapture(1);
    Value Destroy = C.getCapture(2);
    // Destroy the object when an error leaves the extent.
    if (Sentinel->get(1) == Bool{true})
      C.PushCont(Destroy);
    C.Apply(After, {});
  }, CaptureList{Sentinel, After, Destroy});

  Value ErrorThunk = CreateLambda([](Context& C, ValueRefs) {
    Value SafeBefore = C.getCapture(0);
    Value Thunk = C.getCapture(1);
    Value SafeAfter = C.getCapture(2);
    C.DynamicWind(SafeBefore, Thunk, SafeAfter);
  }, CaptureList{SafeBefore, Thunk, SafeAfter});

  Value ErrorHandler = CreateLambda([](Context& C, ValueRefs Args) {
    // Mark the error and continue raising it.
    Vector* Sentinel = cast<Vector>(C.getCapture(0));
    Sentinel->get(1) = Bool{true};
    // Clear the mark if an outer handler resumes.
    C.PushCont([](Context& C, ValueRefs Args) {
      cast<Vector>(C.getCapture(0))->get(1) = Bool{false};
      C.Cont(Args);
    }, CaptureList{Sentinel});
    C.RaiseContinuable(Args.front());
  }, CaptureList{Sentinel});

  // Destroy the object upon continuing.
  PushCont(Destroy);
  WithExceptionHandler(ErrorHandler, ErrorThunk);
}

namespace {
class LibraryEnv {
  // EnvPtr is meant to just keep the
  // object alive for the user when needed.
  std::unique_ptr<schir::Environment> EnvPtr;
  schir::Environment* Env;

public:
  LibraryEnv(std::unique_ptr<Environment> EP,
             schir::Environment* E)
    : EnvPtr(std::move(EP)),
      Env(E)
  { }

  static void Wind(schir::Context& Context,
                   std::unique_ptr<schir::Environment> EnvPtr,
                   schir::Environment* Env,
                   Value Thunk) {
    auto Ptr = std::make_unique<LibraryEnv>(std::move(EnvPtr), Env);
    schir::OpGen* OpGen = Ptr->Env->getOpGen();

    Value PrevEnv = Context.getEnvironment();
    schir::OpGen* PrevOpGen = Context.OpGen;

    // Capture Env via scheme lambda so its references are checked
    // during garbage collection.
    Value Before = Context.CreateLambda([OpGen](schir::Context& C,
                                                ValueRefs) {
      Value Env = C.getCapture(0);
      C.setEnvironment(Env);
      C.OpGen = OpGen;
      C.Cont();
    }, CaptureList{Value((Ptr->Env))});

    // Since we don't own PrevEnv do not capture it in scheme land.
    Value After = Context.CreateLambda(
      [PrevOpGen, PrevEnv](schir::Context& C, ValueRefs) {
        C.setEnvironment(PrevEnv);
        C.OpGen = PrevOpGen;
        C.Cont();
      }, {});

    Context.DynamicWind(std::move(Ptr), Before, Thunk, After);
  }
};
} // namespace

void Context::WithEnv(std::unique_ptr<schir::Environment> EnvPtr,
                      schir::Environment* Env, Value Thunk) {
  LibraryEnv::Wind(*this, std::move(EnvPtr), Env, Thunk);
}

// RunSync - Call a function and run the continuation loop
//           synchronously breaking once the function or any
//           called escape procedure is complete.
//           This is used for *nested* calls in C++ when finishing
//           the operation on the current C++ call stack is needed.
Value Context::RunSync(Value Callee, ValueRefs Args) {
  Value CatchHandler = CreateLambda(
    [](schir::Context& C, ValueRefs Args) {
      C.Yield(Args);
    });
  Value PrevHandlers = ExceptionHandlers;
  Value PrevBottomDW = BottomDW;
  ExceptionHandlers = CatchHandler;
  BottomDW = CurDW;
  PushBreak();
  Apply(Callee, Args);
  Resume();
  ExceptionHandlers = PrevHandlers;
  BottomDW = PrevBottomDW;
  return getCurrentResult();
}

namespace {
class LiteralRebuilder : public ValueVisitor<LiteralRebuilder, Value> {
  friend class ValueVisitor<LiteralRebuilder, Value>;
  schir::Context& Context;
  Value Env;

public:
  LiteralRebuilder(schir::Context& C, Value Env = nullptr)
    : Context(C),
      Env(Env)
  { }

private:
  Value VisitValue(Value V) {
    return V;
  }

  Value VisitSymbol(Symbol* S) {
    if (Env)
      return Context.CreateSyntaxClosure(S->getSourceLocation(), S, Env);
    else
      return S;
  }

  Value VisitSyntaxClosure(SyntaxClosure* SC) {
    // Do not directly nest syntax closures.
    if (Env)
      return SC;

    // Unwrap the SyntaxClosure.
    return Visit(SC->Node);
  }

  Value VisitPair(Pair* P) {
    Value Car = Visit(P->Car);
    Value Cdr = Visit(P->Cdr);
    if (Car == P->Car && Cdr == P->Cdr)
      return P;
    return Context.CreatePair(Car, Cdr, P);
  }

  Value VisitVector(Vector* V) {
    bool NeedsRebuild = false;
    llvm::SmallVector<Value, 16> TempVec{};
    for (Value X : V->getElements()) {
      Value X2 = Visit(X);
      if (X2 != X) NeedsRebuild = true;
      TempVec.push_back(Visit(X));
    }
    if (!NeedsRebuild) return V;

    return Context.CreateVector(TempVec);
  }
};
} // namespace

// Rebuild the parts of a literal if it contains
// an unexpanded SyntaxClosure.
// Otherwise, it is idempotent.
Value Context::RebuildLiteral(Value V, Value Env) {
  LiteralRebuilder Rebuilder(*this, Env);
  return Rebuilder.Visit(V);
}

// ContextLocal

void ContextLocal::set(schir::Context& C, schir::Value Value) {
  schir::Binding* Binding = getBinding(C);
  Binding->setValue(Value);
}

// Return the value pointed to by Binding or nullptr.
schir::Value ContextLocal::get(schir::Context& C) {
  return getBinding(C)->getValue();
}

schir::Binding* ContextLocal::getBinding(schir::Context& C) {
  schir::Value& Result = C.LookupTable[key()];
  auto* Binding = dyn_cast_or_null<schir::Binding>(Result);
  if (!Binding) {
    Value Name = GetSystemSymbolName(C);
    schir::Value Undef = Name ? schir::Undefined(Name) : schir::Undefined();
    Binding = C.CreateBinding(Undef);
    Result = Binding;
  }
  return Binding;
}

schir::Value ContextLocal::GetSystemSymbolName(schir::Context& C) {
#if SCHIR_HAS_DLADDR
  Dl_info Info;
  if (dladdr(this, &Info)) {
    Symbol* S = C.CreateSymbol(llvm::StringRef(Info.dli_sname));
    return S;
  }
#endif

  return Value();
}

// Module

Module::~Module() {
  // Call cleanups pushed within the module
  // when the module is unloading.
  if (Cleanup) {
    Context.ApplyThunk(Cleanup);
  }
}

// Push a cleanup function to be called when the
// module is unloaded/destroyed.
void Module::PushCleanup(schir::Lambda* Fn) {
  if (!Cleanup) {
    Cleanup = Fn;
    return;
  }
  Cleanup = Context.CreateLambda([](schir::Context& C, ValueRefs) {
    schir::Lambda* Next = cast<Lambda>(C.getCapture(0));
    schir::Lambda* Fn   = cast<Lambda>(C.getCapture(1));
    C.PushCont(Value(Next));
    C.ApplyThunk(Fn);
  }, CaptureList{Cleanup, Fn});
}

// Create Functions

template <typename Allocator, typename ...StringRefs>
static String* CreateStringHelper(Allocator& Alloc, StringRefs ...S) {
  std::array<unsigned, sizeof...(S)> Sizes{static_cast<unsigned>(S.size())...};
  unsigned TotalLen = 0;
  for (unsigned Size : Sizes) {
    TotalLen += Size;
  }

  unsigned MemSize = String::sizeToAlloc(TotalLen);
  void* Mem = Alloc.BigAllocate(MemSize, alignof(String));

  return new (Mem) String(TotalLen, S...);
}

String* Context::CreateString(unsigned Length, char InitChar) {
  unsigned MemSize = String::sizeToAlloc(Length);
  void* Mem = BigAllocate(MemSize, alignof(String));
  return new (Mem) String(Length, InitChar);
}

String* Context::CreateString(llvm::StringRef S) {
  return CreateStringHelper(getAllocator(), S);
}

String* Context::CreateString(llvm::StringRef S1, StringRef S2) {
  return CreateStringHelper(getAllocator(), S1, S2);
}

String* Context::CreateString(llvm::StringRef S1,
                           llvm::StringRef S2,
                           llvm::StringRef S3) {
  return CreateStringHelper(getAllocator(), S1, S2, S3);
}

String* Context::CreateString(llvm::StringRef S1,
                           llvm::StringRef S2,
                           llvm::StringRef S3,
                           llvm::StringRef S4) {
  return CreateStringHelper(getAllocator(), S1, S2, S3, S4);
}

Value Context::CreateList(llvm::ArrayRef<Value> Vs) {
  // Returns a *newly allocated* list of its arguments.
  schir::Value List = CreateEmpty();
  for (auto Itr = Vs.rbegin(); Itr != Vs.rend(); ++Itr) {
    List = CreatePair(*Itr, List);
  }
  return List;
}

Float* Context::CreateFloat(llvm::APFloat Val) {
  return new (getAllocator()) Float(Val);
}

Vector* Context::CreateVector(unsigned N, Value Default) {
  return new (getAllocator(), N) Vector(Default, N);
}

Vector* Context::CreateVector(ArrayRef<Value> Xs) {
  return new (getAllocator(), Xs) Vector(Xs);
}

Record* Context::CreateRecord(Symbol* Type, ArrayRef<Value> Fields) {
  return new (getAllocator(), Fields) Record(Type, Fields);
}

ByteVector* Context::CreateByteVector(ArrayRef<Value> Xs) {
  // Convert the Values to bytes.
  // Invalid inputs will be set to zero.
  schir::String* String = CreateString(Xs.size(), '\0');
  ByteVector* BV =  new (*this) ByteVector(String);
  llvm::MutableArrayRef<char> Data = String->getMutableView();
  for (unsigned I = 0; I < Xs.size(); ++I) {
    if (isa<schir::Int>(Xs[I])) {
      auto Byte = cast<schir::Int>(Xs[I]);
      Data[I] = int32_t(Byte);
    }
  }
  return BV;
}

EnvFrame* Context::CreateEnvFrame(unsigned N, bool IsLambdaScope,
                                  Value Parent) {
  unsigned MemSize = EnvFrame::sizeToAlloc(N);
  void* Mem = Allocate(MemSize, alignof(EnvFrame));
  return new (Mem) EnvFrame(N, IsLambdaScope, Parent);
}

EnvFrame* Context::CreateEnvFrame(llvm::ArrayRef<Value> Ids, bool IsLambdaScope,
                                  Value Parent) {
  EnvFrame* E = CreateEnvFrame(Ids.size(), IsLambdaScope, Parent);
  auto Bindings = E->getBindings();
  for (unsigned i = 0; i < Bindings.size(); i++)
    Bindings[i] = CreateBinding(Ids[i], CreateUndefined());
  return E;
}

// Create syntax with Symbols rebuilt as SyntaxClosures.
Value Context::CreateSyntaxClosure(SourceLocation Loc, Value Node,
                                                       Value Env) {
  // Substitute all nested symbols with a SyntaxClosure;
  Value Rebuilt = RebuildLiteral(Node, Env);
  // Prevent directly nesting syntax closures.
  if (isa<SyntaxClosure>(Rebuilt))
    return Rebuilt;

  // Wrap in a SyntaxClosure to keep the Loc available.
  return new (*this) SyntaxClosure(Loc, Env, Rebuilt);
}

SyntaxClosure* Context::CreateSyntaxClosure(SourceLocation Loc, Symbol* S,
                                            Value Env) {
  return new (*this) SyntaxClosure(Loc, Env, Value(S));
}

SyntaxClosure* Context::RecloseIdentifier(SourceLocation Loc,
                                          SyntaxClosure* Id, Value Env) {
  assert(isIdentifier(Id->Node) && "expecting a closed identifier");
  return new (*this) SyntaxClosure(Loc, Env, Value(Id));
}

// Unwrap any SyntaxClosure that is not an Identifier.
// (We only keep these around for the SourceLocation.)
Value Context::UnwrapSyntaxClosure(Value V) {
  if (auto* SC = dyn_cast<SyntaxClosure>(V);
      SC && !isIdentifier(SC->Node))
    return SC->Node;
  return V;
}

EnvEntry Context::GetSyntax(EnvEntry Entry) {
  schir::Value V = Entry.Value;
  if (!V)
    return EnvEntry();
  if (auto* B = dyn_cast<Binding>(V)) {
    V = B->getValue();
    // Unwrap any ExternName to see if it is a syntax.
    if (auto* ExternName = dyn_cast<schir::ExternName>(V)) {
      V = GetKnownValue(ExternName->getView());
      if (!V)
        return EnvEntry();
    }
  }

  if (isa<Syntax, BuiltinSyntax>(V))
    return schir::EnvEntry{V, Entry.MangledName};
  else
    return schir::EnvEntry();
}

schir::Value Context::ParseLiteral(llvm::StringRef Expr) {
  schir::Lexer Lexer(Expr);
  schir::Parser Parser(Lexer, *this);
  Parser.PrimeToken();
  schir::ValueResult ValueResult = Parser.ParseTopLevelExpr();
  return ValueResult.isUsable() ? ValueResult.get() :
                                  Value(Undefined());
}

void schir::format(llvm::raw_ostream &OS, llvm::StringRef Fmt,
                   llvm::ArrayRef<Value> Values, bool Validate) {
  auto const Replacements
    = llvm::formatv_object_base::parseFormatString(Fmt, Values.size(),
                                                   Validate);
  for (llvm::ReplacementItem const& R : Replacements) {
    if (R.Type == llvm::ReplacementType::Literal) {
      OS << R.Spec;
      continue;
    }
    if (R.Index >= Values.size()) {
      OS << R.Spec;
      continue;
    }

    schir::Value Item = Values[R.Index];
    auto ValueFormatter = [Item](llvm::raw_ostream& OS,
                                 llvm::StringRef /*Style*/) {
      write(OS, Item);
    };

    llvm::FmtAlign Align(ValueFormatter, R.Where, R.Width, R.Pad);
    Align.format(OS, R.Options);
  }
}

String* Context::CreateFormatted(llvm::StringRef Fmt,
                                 llvm::ArrayRef<Value> Values) {
  std::string WorkingStr;
  llvm::raw_string_ostream OS(WorkingStr);
  schir::format(OS, Fmt, Values);
  return CreateString(llvm::StringRef(WorkingStr));
}
String* Context::CreateFormatted(llvm::StringRef Fmt, Value List) {
  llvm::SmallVector<Value, 8> Values(List.begin(), List.end());
  return CreateFormatted(Fmt, Values);
}

Environment* Context::GetTopLevelEnvironment(Value Env) {
  if (!Env)
    Env = CurrentEnv;
  return dyn_cast<Environment>(Env);
}

Environment* Context::GetRootEnvironment(Value Env) {
  if (!Env)
    Env = CurrentEnv;
  while (auto* EF = dyn_cast<EnvFrame>(Env))
    Env = EF->getParent();
  return dyn_cast<Environment>(Env);
}

Environment* Context::GetInteractionEnvironment() {
  Environment* Env = GetRootEnvironment();
  return Env ? Env : DefaultEnv.get();
}

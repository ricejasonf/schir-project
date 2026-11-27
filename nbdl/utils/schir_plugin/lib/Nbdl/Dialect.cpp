// Copyright Jason Rice 2025
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Include all of the generated header/source files for the nbdl mlir dialect.
// 
#include <nbdl_spec/NbdlDialect.h>
#include <mlir/IR/DialectImplementation.h>
#include <mlir/IR/OpImplementation.h>
#include <mlir/Transforms/InliningUtils.h>
#include <llvm/ADT/TypeSwitch.h>

// Include generated source files.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"

#include "nbdl_spec/NbdlDialect.cpp.inc"
#include "nbdl_spec/NbdlInterfaces.cpp.inc"

#define GET_TYPEDEF_CLASSES
#include "nbdl_spec/NbdlTypes.cpp.inc"
#define GET_ATTRDEF_CLASSES
#include "nbdl_spec/NbdlAttrs.cpp.inc"
#define GET_OP_CLASSES
#include "nbdl_spec/NbdlOps.cpp.inc"

namespace {
struct NbdlInlinerInterface : mlir::DialectInlinerInterface {
  using DialectInlinerInterface::DialectInlinerInterface;

  bool isLegalToInline(mlir::Operation* Op, mlir::Region*, bool,
                       mlir::IRMapping&) const final {
    return llvm::isa<nbdl_spec::TuplePackOp, nbdl_spec::TupleExtractOp>(Op);
  }
};
} // namespace

void nbdl_spec::NbdlDialect::initialize() {
  addTypes<
#define GET_TYPEDEF_LIST
#include "nbdl_spec/NbdlTypes.cpp.inc"
    >();
  addAttributes<
#define GET_ATTRDEF_LIST
#include "nbdl_spec/NbdlAttrs.cpp.inc"
      >();
  addOperations<
#define GET_OP_LIST
#include "nbdl_spec/NbdlOps.cpp.inc"
      >();
  addInterfaces<NbdlInlinerInterface>();
}
#pragma clang diagnostic pop

// Sort and unique the alternatives of a store. (not stable)
static llvm::ArrayRef<mlir::TypeAttr>
sortStoreAlts(llvm::SmallVectorImpl<mlir::TypeAttr>& TypeAttrs) {
  llvm::sort(TypeAttrs, [](auto const& A, auto const& B) {
      void const* AT = A.getValue().getTypeID().getAsOpaquePointer();
      void const* BT = B.getValue().getTypeID().getAsOpaquePointer();
      return AT < BT;
    });
  return llvm::ArrayRef(TypeAttrs.begin(), llvm::unique(TypeAttrs));
}

nbdl_spec::StoreType
nbdl_spec::StoreType::get(mlir::MLIRContext* Ctx,
                          llvm::ArrayRef<mlir::TypeAttr> TypeAttrsRef) {
  llvm::SmallVector<mlir::TypeAttr, 8> TypeAttrs(TypeAttrsRef);
  return Base::get(Ctx, sortStoreAlts(TypeAttrs));
}

nbdl_spec::StoreType nbdl_spec::StoreType::getChecked(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    mlir::MLIRContext* Ctx, llvm::ArrayRef<mlir::TypeAttr> TypeAttrsRef) {
  llvm::SmallVector<mlir::TypeAttr, 8> TypeAttrs(TypeAttrsRef);
  return Base::getChecked(EmitError, Ctx, sortStoreAlts(TypeAttrs));
}

void nbdl_spec::ScopeOp::build(::mlir::OpBuilder&,
                              ::mlir::OperationState& odsState,
                              std::unique_ptr<::mlir::Region>&& body) {
  odsState.addRegion(std::move(body));
}

mlir::Value nbdl_spec::lookThroughLoopArgs(mlir::Value V) {
  while (auto Arg = llvm::dyn_cast<mlir::BlockArgument>(V)) {
    auto Loop = llvm::dyn_cast_or_null<LoopOp>(Arg.getOwner()->getParentOp());
    if (!Loop)
      break;
    V = Loop.getInits()[Arg.getArgNumber()];
  }
  return V;
}

nbdl_spec::FuncNameOp nbdl_spec::getFuncName(mlir::Value V) {
  V = lookThroughLoopArgs(V);
  if (auto Op = V.getDefiningOp<nbdl_spec::LiftStoreOp>())
    V = lookThroughLoopArgs(Op.getValue());
  return V.getDefiningOp<nbdl_spec::FuncNameOp>();
}

nbdl_spec::DefineStructOp nbdl_spec::lookupStruct(mlir::Operation* From,
                                                   StructType T) {
  auto M = From->getParentOfType<mlir::ModuleOp>();
  if (!M)
    return nullptr;
  return M.lookupSymbol<DefineStructOp>(T.getName());
}

nbdl_spec::StructLike nbdl_spec::lookupStructLike(mlir::Operation* From,
                                                  StructType T) {
  auto M = From->getParentOfType<mlir::ModuleOp>();
  if (!M)
    return nullptr;
  return M.lookupSymbol<StructLike>(T.getName());
}

// Parse !nbdl.struct<@S> or !nbdl.struct<@S, cpp>.
mlir::Type nbdl_spec::StructType::parse(mlir::AsmParser& Parser) {
  mlir::FlatSymbolRefAttr Name;
  if (Parser.parseLess() || Parser.parseAttribute(Name))
    return {};
  bool Cpp = mlir::succeeded(Parser.parseOptionalComma());
  if ((Cpp && Parser.parseKeyword("cpp")) || Parser.parseGreater())
    return {};
  return get(Parser.getContext(), Name, Cpp);
}

void nbdl_spec::StructType::print(mlir::AsmPrinter& Printer) const {
  Printer << '<';
  Printer.printAttribute(getName());
  if (getCpp())
    Printer << ", cpp";
  Printer << '>';
}

std::string nbdl_spec::getDefinedStructCppTypename(mlir::Operation* From,
                                                   StructType T) {
  if (!T.getCpp())
    return {};
  StructLike Def = lookupStructLike(From, T);
  if (!Def || Def.isForwardDeclared())
    return {};
  return T.getName().getValue().str();
}

nbdl_spec::StructType nbdl_spec::findLowerableStruct(mlir::Type T) {
  StructType Result;
  T.walk([&](StructType StructT) {
    if (StructT.getCpp())
      return mlir::WalkResult::advance();
    Result = StructT;
    return mlir::WalkResult::interrupt();
  });
  return Result;
}

mlir::Value nbdl_spec::DefineStructOp::lookupMember(llvm::StringRef Name) {
  if (isExternal())
    return nullptr;
  auto Cont = llvm::dyn_cast<ContOp>(getBody().front().getTerminator());
  if (!Cont)
    return nullptr;
  mlir::Value Store = Cont.getArg();
  while (auto SC = Store.getDefiningOp<StoreComposeOp>()) {
    mlir::Value Key = SC.getKey();
    if (auto MN = Key ? Key.getDefiningOp<MemberNameOp>() : MemberNameOp())
      if (MN.getName() == Name)
        return SC.getLhs();
    Store = SC.getRhs();
  }
  return nullptr;
}

llvm::SmallVector<std::pair<llvm::StringRef, mlir::Value>, 4>
nbdl_spec::DefineStructOp::getMembers() {
  llvm::SmallVector<std::pair<llvm::StringRef, mlir::Value>, 4> Members;
  if (isExternal())
    return Members;
  auto Cont = llvm::dyn_cast<ContOp>(getBody().front().getTerminator());
  if (!Cont)
    return Members;
  mlir::Value Store = Cont.getArg();
  while (auto SC = Store.getDefiningOp<StoreComposeOp>()) {
    mlir::Value Key = SC.getKey();
    if (auto MN = Key ? Key.getDefiningOp<MemberNameOp>() : MemberNameOp())
      Members.emplace_back(MN.getName(), SC.getLhs());
    Store = SC.getRhs();
  }
  // Order the members by definition.
  std::reverse(Members.begin(), Members.end());
  return Members;
}

// Return true if T is unresolved or contains a struct in Visiting
// or an incomplete struct.
static bool isIncompleteType(
    mlir::Operation* From, mlir::Type T,
    llvm::SmallPtrSetImpl<mlir::Operation*>& Visiting);

// Find the first incomplete member of Def treating each struct
// in Visiting as incomplete.
static std::optional<llvm::StringRef> findIncompleteMember(
    nbdl_spec::DefineStructOp Def,
    llvm::SmallPtrSetImpl<mlir::Operation*>& Visiting) {
  if (Def.isExternal())
    return std::nullopt;
  auto Cont = llvm::dyn_cast<nbdl_spec::ContOp>(
      Def.getBody().front().getTerminator());
  if (!Cont)
    return std::nullopt;
  // Get each composed value with its member name (if it has one) or the
  // value of a struct that is not composed (ie a strong alias.)
  llvm::SmallVector<std::pair<llvm::StringRef, mlir::Value>, 4> Members;
  mlir::Value Store = Cont.getArg();
  while (auto SC = Store.getDefiningOp<nbdl_spec::StoreComposeOp>()) {
    mlir::Value Key = SC.getKey();
    auto MN = Key ? Key.getDefiningOp<nbdl_spec::MemberNameOp>()
                  : nbdl_spec::MemberNameOp();
    Members.emplace_back(MN ? MN.getName() : llvm::StringRef(), SC.getLhs());
    Store = SC.getRhs();
  }
  if (Members.empty())
    Members.emplace_back(llvm::StringRef(), Store);
  std::reverse(Members.begin(), Members.end());
  for (auto [Name, Member] : Members) {
    mlir::Type T = Member.getType();
    if (auto Lift = Member.getDefiningOp<nbdl_spec::LiftStoreOp>())
      T = Lift.getValue().getType();
    if (isIncompleteType(Def, T, Visiting))
      return Name;
  }
  return std::nullopt;
}

static bool isIncompleteType(
    mlir::Operation* From, mlir::Type T,
    llvm::SmallPtrSetImpl<mlir::Operation*>& Visiting) {
  auto IsIncomplete = [&](mlir::Type SubT) {
    if (schir_common::isPlaceholder(SubT))
      return true;
    if (auto ST = llvm::dyn_cast<nbdl_spec::StoreType>(SubT))
      return ST.getAlts().empty();
    auto StructT = llvm::dyn_cast<nbdl_spec::StructType>(SubT);
    if (!StructT)
      return false;
    nbdl_spec::StructLike Def = nbdl_spec::lookupStructLike(From, StructT);
    if (!Def)
      return false;
    if (!Visiting.insert(Def).second)
      return true;
    bool Result;
    if (auto Alias = llvm::dyn_cast<nbdl_spec::DefineAliasOp>(
          Def.getOperation()))
      Result = isIncompleteType(Alias, Alias.getAliasedType(), Visiting);
    else
      Result = findIncompleteMember(
        llvm::cast<nbdl_spec::DefineStructOp>(Def.getOperation()),
        Visiting).has_value();
    Visiting.erase(Def);
    return Result;
  };
  return T.walk([&](mlir::Type SubT) {
    return IsIncomplete(SubT) ? mlir::WalkResult::interrupt()
                              : mlir::WalkResult::advance();
  }).wasInterrupted();
}

std::optional<llvm::StringRef>
nbdl_spec::DefineStructOp::findIncompleteMember() {
  llvm::SmallPtrSet<mlir::Operation*, 4> Visiting;
  Visiting.insert(*this);
  return ::findIncompleteMember(*this, Visiting);
}

bool nbdl_spec::DefineAliasOp::isComplete() {
  llvm::SmallPtrSet<mlir::Operation*, 4> Visiting;
  Visiting.insert(*this);
  return !isIncompleteType(*this, getAliasedType(), Visiting);
}

llvm::LogicalResult nbdl_spec::DefineAliasOp::verify() {
  mlir::Type T = getAliasedType();
  if (schir_common::isPlaceholder(T))
    return emitOpError("aliased type is not resolved: ") << T;
  if (llvm::isa<StoreType>(T))
    return emitOpError("aliased type is a store: ") << T;
  return llvm::success();
}

// Get the value that a closure (possibly lifted to a store) is from.
static mlir::Value lookThroughClosureArg(mlir::Value V) {
  V = nbdl_spec::lookThroughLoopArgs(V);
  if (auto Op = V.getDefiningOp<nbdl_spec::LiftStoreOp>())
    V = nbdl_spec::lookThroughLoopArgs(Op.getValue());
  return V;
}

nbdl_spec::ClosureOp nbdl_spec::getClosure(mlir::Value V) {
  return lookThroughClosureArg(V).getDefiningOp<nbdl_spec::ClosureOp>();
}

nbdl_spec::ReturnClosureOp nbdl_spec::getReturnClosure(mlir::Value V) {
  return lookThroughClosureArg(V)
    .getDefiningOp<nbdl_spec::ReturnClosureOp>();
}

nbdl_spec::ExtractOp nbdl_spec::getExtractOfCallback(mlir::Value V) {
  auto Arg = llvm::dyn_cast<mlir::BlockArgument>(lookThroughClosureArg(V));
  if (!Arg)
    return nullptr;
  return llvm::dyn_cast_or_null<ExtractOp>(Arg.getOwner()->getParentOp());
}

llvm::LogicalResult nbdl_spec::checkRestrictEffects(mlir::Operation* Op) {
  mlir::Operation* Scope = nullptr;
  for (mlir::Region& R : Op->getRegions()) {
    R.walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation* Nested) {
      // Leave nested ops with the trait to their own verifier.
      if (isa<ClosureOp, DefineMatchFnOp>(Nested) ||
          Nested->hasTrait<OpTrait::RestrictEffects>())
        return mlir::WalkResult::skip();
      if (!isa<ScopeOp>(Nested))
        return mlir::WalkResult::advance();
      Scope = Nested;
      return mlir::WalkResult::interrupt();
    });
    if (Scope)
      return mlir::emitError(Scope->getLoc())
        << "'" << Op->getName() << "' may not sequence operations in its body";
  }
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::ConstructOp::verify() {
  if (schir_common::isPlaceholder(getResult().getType()) &&
      getArgs().size() != 1)
    return emitOpError("expecting a single init-arg to infer the type from");
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::ExtractOp::verify() {
  mlir::Block& Body = getBody().front();
  if (Body.getNumArguments() != 1 ||
      !llvm::isa<ClosureType>(Body.getArgument(0).getType()))
    return emitOpError("expecting the callback of type !nbdl.closure "
                       "as the only block argument");
  return llvm::success();
}

// Look up the function in the parent module of a visit
// if the callee is a function name.
static mlir::Operation* lookupCalleeSymbol(nbdl_spec::VisitOp Op) {
  nbdl_spec::FuncNameOp FN = nbdl_spec::getFuncName(Op.getFn());
  auto M = Op->getParentOfType<mlir::ModuleOp>();
  if (!FN || !M)
    return nullptr;
  return M.lookupSymbol(FN.getNameAttr());
}

mlir::func::FuncOp nbdl_spec::VisitOp::lookupCallee() {
  return llvm::dyn_cast_or_null<mlir::func::FuncOp>(lookupCalleeSymbol(*this));
}

nbdl_spec::DefineMatchFnOp nbdl_spec::VisitOp::lookupMatchFn() {
  return llvm::dyn_cast_or_null<DefineMatchFnOp>(lookupCalleeSymbol(*this));
}

// Print the symbol name and parameters like func.func.
//  nbdl.define_match_fn @name(%arg0: !nbdl.store, ...) attributes {...} {
//    ...
//  }
void nbdl_spec::DefineMatchFnOp::print(mlir::OpAsmPrinter& P) {
  P << ' ';
  P.printSymbolName(getSymName());
  P << '(';
  llvm::interleaveComma(getBody().getArguments(), P,
      [&](mlir::BlockArgument Arg) { P.printRegionArgument(Arg); });
  P << ')';
  P.printOptionalAttrDictWithKeyword((*this)->getAttrs(),
                                     {getSymNameAttrName()});
  P << ' ';
  P.printRegion(getBody(), /*printEntryBlockArgs=*/false);
}

mlir::ParseResult nbdl_spec::DefineMatchFnOp::parse(
    mlir::OpAsmParser& Parser, mlir::OperationState& Result) {
  mlir::StringAttr SymName;
  llvm::SmallVector<mlir::OpAsmParser::Argument, 4> Args;
  if (Parser.parseSymbolName(SymName) ||
      Parser.parseArgumentList(Args, mlir::OpAsmParser::Delimiter::Paren,
                               /*allowType=*/true) ||
      Parser.parseOptionalAttrDictWithKeyword(Result.attributes))
    return mlir::failure();
  Result.addAttribute(getSymNameAttrName(Result.name), SymName);
  return Parser.parseRegion(*Result.addRegion(), Args);
}

llvm::LogicalResult nbdl_spec::DefineMatchFnOp::verify() {
  if (getBody().empty())
    return emitOpError("expecting a body");
  for (mlir::BlockArgument Arg : getBody().getArguments())
    if (!llvm::isa<nbdl_spec::StoreType>(Arg.getType()))
      return emitOpError("parameter ") << Arg.getArgNumber()
        << " should be a store (" << Arg.getType() << ")";
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::ClosureOp::verify() {
  for (mlir::BlockArgument Arg : getBody().getArguments())
    if (!llvm::isa<nbdl_spec::StoreType>(Arg.getType()))
      return emitOpError("parameter ") << Arg.getArgNumber()
        << " should be a store (" << Arg.getType() << ")";
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::VisitOp::verify() {
  auto VerifyIndices = [&](llvm::ArrayRef<int32_t> Indices,
                           llvm::StringRef Name) -> llvm::LogicalResult {
    int32_t Prev = -1;
    for (int32_t I : Indices) {
      if (I <= Prev || I >= static_cast<int32_t>(getArgs().size()))
        return emitOpError("expecting ")
               << Name << " to be increasing indices into args";
      Prev = I;
    }
    return llvm::success();
  };
  if (llvm::failed(VerifyIndices(getMutArgs(), "mutArgs")) ||
      llvm::failed(VerifyIndices(getChildStableMutArgs(),
                                 "childStableMutArgs")))
    return llvm::failure();
  for (int32_t I : getChildStableMutArgs())
    if (llvm::is_contained(getMutArgs(), I))
      return emitOpError("expecting mutArgs and childStableMutArgs to be "
                         "disjoint");
  return llvm::success();
}

// A return may be nested in the regions of match operations
// until they are inlined by the flatten pass.
mlir::FunctionOpInterface nbdl_spec::ReturnOp::getReturnedFunction() {
  return (*this)->getParentOfType<mlir::FunctionOpInterface>();
}

llvm::LogicalResult nbdl_spec::MemberNameOp::verify() {
  if (getResult().getType().getName() != getName())
    return emitOpError("expecting the result type to have the name ")
      << getName();
  return mlir::success();
}

llvm::LogicalResult nbdl_spec::FuncNameOp::verify() {
  if (getResult().getType().getName() != getNameAttr())
    return emitOpError("expecting the result type to have the name ")
      << getNameAttr();
  return mlir::success();
}

llvm::LogicalResult nbdl_spec::StructNameOp::verify() {
  if (getResult().getType().getName() != getNameAttr())
    return emitOpError("expecting the result type to have the name ")
      << getNameAttr();
  return mlir::success();
}

bool nbdl_spec::isRawVariantCppType(mlir::Type T) {
  auto CT = llvm::dyn_cast<CppType>(T);
  if (!CT)
    return false;
  llvm::StringRef Name = CT.getCppTypename();
  Name.consume_front("::");
  return Name.starts_with("nbdl::raw_variant<");
}

// Check that T is not a variant as an alternative of Owner.
static llvm::LogicalResult verifyFlatAlt(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::StringRef Owner, mlir::Type T) {
  if (llvm::isa<nbdl_spec::RawVariantType>(T))
    return EmitError() << Owner
      << " cannot have a !nbdl.raw_variant as an alternative: " << T;
  if (nbdl_spec::isRawVariantCppType(T))
    return EmitError() << Owner
      << " cannot have a ::nbdl::raw_variant as an alternative: " << T;
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::StoreType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::ArrayRef<mlir::TypeAttr> Alts) {
  for (mlir::TypeAttr Alt : Alts)
    if (llvm::failed(verifyFlatAlt(EmitError, "!nbdl.store", Alt.getValue())))
      return llvm::failure();
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::RawVariantType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::ArrayRef<mlir::Type> Types) {
  if (Types.size() < 2)
    return EmitError() << "!nbdl.raw_variant needs at least two types";
  for (auto [I, T] : llvm::enumerate(Types)) {
    if (llvm::failed(verifyFlatAlt(EmitError, "!nbdl.raw_variant", T)))
      return llvm::failure();
    if (llvm::is_contained(Types.take_front(I), T))
      return EmitError() << "!nbdl.raw_variant has a duplicate type: " << T;
  }
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::VariantType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::ArrayRef<mlir::Type> Types) {
  if (Types.empty())
    return EmitError() << "!nbdl.variant needs at least one type";
  for (auto [I, T] : llvm::enumerate(Types))
    if (llvm::is_contained(Types.take_front(I), T))
      return EmitError() << "!nbdl.variant has a duplicate type: " << T;
  return llvm::success();
}

nbdl_spec::StoreType nbdl_spec::getLiftedStoreType(mlir::Type T) {
  mlir::MLIRContext* Ctx = T.getContext();
  if (isRawVariantCppType(T))
    return StoreType::get(Ctx);
  llvm::SmallVector<mlir::TypeAttr, 4> Alts;
  if (auto RVT = llvm::dyn_cast<RawVariantType>(T))
    for (mlir::Type AltT : RVT.getTypes())
      Alts.push_back(mlir::TypeAttr::get(AltT));
  else
    Alts.push_back(mlir::TypeAttr::get(T));
  return StoreType::get(Ctx, Alts);
}

llvm::LogicalResult nbdl_spec::LiftStoreOp::verify() {
  mlir::Type ValueT = getValue().getType();
  if (llvm::isa<nbdl_spec::StoreType>(ValueT))
    return emitOpError("cannot lift a value that is already a store");
  // Accept any store as the lift of a ::nbdl::raw_variant.
  if (isRawVariantCppType(ValueT))
    return llvm::success();
  // A placeholder value lifts to an unresolved store.
  auto ExpectedT = schir_common::isPlaceholder(ValueT)
    ? nbdl_spec::StoreType::get(getContext())
    : getLiftedStoreType(ValueT);
  if (getResult().getType() != ExpectedT)
    return emitOpError("result type (") << getResult().getType()
      << ") should be " << ExpectedT;
  return llvm::success();
}

// Return true if T is not yet inferred (ie a placeholder or
// a !nbdl.store with no resolved alternatives.)
static bool needsResolveT(mlir::Type T) {
  if (schir_common::isPlaceholder(T))
    return true;
  auto ST = llvm::dyn_cast<nbdl_spec::StoreType>(T);
  return ST && ST.getAlts().empty();
}

mlir::Type nbdl_spec::getExtractedType(VisitOp Visit) {
  if (Visit.getArgs().size() != 1)
    return {};
  mlir::Type T = Visit.getArgs().front().getType();
  return needsResolveT(T) ? mlir::Type() : T;
}

// Check that each value has the type of the corresponding
// block argument unless either is not yet inferred.
static llvm::LogicalResult verifyLoopCarriedTypes(mlir::Operation* Op,
                                                  mlir::ValueRange Values,
                                                  mlir::Block& Body) {
  if (Values.size() != Body.getNumArguments())
    return Op->emitOpError("expecting ") << Body.getNumArguments()
      << " loop-carried values but got " << Values.size();
  for (auto [I, V, Arg] : llvm::enumerate(Values, Body.getArguments())) {
    mlir::Type T = V.getType();
    if (T != Arg.getType() && !needsResolveT(T) &&
        !needsResolveT(Arg.getType()))
      return Op->emitOpError("type of loop-carried value ") << I << " ("
        << T << ") does not match the type of the loop argument ("
        << Arg.getType() << ")";
  }
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::LoopOp::verify() {
  return verifyLoopCarriedTypes(*this, getInits(), getBody().front());
}

nbdl_spec::LoopOp nbdl_spec::ContinueOp::getLoop() {
  for (auto Loop = (*this)->getParentOfType<LoopOp>(); Loop;
       Loop = Loop->getParentOfType<LoopOp>())
    if (Loop.getFnAttr() == getFnAttr())
      return Loop;
  return {};
}

llvm::LogicalResult nbdl_spec::ContinueOp::verify() {
  LoopOp Loop = getLoop();
  if (!Loop)
    return emitOpError("expecting a parent nbdl.loop of ") << getFnAttr();
  return verifyLoopCarriedTypes(*this, getArgs(), Loop.getBody().front());
}

llvm::LogicalResult nbdl_spec::TuplePackOp::verify() {
  mlir::Type ResultT = getResult().getType();
  if (llvm::isa<StructType>(ResultT))
    return llvm::success();
  auto TupleT = llvm::dyn_cast<TupleType>(ResultT);
  if (!TupleT)
    return emitOpError("result should be a tuple or struct: ") << ResultT;
  if (!llvm::equal(TupleT.getTypes(), getElements().getTypes()))
    return emitOpError("element types should be the types of the result (")
      << ResultT << ")";
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::TupleExtractOp::verify() {
  llvm::ArrayRef<mlir::Type> Ts =
    llvm::cast<TupleType>(getTuple().getType()).getTypes();
  uint64_t Index = getIndex();
  if (Index >= Ts.size())
    return emitOpError("index ") << Index << " is out of bounds";
  if (Ts[Index] != getResult().getType())
    return emitOpError("result type should be ") << Ts[Index];
  return llvm::success();
}

mlir::OpFoldResult nbdl_spec::TupleExtractOp::fold(FoldAdaptor) {
  // Get the element of a tuple_pack.
  if (auto Pack = getTuple().getDefiningOp<TuplePackOp>())
    return Pack.getElements()[getIndex()];
  return {};
}

std::string nbdl_spec::getCAdapterName(llvm::StringRef SymName) {
  // TODO Consider using schir::Mangle. (It requires schir::Context.)
  std::string Result = "nbdl_c_";
  llvm::SmallVector<llvm::StringRef, 4> Parts;
  SymName.split(Parts, "::", /*MaxSplit=*/-1, /*KeepEmpty=*/false);
  for (llvm::StringRef Part : Parts)
    Result += std::to_string(Part.size()) + Part.str();
  return Result;
}

// Get the type of a key as C++ decays it (ie without a top level const)
// where no key is the unit key or null if it is not yet inferred.
static mlir::Type getDecayedKeyType(mlir::MLIRContext* Ctx, mlir::Value Key) {
  if (!Key)
    return nbdl_spec::UnitType::get(Ctx);
  mlir::Type T = Key.getType();
  if (auto ST = llvm::dyn_cast<nbdl_spec::StoreType>(T);
      ST && ST.getAlts().size() == 1)
    T = ST.getAlts().front().getValue();
  if (needsResolveT(T))
    return {};
  if (auto CT = llvm::dyn_cast<nbdl_spec::CppType>(T)) {
    llvm::StringRef Typename = CT.getCppTypename();
    if (Typename.consume_front("const "))
      return nbdl_spec::CppType::get(Ctx, Typename);
  }
  return T;
}

mlir::Value nbdl_spec::lookThroughStoreCompose(mlir::Value Store,
                                               mlir::Value Key) {
  mlir::MLIRContext* Ctx = Store.getContext();
  mlir::Type KeyT = getDecayedKeyType(Ctx, Key);
  if (!KeyT)
    return {};
  while (auto Compose = Store.getDefiningOp<StoreComposeOp>()) {
    mlir::Type ComposeKeyT = getDecayedKeyType(Ctx, Compose.getKey());
    if (!ComposeKeyT)
      return {};
    if (ComposeKeyT == KeyT)
      break;
    Store = Compose.getRhs();
  }
  return Store;
}

// Get the store whose member a get with a key descends to.
mlir::Value nbdl_spec::GetOp::getParentStore(mlir::Value) {
  if (hasUnitKey())
    return {};
  return lookThroughStoreCompose(getState(), getKey());
}

// Get the store that a get with a unit key is a view of.
mlir::Value nbdl_spec::GetOp::getAliasedStore(mlir::Value) {
  if (!hasUnitKey())
    return {};
  return lookThroughStoreCompose(getState(), getKey());
}

mlir::Value nbdl_spec::ConstOp::getParentStore(mlir::Value) {
  return {};
}

// Alias the store since const is a view, not a child.
mlir::Value nbdl_spec::ConstOp::getAliasedStore(mlir::Value) {
  return getArg();
}

// Get the store whose element a keyed match other than a path match
// descends to.
mlir::Value nbdl_spec::MatchOp::getParentStore(mlir::Value) {
  if (hasUnitKey() || getMatchPath(*this))
    return {};
  return lookThroughStoreCompose(getStore(), getKey());
}

// Get the store that a match with a unit key is a view of.
mlir::Value nbdl_spec::MatchOp::getAliasedStore(mlir::Value) {
  if (!hasUnitKey())
    return {};
  return lookThroughStoreCompose(getStore(), getKey());
}

mlir::Value nbdl_spec::MatchEachOp::getParentStore(mlir::Value) {
  return getRange();
}

mlir::Value nbdl_spec::MatchEachOp::getAliasedStore(mlir::Value) {
  return {};
}

mlir::Value nbdl_spec::MatchIfOp::getParentStore(mlir::Value) {
  return {};
}

// Alias the cond unless it is raw (ie not a store.)
mlir::Value nbdl_spec::MatchIfOp::getAliasedStore(mlir::Value) {
  if (!llvm::isa<nbdl_spec::StoreType>(getCond().getType()))
    return {};
  return getCond();
}

// Defer until the argument is removed as invariant since a later
// continue may pass a different store.
mlir::Value nbdl_spec::LoopOp::getParentStore(mlir::Value) {
  return {};
}

mlir::Value nbdl_spec::LoopOp::getAliasedStore(mlir::Value) {
  return {};
}

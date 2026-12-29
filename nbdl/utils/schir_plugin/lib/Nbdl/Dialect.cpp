// Copyright Jason Rice 2025
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Include all of the generated header/source files for the nbdl mlir dialect.
// 
#include <nbdl_spec/NbdlDialect.h>
#include <mlir/IR/DialectImplementation.h>
#include <mlir/IR/OpImplementation.h>
#include <mlir/Transforms/InliningUtils.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/TypeSwitch.h>
#include <schir/Mangle.h>

// Include generated source files.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"

#include "nbdl_spec/NbdlDialect.cpp.inc"
#include "nbdl_spec/NbdlTypeInterfaces.cpp.inc"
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
  return llvm::dyn_cast_or_null<DefineStructOp>(
      lookupStructLike(From, T).getOperation());
}

nbdl_spec::StructLike nbdl_spec::lookupStructLike(mlir::Operation* From,
                                                  StructType T) {
  return lookupStructLike(From->getParentOfType<mlir::ModuleOp>(), T);
}

nbdl_spec::StructLike nbdl_spec::lookupStructLike(mlir::ModuleOp M,
                                                  StructType T) {
  if (!M)
    return nullptr;
  auto Def = M.lookupSymbol<StructLike>(T.getName());
  assert((!Def || Def.getStructType() == T) &&
         "expecting the flags of the struct type to match its definition");
  return Def;
}

// Parse !nbdl.struct<@S, cpp, stable> where each flag is optional.
mlir::Type nbdl_spec::StructType::parse(mlir::AsmParser& Parser) {
  mlir::FlatSymbolRefAttr Name;
  if (Parser.parseLess() || Parser.parseAttribute(Name))
    return {};
  bool Cpp = false;
  bool Stable = false;
  while (mlir::succeeded(Parser.parseOptionalComma())) {
    llvm::SMLoc Loc = Parser.getCurrentLocation();
    llvm::StringRef Keyword;
    if (Parser.parseKeyword(&Keyword))
      return {};
    if (Keyword == "cpp" && !Cpp && !Stable)
      Cpp = true;
    else if (Keyword == "stable" && !Stable)
      Stable = true;
    else {
      Parser.emitError(Loc, "unexpected struct flag: ") << Keyword;
      return {};
    }
  }
  if (Parser.parseGreater())
    return {};
  return get(Parser.getContext(), Name, Cpp, Stable);
}

void nbdl_spec::StructType::print(mlir::AsmPrinter& Printer) const {
  Printer << '<';
  Printer.printAttribute(getName());
  if (getCpp())
    Printer << ", cpp";
  if (getStable())
    Printer << ", stable";
  Printer << '>';
}

// Parse !nbdl.qual<T, const, volatile, lvalue_ref> where each
// qualifier is optional.
mlir::Type nbdl_spec::QualType::parse(mlir::AsmParser& Parser) {
  mlir::Type T;
  if (Parser.parseLess() || Parser.parseType(T))
    return {};
  bool IsConst = false;
  bool IsVolatile = false;
  RefKind Ref = RefKind::None;
  while (mlir::succeeded(Parser.parseOptionalComma())) {
    llvm::SMLoc Loc = Parser.getCurrentLocation();
    llvm::StringRef Keyword;
    if (Parser.parseKeyword(&Keyword))
      return {};
    if (Keyword == "const" && !IsConst)
      IsConst = true;
    else if (Keyword == "volatile" && !IsVolatile)
      IsVolatile = true;
    else if (Keyword == "lvalue_ref" && Ref == RefKind::None)
      Ref = RefKind::LValue;
    else if (Keyword == "rvalue_ref" && Ref == RefKind::None)
      Ref = RefKind::RValue;
    else {
      Parser.emitError(Loc, "unexpected qualifier: ") << Keyword;
      return {};
    }
  }
  if (Parser.parseGreater())
    return {};
  return getChecked([&] { return Parser.emitError(Parser.getNameLoc()); },
                    Parser.getContext(), T, IsConst, IsVolatile, Ref);
}

void nbdl_spec::QualType::print(mlir::AsmPrinter& Printer) const {
  Printer << '<';
  Printer.printType(getUnqualifiedType());
  if (getIsConst())
    Printer << ", const";
  if (getIsVolatile())
    Printer << ", volatile";
  if (getRefKind() == RefKind::LValue)
    Printer << ", lvalue_ref";
  else if (getRefKind() == RefKind::RValue)
    Printer << ", rvalue_ref";
  Printer << '>';
}

llvm::LogicalResult nbdl_spec::QualType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    mlir::Type T, bool IsConst, bool IsVolatile, RefKind Ref) {
  if (!llvm::isa<CppType, StructType>(T))
    return EmitError() << "expecting a !nbdl.cpp or !nbdl.struct type to "
                          "qualify: " << T;
  return mlir::success();
}

nbdl_spec::StructType
nbdl_spec::lookupCppStructType(mlir::Operation* From,
                               llvm::StringRef Typename) {
  auto M = From->getParentOfType<mlir::ModuleOp>();
  if (!M)
    return {};
  auto Def = M.lookupSymbol<StructLike>(("::" + Typename).str());
  return Def && Def.getCpp() ? Def.getStructType() : StructType();
}

std::string nbdl_spec::getDefinedStructCppTypename(mlir::Operation* From,
                                                   StructType T) {
  if (!T.getCpp())
    return {};
  StructLike Def = lookupStructLike(From, T);
  if (!Def || Def.hasDelayedDef())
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

nbdl_spec::DefineMemberOp
nbdl_spec::DefineStructOp::lookupMember(llvm::StringRef Name) {
  if (isExternal())
    return nullptr;
  for (DefineMemberOp Member : getBody().front().getOps<DefineMemberOp>())
    if (Member.getName() == Name)
      return Member;
  return nullptr;
}

llvm::SmallVector<nbdl_spec::DefineMemberOp, 4>
nbdl_spec::DefineStructOp::getMembers() {
  if (isExternal())
    return {};
  return llvm::to_vector<4>(getBody().front().getOps<DefineMemberOp>());
}

bool nbdl_spec::isStableStruct(mlir::Type T) {
  auto StructT = llvm::dyn_cast<nbdl_spec::StructType>(T);
  return StructT && StructT.getStable();
}

mlir::Type nbdl_spec::removeCVRef(mlir::Type T) {
  if (auto QT = llvm::dyn_cast<nbdl_spec::QualType>(T))
    return QT.getUnqualifiedType();
  return T;
}

// Return true if a value of type T is a stable struct, a reference to
// one, or a store that may hold one.
static bool isStableObject(mlir::Type T) {
  if (auto ST = llvm::dyn_cast<nbdl_spec::StoreType>(T))
    return llvm::any_of(ST.getAlts(), [](mlir::TypeAttr Alt) {
      return nbdl_spec::isStableStruct(Alt.getValue());
    });
  if (auto QT = llvm::dyn_cast<nbdl_spec::QualType>(T))
    return nbdl_spec::isStableStruct(QT.getUnqualifiedType());
  return nbdl_spec::isStableStruct(T);
}

bool nbdl_spec::isStableRef(mlir::Type T) {
  // TODO StableRef should mean,
  // "A reference to an object whose address is will not change."
  llvm_unreachable("isStableRef is not defined yet");
}

// Get the operands that Op captures.
static llvm::MutableArrayRef<mlir::OpOperand>
getCaptureArgs(mlir::Operation* Op) {
  if (llvm::isa<nbdl_spec::ReturnOp, nbdl_spec::ConstructOp,
                nbdl_spec::ContOp, nbdl_spec::CallOp>(Op))
    return Op->getOpOperands();
  return {};
}

// Return true if Use captures its value.
static bool isCapture(mlir::OpOperand& Use) {
  return llvm::any_of(getCaptureArgs(Use.getOwner()),
                      [&](mlir::OpOperand& Captured) {
                        return &Captured == &Use;
                      });
}

bool nbdl_spec::isPureCapture(mlir::Value V) {
  mlir::Operation* Op = V.getDefiningOp();
  if (!Op)
    return false;
  if (llvm::isa<VisitOp, CallOp>(Op)) {
    if (schir_common::isPlaceholder(V.getType()) ||
        llvm::isa<StoreType>(V.getType()))
      return false;
    if (auto QT = llvm::dyn_cast<QualType>(V.getType());
        QT && QT.isReference())
      return false;
  } else if (!llvm::isa<ConstructOp>(Op)) {
    return false;
  }
  if (!V.hasOneUse())
    return false;
  mlir::OpOperand& Use = *V.use_begin();
  // Require the capture to directly follow Op to maintain evaluation order.
  return isCapture(Use) && Use.getOwner() == Op->getNextNode();
}

// Get the type that Arg is captured as: its type if it is a cast_arg,
// otherwise the type without cvref qualifiers.
static mlir::Type getCapturedType(mlir::Value Arg) {
  if (Arg.getDefiningOp<nbdl_spec::CastArgOp>())
    return Arg.getType();
  return nbdl_spec::removeCVRef(Arg.getType());
}

// Return true if capturing Arg copies it.
static bool isCaptureCopy(mlir::Value Arg) {
  auto QT = llvm::dyn_cast<nbdl_spec::QualType>(getCapturedType(Arg));
  return !(QT && QT.isReference());
}

// Verify that Op copies no stable struct that it captures.
static llvm::LogicalResult verifyCaptures(mlir::Operation* Op) {
  for (mlir::OpOperand& Operand : getCaptureArgs(Op)) {
    mlir::Value Arg = Operand.get();
    if (isStableObject(getCapturedType(Arg)) && isCaptureCopy(Arg) &&
        !nbdl_spec::isPureCapture(Arg))
      return Op->emitOpError("cannot copy a stable struct: ")
        << Arg.getType();
  }
  return llvm::success();
}

nbdl_spec::QualType nbdl_spec::DefineStructOp::getSelfType() {
  return QualType::get(getContext(), getStructType(), /*IsConst=*/false,
                       /*IsVolatile=*/false, RefKind::LValue);
}

// Return true if Use of the self argument is an operand of a construct,
// directly or through a cast_arg.
static bool isConstructOperand(mlir::OpOperand& Use) {
  mlir::Operation* User = Use.getOwner();
  if (auto Cast = llvm::dyn_cast<nbdl_spec::CastArgOp>(User))
    return llvm::all_of(Cast->getUsers(), [](mlir::Operation* CastUser) {
      return llvm::isa<nbdl_spec::ConstructOp>(CastUser);
    });
  return llvm::isa<nbdl_spec::ConstructOp>(User);
}

llvm::LogicalResult nbdl_spec::DefineStructOp::verify() {
  if (isExternal())
    return llvm::success();
  if (getBody().getNumArguments() == 0 ||
      getSelf().getType() != getSelfType())
    return emitOpError("expecting the self argument as the first block "
                       "argument: ") << getSelfType();
  for (mlir::OpOperand& Use : getSelf().getUses()) {
    if (isa<DefineMemberOp>(Use.getOwner()))
      continue;
    if (!getStable())
      return mlir::emitError(Use.getOwner()->getLoc())
        << "only a stable struct may use its self argument";
    if (!isConstructOperand(Use))
      return mlir::emitError(Use.getOwner()->getLoc())
        << "expecting the self argument to be an operand of a construct "
           "in the init args of a member";
  }
  for (mlir::Operation& BodyOp : getBody().front())
    if (!isa<DefineMemberOp>(BodyOp))
      return emitOpError("expecting only members in the body: ")
        << BodyOp.getName();
  llvm::SmallVector<DefineMemberOp, 4> Members = getMembers();
  for (DefineMemberOp Member : Members)
    if (Member.getSelf() != getSelf())
      return Member.emitOpError("expecting the self argument of the struct "
                                "as the operand: ") << Member.getName();
  for (auto [I, Member] : llvm::enumerate(Members))
    for (DefineMemberOp Prev : llvm::ArrayRef(Members).take_front(I))
      if (Prev.getName() == Member.getName())
        return Member.emitOpError("member is defined more than once: ")
          << Member.getName();
  if (!getStable())
    for (DefineMemberOp Member : Members)
      if (isStableStruct(Member.getValue().getType()))
        return Member.emitOpError("a struct with a stable member must be "
                                  "stable: ") << Member.getName();
  return llvm::success();
}

mlir::Value nbdl_spec::DefineMemberOp::getValue() {
  return llvm::cast<ContOp>(getInit().front().getTerminator()).getArg();
}

llvm::LogicalResult nbdl_spec::DefineMemberOp::verify() {
  mlir::Block& Init = getInit().front();
  if (Init.getNumArguments() != 0)
    return emitOpError("expecting no block arguments");
  if (!Init.empty() && isa<MatchOp>(Init.back()))
    return emitOpError("cannot match a store in the init args of a member: ")
      << getName();
  if (Init.empty() || !isa<ContOp>(Init.back()))
    return emitOpError("expecting nbdl.cont to terminate the member");
  return llvm::success();
}

static void appendTypeAttrValues(llvm::ArrayRef<mlir::TypeAttr> Attrs,
                                 llvm::SmallVectorImpl<mlir::Type>& Result) {
  for (mlir::TypeAttr Attr : Attrs)
    Result.push_back(Attr.getValue());
}

void nbdl_spec::QualType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  Result.push_back(getUnqualifiedType());
}

void nbdl_spec::StoreType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  appendTypeAttrValues(getAlts(), Result);
}

void nbdl_spec::TagType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  Result.push_back(getType().getValue());
}

void nbdl_spec::StructType::getNestedTypes(
    mlir::ModuleOp Module, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  StructLike Def = lookupStructLike(Module, *this);
  if (!Def)
    return;
  if (auto Alias = llvm::dyn_cast<DefineAliasOp>(Def.getOperation()))
    return Result.push_back(Alias.getAliasedType());
  for (DefineMemberOp Member :
       llvm::cast<DefineStructOp>(Def.getOperation()).getMembers())
    Result.push_back(Member.getValue().getType());
}

void nbdl_spec::TupleType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  llvm::append_range(Result, getTypes());
}

void nbdl_spec::RawVariantType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  llvm::append_range(Result, getTypes());
}

void nbdl_spec::VariantHolderType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  llvm::append_range(Result, getTypes());
}

void nbdl_spec::MatchType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  Result.push_back(getType().getValue());
}

void nbdl_spec::PathType::getNestedTypes(
    mlir::ModuleOp, llvm::SmallVectorImpl<mlir::Type>& Result) const {
  appendTypeAttrValues(getKeys(), Result);
}

// Return true if T is unresolved, is a store with unknown alternatives,
// is in Visiting, or has an incomplete nested type.
static bool isIncompleteType(mlir::ModuleOp M, mlir::Type T,
                             llvm::SmallPtrSetImpl<mlir::Type>& Visiting) {
  if (schir_common::isPlaceholder(T))
    return true;
  if (auto ST = llvm::dyn_cast<nbdl_spec::StoreType>(T);
      ST && ST.getAlts().empty())
    return true;
  auto HasNested = llvm::dyn_cast<nbdl_spec::HasNestedTypes>(T);
  if (!HasNested)
    return false;
  if (!Visiting.insert(T).second)
    return true;
  llvm::SmallVector<mlir::Type, 4> Nested;
  HasNested.getNestedTypes(M, Nested);
  bool Result = llvm::any_of(Nested, [&](mlir::Type SubT) {
    return isIncompleteType(M, SubT, Visiting);
  });
  Visiting.erase(T);
  return Result;
}

std::optional<llvm::StringRef>
nbdl_spec::DefineStructOp::findIncompleteMember() {
  auto M = (*this)->getParentOfType<mlir::ModuleOp>();
  llvm::SmallPtrSet<mlir::Type, 4> Visiting;
  Visiting.insert(getStructType());
  for (DefineMemberOp Member : getMembers())
    if (isIncompleteType(M, Member.getValue().getType(), Visiting))
      return Member.getName();
  return std::nullopt;
}

bool nbdl_spec::DefineAliasOp::isComplete() {
  auto M = (*this)->getParentOfType<mlir::ModuleOp>();
  llvm::SmallPtrSet<mlir::Type, 4> Visiting;
  Visiting.insert(getStructType());
  return !isIncompleteType(M, getAliasedType(), Visiting);
}

llvm::LogicalResult nbdl_spec::DefineAliasOp::verify() {
  mlir::Type T = getAliasedType();
  if (schir_common::isPlaceholder(T))
    return emitOpError("aliased type is not resolved: ") << T;
  if (llvm::isa<StoreType>(T))
    return emitOpError("aliased type is a store: ") << T;
  if (isStableStruct(T))
    return emitOpError("aliased type is a stable struct: ") << T;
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
  return verifyCaptures(*this);
}

llvm::LogicalResult nbdl_spec::ContOp::verify() {
  return verifyCaptures(*this);
}

llvm::LogicalResult nbdl_spec::ReturnOp::verify() {
  return verifyCaptures(*this);
}

llvm::LogicalResult nbdl_spec::AssignOp::verify() {
  for (mlir::Value Operand : {getDest(), getSrc()})
    if (isStableObject(Operand.getType()))
      return emitOpError("cannot assign a stable struct: ")
        << Operand.getType();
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

llvm::StringRef nbdl_spec::DistinctNameOp::getBaseName() {
  llvm::StringRef Name = getName();
  return Name.take_front(Name.find('_', getNamePrefix().size()));
}

llvm::LogicalResult nbdl_spec::DistinctNameOp::verify() {
  llvm::StringRef Index = getName();
  if (!Index.consume_front(getNamePrefix()) || Index.empty() ||
      !llvm::isDigit(Index.front()))
    return emitOpError("expecting a name like nbdl_tag_0: ") << getName();
  return llvm::success();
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

bool nbdl_spec::isValidCastArg(mlir::Type From, mlir::Type To) {
  // Accept any argument for a placeholder parameter.
  if (schir_common::isPlaceholder(To))
    return true;
  auto FromT = llvm::dyn_cast<CastArgInputType>(From);
  return FromT && FromT.isLegalCastArgTo(To);
}

bool nbdl_spec::CppType::isLegalCastArgTo(mlir::Type To) const {
  // T -> qual<T, P>
  if (auto ToQT = llvm::dyn_cast<QualType>(To)) {
    return ToQT.getUnqualifiedType() == *this;
  }
  return false;
}

bool nbdl_spec::StructType::isLegalCastArgTo(mlir::Type To) const {
  // S -> qual<S, P> where a stable S is only cast to a reference.
  if (auto ToQT = llvm::dyn_cast<QualType>(To)) {
    return ToQT.getUnqualifiedType() == *this &&
           (!getStable() || ToQT.isReference());
  }
  return false;
}

bool nbdl_spec::QualType::isLegalCastArgTo(mlir::Type To) const {
  // qual<T, Q> -> qual<T, P> where a reference keeps the cv qualifiers
  // of Q and a copy may drop them.
  if (auto ToQT = llvm::dyn_cast<QualType>(To);
      ToQT && ToQT.getUnqualifiedType() == getUnqualifiedType()) {
    if (!ToQT.isReference())
      return !isStableStruct(getUnqualifiedType());
    return (!getIsConst() || ToQT.getIsConst()) &&
           (!getIsVolatile() || ToQT.getIsVolatile());
  }
  // qual<T, Q> -> T where a stable T is never copied.
  if (To == getUnqualifiedType()) {
    return !isStableStruct(To);
  }
  return false;
}

llvm::LogicalResult nbdl_spec::CastArgOp::verify() {
  for (mlir::Type T : {getValue().getType(), getResult().getType()})
    if (llvm::isa<StoreType>(T))
      return emitOpError("expecting a type that is not a store: ") << T;
  if (!isValidCastArg(getValue().getType(), getResult().getType()))
    return emitOpError("invalid cast from ") << getValue().getType()
      << " to " << getResult().getType();
  return mlir::success();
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
  if (llvm::isa<nbdl_spec::QualCppAliasType, nbdl_spec::QualType>(T))
    return EmitError() << Owner
      << " cannot have a qualified type as an alternative: " << T;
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
    if (schir_common::isPlaceholder(T))
      return EmitError() << "!nbdl.raw_variant has a placeholder type: " << T;
    if (llvm::failed(verifyFlatAlt(EmitError, "!nbdl.raw_variant", T)))
      return llvm::failure();
    if (llvm::is_contained(Types.take_front(I), T))
      return EmitError() << "!nbdl.raw_variant has a duplicate type: " << T;
    if (isStableStruct(T))
      return EmitError()
        << "!nbdl.raw_variant cannot have a stable struct as an "
           "alternative: " << T;
  }
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::VariantHolderType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::ArrayRef<mlir::Type> Types) {
  if (Types.empty())
    return EmitError() << "!nbdl.variant_holder needs at least one type";
  for (auto [I, T] : llvm::enumerate(Types)) {
    if (schir_common::isPlaceholder(T))
      return EmitError()
        << "!nbdl.variant_holder has a placeholder type: " << T;
    if (llvm::is_contained(Types.take_front(I), T))
      return EmitError() << "!nbdl.variant_holder has a duplicate type: " << T;
    if (isStableStruct(T))
      return EmitError()
        << "!nbdl.variant_holder cannot have a stable struct as an "
           "alternative: " << T;
  }
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::TupleType::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> EmitError,
    llvm::ArrayRef<mlir::Type> Types) {
  for (mlir::Type T : Types)
    if (schir_common::isPlaceholder(T))
      return EmitError() << "!nbdl.tuple has a placeholder type: " << T;
  return llvm::success();
}

mlir::Type nbdl_spec::CppType::getCppType() const {
  return *this;
}

nbdl_spec::StoreType nbdl_spec::getLiftedStoreType(mlir::Type T) {
  mlir::MLIRContext* Ctx = T.getContext();
  // Lift a qualified type as its unqualified type.
  if (auto QT = llvm::dyn_cast<QualType>(T))
    T = QT.getUnqualifiedType();
  else if (auto QAT = llvm::dyn_cast<QualCppAliasType>(T))
    T = CppAliasType::get(Ctx, QAT.getCppTypename());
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
  if (llvm::isa<nbdl_spec::StoreType>(getValue().getType()))
    return emitOpError("cannot lift a value that is already a store");
  return llvm::success();
}

llvm::LogicalResult nbdl_spec::LiftStoreOp::inferReturnTypes(
    mlir::MLIRContext* Ctx, std::optional<mlir::Location>,
    mlir::ValueRange Operands, mlir::DictionaryAttr, mlir::PropertyRef,
    mlir::RegionRange, llvm::SmallVectorImpl<mlir::Type>& Results) {
  if (Operands.size() != 1)
    return llvm::failure();
  mlir::Type ValueT = Operands.front().getType();
  // Lift a placeholder value to an unresolved store.
  Results.push_back(schir_common::isPlaceholder(ValueT)
                      ? StoreType::get(Ctx)
                      : mlir::Type(getLiftedStoreType(ValueT)));
  return llvm::success();
}

bool nbdl_spec::LiftStoreOp::isCompatibleReturnTypes(mlir::TypeRange Inferred,
                                                     mlir::TypeRange Actual) {
  if (Inferred.size() != 1 || Actual.size() != 1)
    return false;
  // Accept any store in place of an unresolved store.
  auto InferredT = llvm::dyn_cast<StoreType>(Inferred.front());
  if (InferredT && InferredT.getAlts().empty())
    return llvm::isa<StoreType>(Actual.front());
  return Inferred.front() == Actual.front();
}

bool nbdl_spec::needsResolveT(mlir::Type T) {
  if (schir_common::isPlaceholder(T))
    return true;
  auto ST = llvm::dyn_cast<StoreType>(T);
  return ST && ST.getAlts().empty();
}

mlir::Type nbdl_spec::getSingleAltT(mlir::Type T) {
  auto ST = llvm::dyn_cast<StoreType>(T);
  if (ST && ST.getAlts().size() == 1)
    return ST.getAlts().front().getValue();
  else
    return mlir::Type();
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
    if (T != Arg.getType() && !nbdl_spec::needsResolveT(T) &&
        !nbdl_spec::needsResolveT(Arg.getType()))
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

std::string nbdl_spec::NbdlDialect::mangleAnonymousId(mlir::ModuleOp M) {
  return schir::Mangler().mangleAnonymousId(*M.getSymName(),
                                            AnonymousIdCount++);
}

std::string nbdl_spec::getCAdapterName(llvm::StringRef SymName) {
  // TODO Consider using schir::Mangle.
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
  if (nbdl_spec::needsResolveT(T))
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
  mlir::Type KeyT;
  while (auto Compose = Store.getDefiningOp<StoreComposeOp>()) {
    if (!KeyT)
      KeyT = getDecayedKeyType(Ctx, Key);
    if (!KeyT)
      return {};
    mlir::Type ComposeKeyT = getDecayedKeyType(Ctx, Compose.getKey());
    if (!ComposeKeyT)
      return {};
    if (ComposeKeyT == KeyT)
      break;
    Store = Compose.getRhs();
  }
  return Store;
}

// Get the lhs of the store_compose that an access of Store with Key
// selects or null if it does not select one.
static mlir::Value getComposedMember(mlir::Value Store, mlir::Value Key) {
  mlir::Value Forwarded = nbdl_spec::lookThroughStoreCompose(Store, Key);
  if (auto Compose = Forwarded
        ? Forwarded.getDefiningOp<nbdl_spec::StoreComposeOp>()
        : nbdl_spec::StoreComposeOp())
    return Compose.getLhs();
  return {};
}

// Get the store whose member a get with a key descends to.
mlir::Value nbdl_spec::GetOp::getParentStore(mlir::Value) {
  if (hasUnitKey() || getComposedMember(getState(), getKey()))
    return {};
  return lookThroughStoreCompose(getState(), getKey());
}

// Get the store that a get with a unit key or the key of a store_compose
// is a view of.
mlir::Value nbdl_spec::GetOp::getAliasedStore(mlir::Value) {
  if (mlir::Value Member = getComposedMember(getState(), getKey()))
    return Member;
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
  if (hasUnitKey() || getMatchPath(*this) ||
      getComposedMember(getStore(), getKey()))
    return {};
  return lookThroughStoreCompose(getStore(), getKey());
}

// Get the store that a match with a unit key or the key of a store_compose
// is a view of.
mlir::Value nbdl_spec::MatchOp::getAliasedStore(mlir::Value) {
  if (getMatchPath(*this))
    return {};
  if (mlir::Value Member = getComposedMember(getStore(), getKey()))
    return Member;
  if (!hasUnitKey())
    return {};
  return lookThroughStoreCompose(getStore(), getKey());
}

mlir::Value nbdl_spec::StoreComposeOp::getParentStore(mlir::Value) {
  return {};
}

// Alias the rhs that the result is a view of unless it is raw.
mlir::Value nbdl_spec::StoreComposeOp::getAliasedStore(mlir::Value) {
  if (!llvm::isa<nbdl_spec::StoreType>(getRhs().getType()))
    return {};
  return getRhs();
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

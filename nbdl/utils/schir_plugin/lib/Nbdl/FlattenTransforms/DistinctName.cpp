// Copyright Jason Rice 2026
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Replace the distinct names that copied code declares.
//
#include "../FlattenTransforms.h"
#include <nbdl_spec/NbdlDialect.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/ADT/Twine.h>
#include <mlir/IR/OpDefinition.h>
#include <optional>
#include <string>

nbdl_spec::flatten::DistinctNameRenamer::DistinctNameRenamer(
    mlir::Region& Body, mlir::Operation* Dest) {
  llvm::SmallVector<nbdl_spec::DistinctNameOp, 4> Decls;
  Body.walk([&](nbdl_spec::DistinctNameOp Decl) { Decls.push_back(Decl); });
  if (Decls.empty())
    return;

  llvm::StringSet<> UsedNames;
  Dest->getParentWithTrait<mlir::OpTrait::IsIsolatedFromAbove>()->walk(
    [&](nbdl_spec::DistinctNameOp Decl) { UsedNames.insert(Decl.getName()); });
  for (nbdl_spec::DistinctNameOp Decl : Decls) {
    std::string Name;
    unsigned K = 0;
    do {
      Name = (Decl.getBaseName() + "_" + llvm::Twine(K++)).str();
    } while (!UsedNames.insert(Name).second);
    Names[Decl.getType()] =
      nbdl_spec::MemberNameType::get(Decl.getContext(), Name);
  }

  Replacer.addReplacement(
    [this](nbdl_spec::MemberNameType T) -> std::optional<mlir::Type> {
      if (nbdl_spec::MemberNameType NewT = Names.lookup(T))
        return NewT;
      return std::nullopt;
    });
}

void nbdl_spec::flatten::DistinctNameRenamer::rename(mlir::Operation* Copy) {
  if (!Names.empty())
    Replacer.recursivelyReplaceElementsIn(Copy, /*replaceAttrs=*/true,
                                          /*replaceLocs=*/false,
                                          /*replaceTypes=*/true);
}

void nbdl_spec::flatten::eraseDistinctNames(mlir::Operation* Root) {
  Root->walk<mlir::WalkOrder::PreOrder>([](mlir::Operation* Op) {
    if (isa<nbdl_spec::DefineMatchFnOp>(Op))
      return mlir::WalkResult::skip();
    if (!isa<nbdl_spec::DistinctNameOp>(Op))
      return mlir::WalkResult::advance();
    Op->erase();
    return mlir::WalkResult::skip();
  });
}

//===------- SourceManager.h - Schir Scheme Source Manager -------- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
//  This file defines the interface for source files and locations.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_SCHIR_SOURCE_MANAGER_H
#define LLVM_SCHIR_SOURCE_MANAGER_H

#include "schir/Source.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/ErrorOr.h"
#include <cassert>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schir {
// Convert between source locations and one-based lines and columns.
class SourceLineTable {
  SourceFile File;
  std::vector<unsigned> LineStarts = {0};

public:
  explicit SourceLineTable(SourceFile File);

  std::pair<unsigned, unsigned> getLineAndColumn(SourceLocation Loc) const;

  // Return an invalid location if the position is not in the file.
  SourceLocation getLocation(unsigned Line, unsigned Column) const;
};

class SourceManager {
  llvm::BumpPtrAllocator StringAllocator;
  std::vector<SourceFile> Entries;
  std::unordered_map<uintptr_t, SourceFile> ExternalLookup;

  SourceLocation getNextStartLoc();

  SourceFile createEntry(llvm::StringRef Buffer,
                         llvm::StringRef Name,
                         uintptr_t ExternalRawEncoding);

public:
  SourceManager();
  SourceManager(SourceManager const&) = delete;

  llvm::ErrorOr<SourceFile> Open(llvm::StringRef Filename);

  FullSourceLocation getFullSourceLocation(SourceLocation Loc) {
    return FullSourceLocation{this, getFile(Loc), Loc};
  }

  SourceFile getFile(SourceLocation Loc) const;
  SourceFile getOrCreateExternal(uintptr_t RawEncoding,
                                 llvm::StringRef Buffer,
                                 llvm::StringRef Name);

  SourceFile createEntry(llvm::StringRef Buffer,
                         llvm::StringRef Name) {
    return createEntry(Buffer, Name, 0);
  }
};

}

#endif

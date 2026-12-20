//===--------- SourceManager.cpp - SchirScheme SourceManager --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
//  This file implements the SourceManager and related classes.
//
//===----------------------------------------------------------------------===//

#include "schir/Source.h"
#include "schir/SourceManager.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include <cassert>
#include <iterator>
#include <utility>

namespace schir {
SourceManager::SourceManager() = default;

SourceLocation
SourceManager::getNextStartLoc() {
  // Start Loc at 1 as 0 represents
  // an invalid location
  if (Entries.empty()) return 1;
  SourceFile LastFile = Entries.back();
  SourceLocation Start = LastFile.StartLoc;
  unsigned Len = LastFile.Buffer.size();
  // Leave room for the end-of-file location.
  return SourceLocation(Start.Loc + Len + 1);
}

// The lifetime of Buffer must exist for the lifetime
// of SourceManager.
// Name is copied.
SourceFile
SourceManager::createEntry(llvm::StringRef Buffer,
                           llvm::StringRef Name,
                           uintptr_t ExternalRawEncoding) {
  // Store the name for stability in memory.
  llvm::StringRef StoredName = Name.copy(StringAllocator);

  SourceLocation StartLoc = getNextStartLoc();
  Entries.push_back(SourceFile{Buffer, StoredName, StartLoc,
                               ExternalRawEncoding});
  return Entries.back();
}

SourceFile
SourceManager::getFile(SourceLocation Loc) const {
  if (!Loc.isValid()) return SourceFile{};

  for (SourceFile const& X : Entries) {
    if (X.hasLoc(Loc)) return X;
  }
  return SourceFile{};
}

#if 0 // TODO remove
SourceFileId
SourceManager::getFileId(SourceLocation Loc) const {
  unsigned I = 0;
  for (SourceFile const& X : Entries) {
    ++I;
    if (X.hasLoc(Loc)) return SourceFileId{I};
  }
  return SourceFileId{};
}
#endif

SourceFile
SourceManager::getOrCreateExternal(uintptr_t RawEncoding,
                                   llvm::StringRef Buffer,
                                   llvm::StringRef Name) {
  auto itr = ExternalLookup.find(RawEncoding);
  if (itr == ExternalLookup.end()) {
    SourceFile File = createEntry(Buffer, Name, RawEncoding);
    ExternalLookup.insert({RawEncoding, File});
    return File;
  }
  return (*itr).second;
}

// SourceLineTable

SourceLineTable::SourceLineTable(SourceFile File)
  : File(File)
{
  for (auto [I, Ch] : llvm::enumerate(File.Buffer))
    if (Ch == '\n')
      LineStarts.push_back(I + 1);
}

std::pair<unsigned, unsigned>
SourceLineTable::getLineAndColumn(SourceLocation Loc) const {
  unsigned Offset = Loc.getEncoding() - File.StartLoc.getEncoding();
  auto Next = llvm::upper_bound(LineStarts, Offset);
  unsigned Line = Next - LineStarts.begin();
  return {Line, Offset - *std::prev(Next) + 1};
}

SourceLocation
SourceLineTable::getLocation(unsigned Line, unsigned Column) const {
  if (Line == 0 || Line > LineStarts.size() || Column == 0)
    return {};
  size_t Offset = size_t(LineStarts[Line - 1]) + Column - 1;
  size_t LineEnd = Line < LineStarts.size() ? LineStarts[Line]
                                            : File.Buffer.size();
  if (Offset >= LineEnd)
    return {};
  return File.StartLoc.getLocWithOffset(Offset);
}

// FullSourceLocation

SourceLineContext
FullSourceLocation::getLineContext() const {
  assert(isValid() && "expecting valid source location");
  // NOTE: Consider caching each SourceLineTable in SourceManager.
  //       Right now we don't expect large files.
  auto [Line, OneBasedColumn] = SourceLineTable(File).getLineAndColumn(Loc);
  unsigned Column = OneBasedColumn - 1;
  unsigned LineStart = Loc.getEncoding() - File.StartLoc.getEncoding() - Column;
  llvm::StringRef LineRange = File.Buffer.drop_front(LineStart)
    .take_until([](char Ch) { return Ch == '\n' || Ch == '\r'; });
  return SourceLineContext{File.Name, LineRange, Column, Line};
}

}

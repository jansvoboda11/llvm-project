//===- ModuleMapFile.h - Parsing and representation -------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LEX_MODULEMAPFILE_H
#define LLVM_CLANG_LEX_MODULEMAPFILE_H

#include "clang/Basic/LLVM.h"
// TODO: Consider moving ModuleId to another header, parsing a modulemap file is
//   intended to not depend on anything about the clang::Module class.
#include "clang/Basic/Module.h"
#include "clang/Basic/SourceLocation.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace clang {

class DiagnosticsEngine;
class SourceManager;

namespace modulemap {

/// A location in a module map file, as an offset from the start of the file.
///
/// The parsed representation of a module map file doesn't depend on the
/// SourceManager it is used with, so that it can be shared between compiler
/// instances. Each instance turns a \c Loc into a \c SourceLocation in its own
/// FileID for the module map file with \c ModuleMapFile::getLoc().
class Loc {
  static constexpr uint32_t InvalidOffset = ~uint32_t(0);
  uint32_t Offset = InvalidOffset;

public:
  Loc() = default;
  explicit Loc(uint32_t Offset) : Offset(Offset) {}

  bool isValid() const { return Offset != InvalidOffset; }
  bool isInvalid() const { return !isValid(); }
  uint32_t getOffset() const {
    assert(isValid() && "invalid module map location");
    return Offset;
  }

  friend bool operator==(Loc A, Loc B) { return A.Offset == B.Offset; }
  friend bool operator!=(Loc A, Loc B) { return A.Offset != B.Offset; }
};

/// A range of module map locations, used as a diagnostic argument.
struct LocRange {
  Loc Begin, End;
  LocRange() = default;
  explicit LocRange(Loc L) : Begin(L), End(L) {}
  LocRange(Loc B, Loc E) : Begin(B), End(E) {}
};

/// A module-id as written in a module map file, with the location of each
/// component.
using ModuleId = SmallVector<std::pair<std::string, Loc>, 2>;

struct ExportDecl;

/// All declarations that can appear in a `module` declaration.
using Decl =
    std::variant<struct RequiresDecl, struct HeaderDecl, struct UmbrellaDirDecl,
                 struct ModuleDecl, struct ExcludeDecl, struct ExportDecl,
                 struct ExportAsDecl, struct ExternModuleDecl, struct UseDecl,
                 struct LinkDecl, struct ConfigMacrosDecl, struct ConflictDecl>;

struct RequiresFeature {
  StringRef Feature;
  Loc Location;
  bool RequiredState = true; /// False if preceded by '!'.
};

struct RequiresDecl {
  Loc Location;
  std::vector<RequiresFeature> Features;
};

struct HeaderDecl {
  StringRef Path;
  Loc Location;
  Loc PathLoc;
  std::optional<int64_t> Size;
  std::optional<int64_t> MTime;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Private : 1;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Textual : 1;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Umbrella : 1;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Excluded : 1;
};

struct UmbrellaDirDecl {
  StringRef Path;
  Loc Location;
};

struct ModuleDecl {
  ModuleId Id;
  Loc Location; /// Points to the first keyword in the decl.
  ModuleAttributes Attrs;
  std::vector<Decl> Decls;

  LLVM_PREFERRED_TYPE(bool)
  unsigned Explicit : 1;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Framework : 1;
};

struct ExcludeDecl {
  Loc Location;
  StringRef Module;
};

struct ExportDecl {
  ModuleId Id;
  Loc Location;
  bool Wildcard; /// True if the last element of the ModuleId is '*'.
};

struct ExportAsDecl {
  Loc Location;
  ModuleId Id;
};

struct ExternModuleDecl {
  Loc Location;
  ModuleId Id;
  StringRef Path;
};

struct UseDecl {
  Loc Location;
  ModuleId Id;
};

struct LinkDecl {
  StringRef Library;
  Loc Location;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Framework : 1;
};

struct ConfigMacrosDecl {
  std::vector<StringRef> Macros;
  Loc Location;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Exhaustive : 1;
};

struct ConflictDecl {
  Loc Location;
  ModuleId Id;
  StringRef Message;
};

using TopLevelDecl = std::variant<ModuleDecl, ExternModuleDecl>;

/// A diagnostic reported while parsing a module map file. Parsing doesn't
/// report diagnostics directly, so that its result can be shared between
/// compiler instances, each of which replays the diagnostics.
struct RecordedDiagnostic {
  /// An argument of the diagnostic. Only these kinds of arguments can be
  /// replayed; see \c RecordedDiagnosticBuilder.
  using Arg = std::variant<std::string, int, unsigned, LocRange>;

  unsigned DiagID;
  Loc Location;
  SmallVector<Arg, 2> Args;
};

/// The headers, umbrella headers and umbrella directories declared by a parsed
/// module map file, as needed for the indices used by lazy module map loading
/// to find the modules that may own a header. Only depends on the parsed
/// contents, so it's computed once for shared contents.
struct ParsedHeaderIndexData {
  struct HeaderName {
    /// The file name of a header, normalized by \c normalizeHeaderIndexKey().
    std::string Key;
    /// The StringMap hash of \c Key.
    uint32_t KeyHash;
    /// The name of the top-level module that declares the header.
    StringRef TopLevelModule;
  };
  struct UmbrellaPath {
    /// The umbrella directory, or the directory of the umbrella header, as
    /// written (relative to the module map's home directory, or its `Headers`
    /// subdirectory for frameworks).
    StringRef Path;
    /// Whether the top-level module is a framework module.
    bool Framework;
    /// The name of the top-level module that declares it.
    StringRef TopLevelModule;
  };

  /// In declaration order.
  std::vector<HeaderName> HeaderNames;
  /// In declaration order.
  std::vector<UmbrellaPath> UmbrellaPaths;
};

/// Normalize a path used as a key in the indices of parsed headers. Headers
/// are matched by file name rather than by file, so ignore case (the file
/// system may be case-insensitive) and dots. Over-approximating only loads
/// additional modules; the owner of a header is still determined by
/// FileEntry.
void normalizeHeaderIndexKey(SmallVectorImpl<char> &Path);

/// The result of parsing a module map buffer.
///
/// It depends only on the contents of the buffer (and the offset at which
/// parsing started), not on the SourceManager, FileManager or
/// DiagnosticsEngine of a compiler instance, so it can be shared between
/// compiler instances. All locations are offsets from the start of the buffer.
/// All StringRefs point into \c getBuffer().
struct ParsedModuleMapContents {
  /// If set, the copy of the parsed buffer that StringRefs point into.
  /// Otherwise, they point into the buffer passed to \c parseModuleMapContents,
  /// which must outlive this object.
  std::unique_ptr<llvm::MemoryBuffer> OwnedBuffer;

  /// The offset at which parsing started.
  uint32_t StartOffset = 0;

  /// The offset at which parsing stopped: the end of the buffer or the
  /// location of `#pragma clang module contents`.
  uint32_t EndOffset = 0;

  /// Whether parsing failed. The declarations aren't usable in that case, but
  /// the diagnostics still need to be reported.
  bool Failed = false;

  std::vector<TopLevelDecl> Decls;

  /// Diagnostics reported while parsing, in order.
  std::vector<RecordedDiagnostic> Diagnostics;

  /// Set by \c computeHeaderIndexData().
  std::optional<ParsedHeaderIndexData> HeaderIndex;
};

/// Compute \c Contents.HeaderIndex, if it isn't already.
void computeHeaderIndexData(ParsedModuleMapContents &Contents);

/// Parse \p Buffer starting at \p StartOffset into an in memory representation
/// that is independent of any compiler instance.
///
/// \param CopyBuffer Whether to make the result own a copy of \p Buffer, so
///        that it doesn't depend on the lifetime of \p Buffer.
std::unique_ptr<ParsedModuleMapContents>
parseModuleMapContents(llvm::MemoryBufferRef Buffer, unsigned StartOffset,
                       bool CopyBuffer);

/// Represents a module map file parsed in a compiler instance: the parsed
/// contents (possibly shared with other compiler instances) together with the
/// FileID and the other properties the module map file was parsed with in
/// this instance.
struct ModuleMapFile {
  /// The parsed contents. Not owned.
  const ParsedModuleMapContents *Contents = nullptr;

  /// The FileID used to parse this module map. This is always a local ID.
  FileID ID;

  /// The location of the start of \c ID.
  SourceLocation FileStart;

  /// The directory in which the module map was discovered. Declarations in
  /// the module map are relative to this directory.
  OptionalDirectoryEntryRef Dir;

  bool IsSystem = false;
  bool ImplicitlyDiscovered = false;

  ModuleMapFile(const ParsedModuleMapContents &Contents, FileID ID,
                SourceLocation FileStart, DirectoryEntryRef Dir, bool IsSystem,
                bool ImplicitlyDiscovered)
      : Contents(&Contents), ID(ID), FileStart(FileStart), Dir(Dir),
        IsSystem(IsSystem), ImplicitlyDiscovered(ImplicitlyDiscovered) {}

  ArrayRef<TopLevelDecl> decls() const { return Contents->Decls; }

  /// Turn a module map location into a SourceLocation in \c ID.
  SourceLocation getLoc(Loc L) const {
    if (L.isInvalid())
      return SourceLocation();
    return FileStart.getLocWithOffset(L.getOffset());
  }

  /// Beginning of the parsed contents, used for moduleMapFileRead callback.
  SourceLocation getStart() const {
    return FileStart.getLocWithOffset(Contents->StartOffset);
  }

  /// Turn a module-id as written into a clang::ModuleId.
  clang::ModuleId getModuleId(const modulemap::ModuleId &Id) const;

  /// Report the diagnostics recorded while parsing the contents.
  void reportDiagnostics(DiagnosticsEngine &Diags) const;

  void dump(llvm::raw_ostream &out) const;
};

} // namespace modulemap
} // namespace clang

#endif

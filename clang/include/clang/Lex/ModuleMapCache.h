//===- ModuleMapCache.h - Module maps shared between instances --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LEX_MODULEMAPCACHE_H
#define LLVM_CLANG_LEX_MODULEMAPCACHE_H

#include "clang/Basic/LLVM.h"
#include "clang/Lex/ModuleMapFile.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <memory>

namespace clang {

/// A thread-safe cache of parsed module map files that can be shared between
/// compiler instances (e.g. all instances of a dependency scanning service).
///
/// Parsing a module map file only depends on its contents, so entries are
/// keyed by the contents of the buffer. Entries are immutable and live as long
/// as the cache. Each compiler instance still creates its own FileID for each
/// module map file, turns the offsets in the parsed representation into its
/// own SourceLocations, and reports the recorded diagnostics itself.
class ModuleMapCache {
public:
  /// \param Hash The hash function used for the contents. Only meant to be
  ///        overridden by tests; entries are always compared by contents.
  explicit ModuleMapCache(uint64_t (*Hash)(StringRef) = nullptr);
  ~ModuleMapCache();

  ModuleMapCache(const ModuleMapCache &) = delete;
  ModuleMapCache &operator=(const ModuleMapCache &) = delete;

  /// Get the result of parsing \p Buffer from its start, parsing it if there's
  /// no entry for the same contents yet. The result lives as long as the
  /// cache.
  ///
  /// Concurrent callers that miss on the same contents may all parse it; the
  /// first result to be inserted wins and the others are discarded.
  const modulemap::ParsedModuleMapContents &
  getOrParse(llvm::MemoryBufferRef Buffer);

private:
  struct Shard;
  uint64_t (*Hash)(StringRef);
  std::unique_ptr<Shard[]> Shards;
};

} // namespace clang

#endif // LLVM_CLANG_LEX_MODULEMAPCACHE_H

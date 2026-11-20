//===- ModuleMapCache.cpp - Module maps shared between instances ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Lex/ModuleMapCache.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/xxhash.h"

#include <mutex>

using namespace clang;

#define DEBUG_TYPE "modulemap"

ALWAYS_ENABLED_STATISTIC(NumModuleMapCacheHits,
                         "Number of module map files found in the shared "
                         "module map cache");
ALWAYS_ENABLED_STATISTIC(NumModuleMapCacheMisses,
                         "Number of module map files parsed and added to the "
                         "shared module map cache");
ALWAYS_ENABLED_STATISTIC(NumModuleMapCacheDuplicateParses,
                         "Number of module map file parses discarded because "
                         "another thread added the same contents first");

namespace {
constexpr unsigned NumShards = 32;

uint64_t defaultHash(StringRef Contents) { return llvm::xxh3_64bits(Contents); }

bool hasContents(const modulemap::ParsedModuleMapContents &Entry,
                 StringRef Contents) {
  return Entry.OwnedBuffer->getBuffer() == Contents;
}
} // namespace

struct ModuleMapCache::Shard {
  std::mutex Lock;
  /// Entries by the hash of their contents.
  llvm::DenseMap<
      uint64_t,
      SmallVector<std::unique_ptr<modulemap::ParsedModuleMapContents>, 1>>
      Entries;

  const modulemap::ParsedModuleMapContents *find(uint64_t Key,
                                                 StringRef Contents) {
    auto It = Entries.find(Key);
    if (It == Entries.end())
      return nullptr;
    for (const auto &Entry : It->second)
      if (hasContents(*Entry, Contents))
        return Entry.get();
    return nullptr;
  }
};

ModuleMapCache::ModuleMapCache(uint64_t (*Hash)(StringRef))
    : Hash(Hash ? Hash : defaultHash), Shards(new Shard[NumShards]) {}

ModuleMapCache::~ModuleMapCache() = default;

const modulemap::ParsedModuleMapContents &
ModuleMapCache::getOrParse(llvm::MemoryBufferRef Buffer) {
  StringRef Contents = Buffer.getBuffer();
  uint64_t Key = Hash(Contents);
  Shard &S = Shards[Key % NumShards];

  {
    std::lock_guard<std::mutex> Guard(S.Lock);
    if (const auto *Entry = S.find(Key, Contents)) {
      ++NumModuleMapCacheHits;
      return *Entry;
    }
  }

  // Parse without holding the lock. Parsing doesn't depend on the cache, so
  // racing threads can't deadlock; at worst they parse the same contents
  // more than once.
  std::unique_ptr<modulemap::ParsedModuleMapContents> Parsed =
      modulemap::parseModuleMapContents(Buffer, /*StartOffset=*/0,
                                        /*CopyBuffer=*/true);
  // Entries are immutable once they're shared, so compute everything that
  // instances may need from them now.
  if (!Parsed->Failed)
    modulemap::computeHeaderIndexData(*Parsed);

  std::lock_guard<std::mutex> Guard(S.Lock);
  if (const auto *Entry = S.find(Key, Contents)) {
    ++NumModuleMapCacheDuplicateParses;
    return *Entry;
  }
  ++NumModuleMapCacheMisses;
  auto &Bucket = S.Entries[Key];
  Bucket.push_back(std::move(Parsed));
  return *Bucket.back();
}

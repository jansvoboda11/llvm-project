//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/CAS/FileSystemCache.h"
#include "llvm/CAS/ObjectStore.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"
#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace llvm;
using namespace llvm::cas;

namespace {

// FileSystemCache::makeDirectory()/makeFile()/makeSymlink() are documented
// as "Thread-safe; takes a lock on Parent's mutex", and the class is
// introduced as an "in-memory, thread-safe cache". This test exercises that
// documented contract directly: many threads race to populate the same
// FileSystemCache under a single shared parent directory, including threads
// that try to create the *same* path concurrently (to probe the
// find-or-create dedup logic under contention), and threads that each
// create their own distinct paths (to probe for lost/dropped entries).
//
// The whole scenario is repeated several times (with a fresh cache each
// time) and all threads are released together via a shared atomic flag, to
// maximize the chance of actually overlapping the racing operations rather
// than incidentally serializing them behind thread-creation overhead.
static void runConcurrentMakeDirectoryAndMakeFile(ObjectRef Blob) {
  FileSystemCache Cache;
  StringRef Separator = get_separator(Cache.getPathStyle());
  FileSystemCache::DirectoryEntry &Root = Cache.getRoot(Separator);

  constexpr int NumThreads = 16;
  constexpr int NumSharedDirs = 4;
  constexpr int NumUniqueFilesPerThread = 25;

  // Every thread races to create each of these directories; all threads
  // racing on the same name must end up agreeing on a single DirectoryEntry.
  std::vector<std::string> SharedNames;
  for (int S = 0; S < NumSharedDirs; ++S)
    SharedNames.push_back((Separator + "shared" + Twine(S)).str());

  std::vector<std::vector<FileSystemCache::DirectoryEntry *>> SharedResults(
      NumThreads,
      std::vector<FileSystemCache::DirectoryEntry *>(NumSharedDirs, nullptr));

  std::atomic<int> ReadyCount{0};
  std::atomic<bool> Start{false};

  std::vector<std::thread> Threads;
  for (int T = 0; T < NumThreads; ++T) {
    Threads.emplace_back([&, T] {
      ++ReadyCount;
      while (!Start.load(std::memory_order_acquire))
        ;

      for (int S = 0; S < NumSharedDirs; ++S)
        SharedResults[T][S] = &Cache.makeDirectory(Root, SharedNames[S]);

      for (int U = 0; U < NumUniqueFilesPerThread; ++U) {
        std::string Name =
            (Separator + "thread" + Twine(T) + "_" + Twine(U)).str();
        Cache.makeFile(Root, Name, Blob, /*Size=*/7, /*IsExecutable=*/false);
      }
    });
  }

  // Wait for all threads to be spun up and spinning on Start, then release
  // them together so the racing operations actually overlap.
  while (ReadyCount.load(std::memory_order_acquire) != NumThreads)
    ;
  Start.store(true, std::memory_order_release);

  for (std::thread &Th : Threads)
    Th.join();

  // All threads racing to create the same directory should have been handed
  // back the exact same DirectoryEntry -- no duplicate/conflicting nodes.
  for (int S = 0; S < NumSharedDirs; ++S) {
    for (int T = 1; T < NumThreads; ++T)
      EXPECT_EQ(SharedResults[0][S], SharedResults[T][S]);
    EXPECT_TRUE(SharedResults[0][S]->isDirectory());
  }

  // No entries lost: every thread's uniquely-named files must be present.
  for (int T = 0; T < NumThreads; ++T) {
    for (int U = 0; U < NumUniqueFilesPerThread; ++U) {
      std::string Name = ("thread" + Twine(T) + "_" + Twine(U)).str();
      FileSystemCache::DirectoryEntry *Entry = Root.asDirectory().lookup(Name);
      ASSERT_TRUE(Entry) << "missing entry: " << Name;
      EXPECT_TRUE(Entry->isFile());
    }
  }

  // No phantom/duplicate entries: the directory should contain exactly the
  // shared directories plus each thread's unique files.
  SmallVector<FileSystemCache::DirectoryEntry *> Entries;
  Root.asDirectory().getKnownEntries(Entries);
  EXPECT_EQ(Entries.size(),
            static_cast<size_t>(NumSharedDirs +
                                NumThreads * NumUniqueFilesPerThread));
}

TEST(FileSystemCacheTest, ConcurrentMakeDirectoryAndMakeFile) {
  std::unique_ptr<ObjectStore> CAS = createInMemoryCAS();
  ObjectRef Blob = cantFail(CAS->storeFromString({}, "content"));

  constexpr int NumTrials = 20;
  for (int I = 0; I < NumTrials; ++I)
    runConcurrentMakeDirectoryAndMakeFile(Blob);
}

} // namespace

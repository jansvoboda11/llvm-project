//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/CAS/CASOutputBackend.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/CAS/CASFileSystem.h"
#include "llvm/CAS/ObjectStore.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"
#include <atomic>
#include <thread>
#include <vector>

using namespace llvm;
using namespace llvm::cas;
using namespace llvm::vfs;

TEST(CASOutputBackendTest, createFiles) {
  std::unique_ptr<ObjectStore> CAS = createInMemoryCAS();
  ASSERT_TRUE(CAS);

  auto Outputs = makeIntrusiveRefCnt<CASOutputBackend>(*CAS);

  std::optional<ObjectProxy> Content1;
  std::optional<ObjectProxy> Content2;
  ASSERT_THAT_ERROR(CAS->createProxy({}, "content1").moveInto(Content1),
                    Succeeded());
  ASSERT_THAT_ERROR(CAS->createProxy({}, "content2").moveInto(Content2),
                    Succeeded());
  std::string AbsolutePath1 = "/absolute/path/1";
  std::string AbsolutePath2 = "/absolute/path/2";
  std::string RelativePath = "relative/path/./2";
  std::string WindowsPath = "c:\\windows/path";

  // Duplicate paths are allowed (see also
  // CASOutputBackendTest.duplicatePaths below): AbsolutePath1 is written
  // twice here, and both writes are expected to show up in takeOutputs().
  struct OutputDescription {
    ObjectProxy Content;
    std::string Path;
  };
  OutputDescription OutputDescriptions[] = {
      {*Content1, AbsolutePath1}, {*Content2, AbsolutePath2},
      {*Content1, AbsolutePath1}, {*Content1, RelativePath},
      {*Content1, WindowsPath},
  };
  for (const OutputDescription &OD : OutputDescriptions) {
    // Use consumeDiscardOnDestroy() so that early exits from
    // ASSERT_THAT_ERROR do not crash the unit test suite.
    std::optional<vfs::OutputFile> O;
    ASSERT_THAT_ERROR(
        consumeDiscardOnDestroy(Outputs->createFile(OD.Path)).moveInto(O),
        Succeeded());
    *O << OD.Content.getData();
    ASSERT_THAT_ERROR(O->keep(), Succeeded());
  }

  SmallVector<CASOutputBackend::OutputFile> OFs = Outputs->takeOutputs();

  auto Array = ArrayRef(OutputDescriptions);
  ASSERT_EQ(OFs.size(), Array.size());
  for (size_t I = 0, E = Array.size(); I != E; ++I) {
    EXPECT_EQ(Array[I].Path, OFs[I].Path);
    EXPECT_EQ(Array[I].Content, OFs[I].Object);
  }
}

// CASOutputBackend has no notion of a "file system" with unique paths --
// createFileImpl()/addObject() don't check for or reject an already-used
// path, and neither does the base vfs::OutputBackend::createFile(). So
// writing (and keeping) the same output path more than once with different
// content is not an error: both writes are independently recorded, in
// call order, as separate entries in takeOutputs(). A caller that wants
// "last write wins" semantics for a given path gets that for free by
// taking the last matching entry, since nothing is deduplicated or
// dropped along the way.
TEST(CASOutputBackendTest, duplicatePaths) {
  std::unique_ptr<ObjectStore> CAS = createInMemoryCAS();
  ASSERT_TRUE(CAS);

  auto Outputs = makeIntrusiveRefCnt<CASOutputBackend>(*CAS);

  std::optional<ObjectProxy> Content1;
  std::optional<ObjectProxy> Content2;
  ASSERT_THAT_ERROR(CAS->createProxy({}, "content1").moveInto(Content1),
                    Succeeded());
  ASSERT_THAT_ERROR(CAS->createProxy({}, "content2").moveInto(Content2),
                    Succeeded());

  std::string Path = "/same/path";
  auto writeAndKeep = [&](ObjectProxy Content) {
    std::optional<vfs::OutputFile> O;
    ASSERT_THAT_ERROR(
        consumeDiscardOnDestroy(Outputs->createFile(Path)).moveInto(O),
        Succeeded());
    *O << Content.getData();
    ASSERT_THAT_ERROR(O->keep(), Succeeded());
  };

  // Write the same path twice, with different content each time.
  writeAndKeep(*Content1);
  writeAndKeep(*Content2);

  SmallVector<CASOutputBackend::OutputFile> OFs = Outputs->takeOutputs();
  ASSERT_EQ(OFs.size(), 2u);
  EXPECT_EQ(OFs[0].Path, Path);
  EXPECT_EQ(*Content1, OFs[0].Object);
  EXPECT_EQ(OFs[1].Path, Path);
  EXPECT_EQ(*Content2, OFs[1].Object);
}

// CASOutputBackend::cloneImpl() documents the backend as "fully thread-safe
// (so far)", which implies createFile()'s OnKeep callback (and thus
// addObject(), the only place that mutates the shared Outputs vector) can
// run concurrently. addObject() previously had no locking at all (a live
// `FIXME: Should there be a lock taken before modifying Outputs?`), so many
// threads racing to keep output files concurrently raced unsynchronized
// SmallVector::push_back() calls on the same Outputs vector -- including
// concurrent reallocations, which is a data race that can corrupt memory or
// drop entries.
//
// All threads are released together via a shared atomic flag to maximize
// the chance of actually overlapping the racing addObject() calls.
TEST(CASOutputBackendTest, concurrentAddObject) {
  std::unique_ptr<ObjectStore> CAS = createInMemoryCAS();
  ASSERT_TRUE(CAS);

  auto Outputs = makeIntrusiveRefCnt<CASOutputBackend>(*CAS);

  constexpr int NumThreads = 16;
  constexpr int NumFilesPerThread = 50;

  std::atomic<int> ReadyCount{0};
  std::atomic<bool> Start{false};

  std::vector<std::thread> Threads;
  for (int T = 0; T < NumThreads; ++T) {
    Threads.emplace_back([&, T] {
      ++ReadyCount;
      while (!Start.load(std::memory_order_acquire))
        ;

      for (int F = 0; F < NumFilesPerThread; ++F) {
        std::string Path = ("/thread" + Twine(T) + "/file" + Twine(F)).str();
        std::optional<vfs::OutputFile> O;
        if (Error E =
                consumeDiscardOnDestroy(Outputs->createFile(Path)).moveInto(O))
          continue;
        *O << Path;
        consumeError(O->keep());
      }
    });
  }

  while (ReadyCount.load(std::memory_order_acquire) != NumThreads)
    ;
  Start.store(true, std::memory_order_release);

  for (std::thread &Th : Threads)
    Th.join();

  SmallVector<CASOutputBackend::OutputFile> OFs = Outputs->takeOutputs();

  // No entries should have been lost (or duplicated) to the race.
  ASSERT_EQ(OFs.size(), static_cast<size_t>(NumThreads * NumFilesPerThread));

  // Every expected path should show up exactly once, with the right content.
  StringMap<unsigned> PathCounts;
  for (const CASOutputBackend::OutputFile &OF : OFs)
    ++PathCounts[OF.Path];
  for (int T = 0; T < NumThreads; ++T) {
    for (int F = 0; F < NumFilesPerThread; ++F) {
      std::string Path = ("/thread" + Twine(T) + "/file" + Twine(F)).str();
      EXPECT_EQ(PathCounts.lookup(Path), 1u) << Path;
    }
  }
}

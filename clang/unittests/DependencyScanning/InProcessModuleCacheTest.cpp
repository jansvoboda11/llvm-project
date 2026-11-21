#include "clang/DependencyScanning/InProcessModuleCache.h"

#include "clang/Basic/AtomicLineLogger.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Testing/Support/Error.h"

#include "gtest/gtest.h"

#include <chrono>
#include <thread>

using namespace clang;
using namespace clang::dependencies;

TEST(InProcessModuleCache, ReadWriteInvalidation) {
  ModuleCacheEntries Entries;
  AtomicLineLogger Logger;
  std::shared_ptr<ModuleCache> ModCache =
      makeInProcessModuleCache(Entries, Logger);

  int FD;
  llvm::SmallString<256> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("M", "pcm", FD, Path));

  {
    llvm::raw_fd_ostream OS(FD, /*shouldClose=*/true);
    OS << "original\n";
  }

  off_t Size;
  time_t ModTime;
  std::unique_ptr<llvm::MemoryBuffer> Buf;
  ASSERT_THAT_ERROR(ModCache->read(Path, Size, ModTime).moveInto(Buf),
                    llvm::Succeeded());
  EXPECT_EQ(Buf->getBuffer(), "original\n");

  auto NewBuf = llvm::MemoryBuffer::getMemBufferCopy("modified\n", Path);
  ASSERT_EQ(ModCache->write(Path, std::move(NewBuf), Size, ModTime).getError(),
            std::error_code{});

  // Writing a new buffer should not invalidate the previously-read buffer.
  EXPECT_EQ(Buf->getBuffer(), "original\n");
}

TEST(InProcessModuleCache, ReadReadInvalidation) {
  ModuleCacheEntries Entries;
  AtomicLineLogger Logger;
  std::shared_ptr<ModuleCache> ModCache =
      makeInProcessModuleCache(Entries, Logger);

  int FD;
  llvm::SmallString<256> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("M", "pcm", FD, Path));

  {
    llvm::raw_fd_ostream OS(FD, /*shouldClose=*/true);
    OS << "original\n";
  }

  off_t Size1;
  time_t ModTime1;
  std::unique_ptr<llvm::MemoryBuffer> Buf1;
  ASSERT_THAT_ERROR(ModCache->read(Path, Size1, ModTime1).moveInto(Buf1),
                    llvm::Succeeded());
  EXPECT_EQ(Buf1->getBuffer(), "original\n");

  off_t Size2;
  time_t ModTime2;
  std::unique_ptr<llvm::MemoryBuffer> Buf2;
  ASSERT_THAT_ERROR(ModCache->read(Path, Size2, ModTime2).moveInto(Buf2),
                    llvm::Succeeded());
  EXPECT_EQ(Buf2->getBuffer(), "original\n");

  // Subsequent reads should not invalidate previous reads.
  EXPECT_EQ(Buf1->getBuffer(), "original\n");
  // All read buffers should point to the same memory.
  EXPECT_EQ(Buf1->getBuffer().begin(), Buf2->getBuffer().begin());
  EXPECT_EQ(Buf1->getBuffer().end(), Buf2->getBuffer().end());
}

TEST(InProcessModuleCache, WriteReturnsSharedBuffer) {
  ModuleCacheEntries Entries;
  AtomicLineLogger Logger;
  std::shared_ptr<ModuleCache> ModCache =
      makeInProcessModuleCache(Entries, Logger);

  llvm::SmallString<256> Path;
  llvm::sys::fs::createUniquePath("M-%%%%%%.pcm", Path, /*MakeAbsolute=*/true);

  auto Given = llvm::MemoryBuffer::getMemBuffer("contents\n", Path);
  const char *GivenBufStart = Given->getBufferStart();

  off_t Size;
  time_t ModTime;
  auto WrittenOrErr = ModCache->write(Path, std::move(Given), Size, ModTime);
  ASSERT_EQ(WrittenOrErr.getError(), std::error_code{});
  auto Written = std::move(*WrittenOrErr);
  ASSERT_TRUE(Written);
  EXPECT_EQ(Written->getBuffer(), "contents\n");
  // Written buffers share the memory of the given buffer.
  EXPECT_EQ(Written->getBufferStart(), GivenBufStart);

  // Read buffers share the memory of the written buffer.
  std::unique_ptr<llvm::MemoryBuffer> Read;
  ASSERT_THAT_ERROR(ModCache->read(Path, Size, ModTime).moveInto(Read),
                    llvm::Succeeded());
  EXPECT_EQ(Read->getBufferStart(), Written->getBufferStart());

  // Repeatedly-read buffers share the memory of the buffer written first.
  auto RewrittenOrErr = ModCache->write(
      Path, llvm::MemoryBuffer::getMemBufferCopy("contents\n", Path), Size,
      ModTime);
  ASSERT_EQ(RewrittenOrErr.getError(), std::error_code{});
  ASSERT_TRUE(*RewrittenOrErr);
  EXPECT_EQ((*RewrittenOrErr)->getBufferStart(), Written->getBufferStart());
}

TEST(InProcessModuleCache, FlushInBackground) {
  AtomicLineLogger Logger;
  ModuleCacheEntries Entries;
  Entries.startBackgroundFlushing(Logger);
  std::shared_ptr<ModuleCache> ModCache =
      makeInProcessModuleCache(Entries, Logger);

  llvm::SmallString<256> Dir;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("cache", Dir));
  llvm::SmallString<256> Path(Dir);
  llvm::sys::path::append(Path, "M.pcm");

  // Large enough for the buffer to be memory-mapped when read back.
  std::string Contents(1024 * 1024, 'm');
  off_t Size;
  time_t WrittenModTime;
  auto WrittenOrErr = ModCache->write(
      Path, llvm::MemoryBuffer::getMemBufferCopy(Contents, Path), Size,
      WrittenModTime);
  ASSERT_EQ(WrittenOrErr.getError(), std::error_code{});
  std::unique_ptr<llvm::MemoryBuffer> Written = std::move(*WrittenOrErr);

  // Nothing guarantees the background thread gets scheduled before we stop it,
  // and stopping leaves unflushed PCMs behind. Wait until it swaps in the
  // memory-mapped buffer, which happens after the PCM appears on disk.
  auto IsFlushed = [&] {
    off_t ReadSize;
    time_t ReadModTime;
    auto Read = ModCache->read(Path, ReadSize, ReadModTime);
    if (!Read) {
      llvm::consumeError(Read.takeError());
      return false;
    }
    return (*Read)->getBufferKind() == llvm::MemoryBuffer::MemoryBuffer_MMap;
  };
  auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!IsFlushed() && std::chrono::steady_clock::now() < Deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

  Entries.stopBackgroundFlushing();

  // The PCM got written to disk without an explicit flush.
  EXPECT_TRUE(llvm::sys::fs::exists(Path));

  // Flushing should not invalidate the previously-returned buffer.
  EXPECT_EQ(Written->getBuffer(), Contents);

  // The flushed PCM is now memory-mapped from disk, with the same metadata.
  time_t ModTime;
  std::unique_ptr<llvm::MemoryBuffer> Read;
  ASSERT_THAT_ERROR(ModCache->read(Path, Size, ModTime).moveInto(Read),
                    llvm::Succeeded());
  EXPECT_EQ(Read->getBuffer(), Contents);
  EXPECT_EQ(Read->getBufferKind(), llvm::MemoryBuffer::MemoryBuffer_MMap);
  EXPECT_EQ(Size, off_t(Contents.size()));
  EXPECT_EQ(ModTime, WrittenModTime);

  // Writing the same contents again keeps the PCM flushed.
  ASSERT_EQ(ModCache
                ->write(Path,
                        llvm::MemoryBuffer::getMemBufferCopy(Contents, Path),
                        Size, ModTime)
                .getError(),
            std::error_code{});
  EXPECT_EQ(ModTime, WrittenModTime);

  llvm::sys::fs::remove_directories(Dir);
}

TEST(InProcessModuleCache, WriteAfterReadChangesVersion) {
  ModuleCacheEntries Entries;
  AtomicLineLogger Logger;
  std::shared_ptr<ModuleCache> Reader =
      makeInProcessModuleCache(Entries, Logger);
  std::shared_ptr<ModuleCache> Builder =
      makeInProcessModuleCache(Entries, Logger);

  int FD;
  llvm::SmallString<256> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("M", "pcm", FD, Path));
  llvm::scope_exit RemoveFile([&] { llvm::sys::fs::remove(Path); });
  {
    llvm::raw_fd_ostream OS(FD, /*shouldClose=*/true);
    OS << "stale\n";
  }

  off_t StaleSize;
  time_t StaleModTime;
  std::unique_ptr<llvm::MemoryBuffer> Stale;
  ASSERT_THAT_ERROR(Reader->read(Path, StaleSize, StaleModTime).moveInto(Stale),
                    llvm::Succeeded());

  // A rebuild of the same size within the same second as the PCM on disk
  // still needs to be told apart from it by readers that dropped the latter.
  off_t Size;
  time_t ModTime;
  auto Written = Builder->write(
      Path, llvm::MemoryBuffer::getMemBufferCopy("fresh\n", Path), Size,
      ModTime);
  ASSERT_EQ(Written.getError(), std::error_code{});
  EXPECT_EQ(Size, StaleSize);
  EXPECT_NE(ModTime, StaleModTime);

  std::unique_ptr<llvm::MemoryBuffer> Fresh;
  off_t ReadSize;
  time_t ReadModTime;
  ASSERT_THAT_ERROR(Reader->read(Path, ReadSize, ReadModTime).moveInto(Fresh),
                    llvm::Succeeded());
  EXPECT_EQ(Fresh->getBuffer(), "fresh\n");
  EXPECT_EQ(ReadSize, Size);
  EXPECT_EQ(ReadModTime, ModTime);
}

TEST(InProcessModuleCache, ReadFailureIsSticky) {
  ModuleCacheEntries Entries;
  AtomicLineLogger Logger;
  std::shared_ptr<ModuleCache> First =
      makeInProcessModuleCache(Entries, Logger);
  std::shared_ptr<ModuleCache> Second =
      makeInProcessModuleCache(Entries, Logger);

  llvm::SmallString<256> Path;
  ASSERT_FALSE(
      llvm::sys::fs::getPotentiallyUniqueTempFileName("M", "pcm", Path));
  llvm::scope_exit RemoveFile([&] { llvm::sys::fs::remove(Path); });

  off_t Size;
  time_t ModTime;
  EXPECT_THAT_ERROR(First->read(Path, Size, ModTime).takeError(),
                    llvm::Failed());

  // Another process writes the PCM after it was found missing.
  {
    std::error_code EC;
    llvm::raw_fd_ostream OS(Path, EC);
    ASSERT_FALSE(EC);
    OS << "external\n";
  }

  // Everyone in this process keeps seeing it missing, so that they agree on
  // which PCMs importing it are out of date.
  EXPECT_THAT_ERROR(Second->read(Path, Size, ModTime).takeError(),
                    llvm::Failed());

  // Until it gets built in this process.
  ASSERT_EQ(Second
                ->write(Path, llvm::MemoryBuffer::getMemBufferCopy("built\n"),
                        Size, ModTime)
                .getError(),
            std::error_code{});
  std::unique_ptr<llvm::MemoryBuffer> Buf;
  ASSERT_THAT_ERROR(First->read(Path, Size, ModTime).moveInto(Buf),
                    llvm::Succeeded());
  EXPECT_EQ(Buf->getBuffer(), "built\n");
}

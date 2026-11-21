//===- InProcessModuleCache.cpp - Implicit Module Cache ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/DependencyScanning/InProcessModuleCache.h"

#include "clang/Basic/AtomicLineLogger.h"
#include "clang/Basic/Stack.h"
#include "clang/Serialization/InMemoryModuleCache.h"
#include "clang/Serialization/ModuleCache.h"
#include "llvm/Support/AdvisoryLock.h"
#include "llvm/Support/Chrono.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/IOSandbox.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/ProgramStack.h"

using namespace clang;
using namespace dependencies;

void ModuleCacheEntries::addInvalidatedPath(StringRef Path) {
#ifndef NDEBUG
  SmallString<256> Canonical(Path);
  assert(llvm::sys::path::is_absolute(Path) &&
         !llvm::sys::path::remove_dots(Canonical, /*remove_dot_dot=*/true) &&
         "invalidated paths must be spelled like ModuleDeps::DirectoryDeps");
#endif
  {
    std::lock_guard<std::mutex> Lock(InvalidatedPathsMutex);
    InvalidatedPaths.insert(Path);
  }
  AnyInvalidatedPaths.store(true, std::memory_order_release);
}

std::optional<bool>
ModuleCacheEntries::isDirectoryInvalidated(StringRef Directory) const {
  if (!ValidateAgainstInvalidatedPaths)
    return std::nullopt;
  if (!AnyInvalidatedPaths.load(std::memory_order_acquire))
    return false;
  std::lock_guard<std::mutex> Lock(InvalidatedPathsMutex);
  return InvalidatedPaths.contains(Directory);
}

bool ModuleCacheEntries::isBuilt(StringRef Filename) {
  ModuleCacheEntry *Entry;
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    auto It = Map.find(Filename);
    if (It == Map.end())
      return false;
    Entry = It->second.get();
  }
  std::lock_guard<std::mutex> Lock(Entry->Mutex);
  return Entry->State == ModuleCacheEntry::S_Written ||
         Entry->State == ModuleCacheEntry::S_Flushed;
}

bool ModuleCacheEntries::beginWaiting(uint64_t Waiter,
                                      ModuleCacheEntry &Entry) {
  std::lock_guard<std::mutex> Lock(WaitGraphMutex);
  // Follow the chain of owners waiting for other locks. Whenever a cycle is
  // about to form, the edge closing it is always the one being added: every
  // other waiter passed this check when it started waiting, and owners that
  // acquire a lock later are not waiting at that point.
  const ModuleCacheEntry *Current = &Entry;
  for (size_t Steps = 0, MaxSteps = Waiting.size() + 1; Steps != MaxSteps;
       ++Steps) {
    uint64_t Owner = Current->Owner;
    if (Owner == 0)
      break;
    if (Owner == Waiter)
      return false;
    auto It = Waiting.find(Owner);
    if (It == Waiting.end())
      break;
    Current = It->second;
  }
  Waiting[Waiter] = &Entry;
  return true;
}

void ModuleCacheEntries::endWaiting(uint64_t Waiter) {
  std::lock_guard<std::mutex> Lock(WaitGraphMutex);
  Waiting.erase(Waiter);
}

void ModuleCacheEntries::setOwner(ModuleCacheEntry &Entry, uint64_t Owner) {
  std::lock_guard<std::mutex> Lock(WaitGraphMutex);
  Entry.Owner = Owner;
}

ModuleCacheMapEntry &
ModuleCacheEntries::getOrCreateMapEntry(StringRef Filename) {
  std::lock_guard<std::mutex> Lock(Mutex);
  auto &MapEntry = *Map.try_emplace(Filename).first;
  if (!MapEntry.second)
    MapEntry.second = std::make_unique<ModuleCacheEntry>();
  return MapEntry;
}

/// Takes the build of \p Entry that has not started yet, if any.
static llvm::unique_function<void()>
takePendingBuild(ModuleCacheEntry &Entry,
                 const std::unique_lock<std::mutex> &EntryLock) {
  assert(EntryLock.owns_lock());
  llvm::unique_function<void()> Build = std::move(Entry.PendingBuild);
  Entry.PendingBuild = nullptr;
  return Build;
}

std::function<void()>
ModuleCacheEntries::deferBuild(StringRef Filename,
                               llvm::unique_function<void()> Build) {
  ModuleCacheEntry &Entry = getOrCreateEntry(Filename);
  {
    std::lock_guard<std::mutex> Lock(Entry.Mutex);
    assert(Entry.Locked && "Deferred build must own the lock");
    assert(!Entry.PendingBuild && "PCM already has a deferred build");
    Entry.PendingBuild = std::move(Build);
  }
  // Whoever started waiting for the lock already gets to run the build.
  Entry.CondVar.notify_all();

  return [this, &Entry] {
    llvm::unique_function<void()> Build;
    {
      std::unique_lock<std::mutex> Lock(Entry.Mutex);
      Build = takePendingBuild(Entry, Lock);
    }
    if (Build && !DeferredBuildsCancelled)
      Build();
    // The build (and the lock it owns) gets destroyed here.
  };
}

ModuleCacheEntries::~ModuleCacheEntries() {
  assert(!Flusher.joinable() && "Concurrent flushing was not stopped");
}

void ModuleCacheEntries::scheduleFlush(ModuleCacheMapEntry &MapEntry) {
  // We're not flushing at all, nothing to schedule.
  if (!Flusher.joinable())
    return;

  {
    std::lock_guard<std::mutex> Lock(FlushMutex);
    FlushEntries.push_back(&MapEntry);
  }
  FlushCondVar.notify_one();
}

void ModuleCacheEntries::startBackgroundFlushing(AtomicLineLogger &Logger) {
  assert(!Flusher.joinable() && "Already started concurrent flushing");
  Flusher = std::thread([this, &Logger] {
    std::unique_lock<std::mutex> PendingLock(FlushMutex);
    while (true) {
      FlushCondVar.wait(PendingLock,
                        [&] { return StopFlushing || !FlushEntries.empty(); });
      // Leave the remaining entries to flushLeftovers().
      if (StopFlushing)
        return;
      ModuleCacheMapEntry &MapEntry = *FlushEntries.front();
      FlushEntries.pop_front();
      PendingLock.unlock();
      flushEntry(MapEntry.getKey(), *MapEntry.second, Logger,
                 /*ReadBack=*/true);
      PendingLock.lock();
    }
  });
}

void ModuleCacheEntries::stopBackgroundFlushing() {
  assert(Flusher.joinable() && "Never started concurrent flushing");
  {
    std::lock_guard<std::mutex> Lock(FlushMutex);
    StopFlushing = true;
  }
  FlushCondVar.notify_one();
  Flusher.join();
}

void ModuleCacheEntries::flushLeftovers(AtomicLineLogger &Logger) {
  assert(!Flusher.joinable() && "Flushing leftovers concurrently");
  for (auto &[Name, Entry] : llvm::make_pointee_range(FlushEntries))
    flushEntry(Name, *Entry, Logger, /*ReadBack=*/false);
}

void ModuleCacheEntries::flushEntry(StringRef Path, ModuleCacheEntry &Entry,
                                    AtomicLineLogger &Logger, bool ReadBack) {
  // This is a compiler-internal output, let's bypass the sandbox.
  auto BypassSandbox = llvm::sys::sandbox::scopedDisable();

  std::shared_ptr<const llvm::MemoryBuffer> InMemoryBuffer;
  {
    std::lock_guard<std::mutex> Lock(Entry.Mutex);
    if (Entry.State != ModuleCacheEntry::S_Written)
      return;
    InMemoryBuffer = Entry.Buffer;
  }

  off_t Size;
  time_t ModTime;
  auto Written = writeImpl(Path, *InMemoryBuffer, Size, ModTime, ReadBack);
  if (!Written) {
    // Best-effort: keep the buffer in memory and let flush() try again.
    Logger.log() << "pcm_flush_failed: " << Path;
    return;
  }
  Logger.log() << "pcm_flush: " << Path;

  std::lock_guard<std::mutex> Lock(Entry.Mutex);
  // Note: We keep Entry.ModTime, since that's what readers have already seen.
  Entry.Buffer = std::move(*Written);
  Entry.State = ModuleCacheEntry::S_Flushed;
}

namespace {
/// A buffer that keeps the contents of a \c ModuleCacheEntry alive.
class SharedMemoryBuffer : public llvm::MemoryBuffer {
  std::shared_ptr<const llvm::MemoryBuffer> Underlying;

public:
  SharedMemoryBuffer(std::shared_ptr<const llvm::MemoryBuffer> Underlying)
      : Underlying(std::move(Underlying)) {
    init(this->Underlying->getBufferStart(), this->Underlying->getBufferEnd(),
         /*RequiresNullTerminator=*/false);
  }

  StringRef getBufferIdentifier() const override {
    return Underlying->getBufferIdentifier();
  }

  BufferKind getBufferKind() const override {
    return Underlying->getBufferKind();
  }
};

class ReaderWriterLock : public llvm::AdvisoryLock {
  ModuleCacheEntries &Entries;
  ModuleCacheEntry &Entry;
  /// Identifies the module cache instance (i.e. the chain of nested module
  /// compiles) this lock was requested by.
  uint64_t OwnerID;
  std::optional<unsigned> OwnedGeneration;

public:
  ReaderWriterLock(ModuleCacheEntries &Entries, ModuleCacheEntry &Entry,
                   uint64_t OwnerID)
      : Entries(Entries), Entry(Entry), OwnerID(OwnerID) {}

  Expected<bool> tryLock() override {
    std::lock_guard<std::mutex> Lock(Entry.Mutex);
    if (Entry.Locked)
      return false;
    Entry.Locked = true;
    OwnedGeneration = Entry.Generation;
    Entries.setOwner(Entry, OwnerID);
    return true;
  }

  llvm::WaitForUnlockResult
  waitForUnlockFor(std::chrono::seconds MaxSeconds) override {
    assert(!OwnedGeneration);
    auto Deadline = std::chrono::steady_clock::now() + MaxSeconds;
    std::unique_lock<std::mutex> Lock(Entry.Mutex);
    unsigned CurrentGeneration = Entry.Generation;
    // We check not only Locked, but also Generation to break the wait in case
    // of unsafeUnlock() and successful tryLock().
    auto IsUnlocked = [&] {
      return !Entry.Locked || Entry.Generation != CurrentGeneration;
    };
    while (true) {
      if (IsUnlocked())
        return llvm::WaitForUnlockResult::Success;
      // Waiting for a lock that is (transitively) waiting for us would only
      // end by timing out. Report the timeout right away. The caller reacts
      // by taking over the lock and compiling the module itself, at which
      // point the module build stack of its own chain of compiles is in
      // charge of diagnosing the cycle in the import graph.
      if (!Entries.beginWaiting(OwnerID, Entry))
        return llvm::WaitForUnlockResult::Timeout;
      // The owner of the lock has been scheduled, but did not start yet.
      // Don't wait for a thread to pick it up, run it here.
      if (auto Build = takePendingBuild(Entry, Lock)) {
        Lock.unlock();
        if (!Entries.areDeferredBuildsCancelled()) {
          // This is typically called from within a compile that has used up
          // an unknown amount of stack. Give the build a fresh one.
          llvm::runOnNewStack(DesiredStackSize, [&] {
            noteBottomOfStack(/*ForceSet=*/true);
            Build();
          });
        }
        // Destroying the build releases the lock.
        Build = nullptr;
        // Only time spent waiting for someone else counts towards the timeout.
        Deadline = std::chrono::steady_clock::now() + MaxSeconds;
        Entries.endWaiting(OwnerID);
        Lock.lock();
        continue;
      }
      if (Entries.OnWaitingForLock)
        Entries.OnWaitingForLock(true);
      bool Woken = Entry.CondVar.wait_until(
          Lock, Deadline, [&] { return IsUnlocked() || Entry.PendingBuild; });
      // Resuming may block until other threads make room for this one, and
      // the lock may change hands in the meantime. Don't let that look like
      // waiting.
      Entries.endWaiting(OwnerID);
      if (Entries.OnWaitingForLock) {
        // The threads making room might need this entry to do so.
        Lock.unlock();
        Entries.OnWaitingForLock(false);
        Lock.lock();
      }
      if (!Woken)
        return IsUnlocked() ? llvm::WaitForUnlockResult::Success
                            : llvm::WaitForUnlockResult::Timeout;
    }
  }

  std::error_code unsafeUnlock() override {
    {
      std::lock_guard<std::mutex> Lock(Entry.Mutex);
      Entry.Generation += 1;
      Entry.Locked = false;
      Entries.setOwner(Entry, 0);
    }
    Entry.CondVar.notify_all();
    return {};
  }

  ~ReaderWriterLock() override {
    if (OwnedGeneration) {
      {
        std::lock_guard<std::mutex> Lock(Entry.Mutex);
        // Avoid stomping over the state managed by someone else after
        // unsafeUnlock() and successful tryLock().
        if (*OwnedGeneration == Entry.Generation) {
          Entry.Locked = false;
          Entries.setOwner(Entry, 0);
        }
      }
      Entry.CondVar.notify_all();
    }
  }
};

class InProcessModuleCache : public ModuleCache {
  ModuleCacheEntries &Entries;
  /// Identifies this instance in the lock wait-for graph.
  const uint64_t OwnerID;
  const std::function<bool()> IsAbandoned;

  // TODO: If we changed the InMemoryModuleCache API and relied on strict
  // context hash, we could probably create more efficient thread-safe
  // implementation of the InMemoryModuleCache such that it doesn't need to be
  // recreated for each translation unit.
  InMemoryModuleCache InMemory;

  ModuleCacheEntry &getOrCreateEntry(StringRef Filename) {
    return Entries.getOrCreateEntry(Filename);
  }

public:
  InProcessModuleCache(ModuleCacheEntries &Entries, AtomicLineLogger &Logger,
                       std::function<bool()> IsAbandoned)
      : ModuleCache(Logger), Entries(Entries), OwnerID(Entries.makeOwnerID()),
        IsAbandoned(std::move(IsAbandoned)), InMemory(Logger) {}

  std::unique_ptr<llvm::AdvisoryLock> getLock(StringRef Filename) override {
    auto &Entry = getOrCreateEntry(Filename);
    return std::make_unique<ReaderWriterLock>(Entries, Entry, OwnerID);
  }

  std::time_t getModuleTimestamp(StringRef Filename) override {
    auto &Timestamp = getOrCreateEntry(Filename).Timestamp;

    Logger.log() << "timestamp_read: " << Filename;
    return Timestamp.load();
  }

  void updateModuleTimestamp(StringRef Filename) override {
    // Note: This essentially replaces FS contention with mutex contention.
    auto &Timestamp = getOrCreateEntry(Filename).Timestamp;

    Logger.log() << "timestamp_write: " << Filename;
    Timestamp.store(llvm::sys::toTimeT(std::chrono::system_clock::now()));
  }

  std::optional<bool> isDirectoryInvalidated(StringRef Directory) override {
    return Entries.isDirectoryInvalidated(Directory);
  }

  void maybePrune(StringRef Path, time_t PruneInterval,
                  time_t PruneAfter) override {
    // FIXME: This only needs to be ran once per build, not in every
    // compilation. Call it once per service.
    maybePruneImpl(Path, PruneInterval, PruneAfter);
  }

  InMemoryModuleCache &getInMemoryModuleCache() override { return InMemory; }
  const InMemoryModuleCache &getInMemoryModuleCache() const override {
    return InMemory;
  }

  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>>
  write(StringRef Path, std::unique_ptr<llvm::MemoryBuffer> Buffer, off_t &Size,
        time_t &ModTime) override {
    if (IsAbandoned && IsAbandoned())
      return std::make_error_code(std::errc::operation_canceled);
    ModuleCacheMapEntry &MapEntry = Entries.getOrCreateMapEntry(Path);
    ModuleCacheEntry &Entry = *MapEntry.second;
    std::lock_guard<std::mutex> Lock(Entry.Mutex);
    Logger.log() << "pcm_write: " << Path;
    if (Entry.State == ModuleCacheEntry::S_Written ||
        Entry.State == ModuleCacheEntry::S_Flushed) {
      assert(Entry.Buffer && "Wrote PCM with no contents");
      assert(Entry.Buffer->getBuffer() == Buffer->getBuffer() &&
             "Wrote the same PCM with different contents");
      Size = Entry.Buffer->getBufferSize();
      ModTime = Entry.ModTime;
      return std::make_unique<SharedMemoryBuffer>(Entry.Buffer);
    }
    // Readers of the previous buffer (if any) keep it alive on their own.
    Entry.Buffer = std::move(Buffer);
    // Readers that found the previous PCM out of date tell the new one apart
    // by its size and modification time.
    time_t PrevModTime = Entry.ModTime;
    Entry.ModTime = llvm::sys::toTimeT(std::chrono::system_clock::now());
    if (Entry.State == ModuleCacheEntry::S_Read && Entry.ModTime <= PrevModTime)
      Entry.ModTime = PrevModTime + 1;
    Entry.State = ModuleCacheEntry::S_Written;
    Entries.scheduleFlush(MapEntry);
    Size = Entry.Buffer->getBufferSize();
    ModTime = Entry.ModTime;
    return std::make_unique<SharedMemoryBuffer>(Entry.Buffer);
  }

  Expected<std::unique_ptr<llvm::MemoryBuffer>>
  read(StringRef FileName, off_t &Size, time_t &ModTime) override {
    Logger.log() << "pcm_read_disk: " << FileName;
    ModuleCacheEntry &Entry = getOrCreateEntry(FileName);
    std::lock_guard<std::mutex> Lock(Entry.Mutex);
    if (Entry.State == ModuleCacheEntry::S_Unknown) {
      // This is a compiler-internal input/output, let's bypass the sandbox.
      auto BypassSandbox = llvm::sys::sandbox::scopedDisable();
      off_t ReadSize;
      time_t ReadModTime;
      auto ReadBuffer = readImpl(FileName, ReadSize, ReadModTime);
      if (!ReadBuffer) {
        // Remember the failure. Otherwise a PCM that another process writes
        // in the meantime would be missing for some readers and present for
        // others. The readers it was missing for drop the PCMs importing it,
        // while the others may rebuild those against it, and the rebuilt PCMs
        // would then be out of date for the former.
        Entry.ReadError = llvm::errorToErrorCode(ReadBuffer.takeError());
        Entry.State = ModuleCacheEntry::S_ReadFailed;
      } else {
        Entry.Buffer = std::move(*ReadBuffer);
        Entry.ModTime = ReadModTime;
        Entry.State = ModuleCacheEntry::S_Read;
      }
    }
    if (Entry.State == ModuleCacheEntry::S_ReadFailed)
      return llvm::errorCodeToError(Entry.ReadError);
    Size = Entry.Buffer->getBufferSize();
    ModTime = Entry.ModTime;
    return std::make_unique<SharedMemoryBuffer>(Entry.Buffer);
  }
};
} // namespace

std::shared_ptr<ModuleCache>
dependencies::makeInProcessModuleCache(ModuleCacheEntries &Entries,
                                       AtomicLineLogger &Logger,
                                       std::function<bool()> IsAbandoned) {
  return std::make_shared<InProcessModuleCache>(Entries, Logger,
                                                std::move(IsAbandoned));
}

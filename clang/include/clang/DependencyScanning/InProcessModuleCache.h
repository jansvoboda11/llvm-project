//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_DEPENDENCYSCANNING_INPROCESSMODULECACHE_H
#define LLVM_CLANG_DEPENDENCYSCANNING_INPROCESSMODULECACHE_H

#include "clang/Basic/AtomicLineLogger.h"
#include "clang/Serialization/ModuleCache.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/FunctionExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace llvm {
class MemoryBuffer;
} // namespace llvm

namespace clang {
namespace dependencies {

struct ModuleCacheEntry {
  std::mutex Mutex;
  std::condition_variable CondVar;
  bool Locked = false;
  unsigned Generation = 0;
  /// The identifier of the module cache instance that holds the lock, or zero.
  /// Guarded by \c ModuleCacheEntries::WaitGraphMutex.
  uint64_t Owner = 0;

  std::atomic<std::time_t> Timestamp = 0;

  enum {
    S_Unknown,
    S_Read,
    /// Reading from disk failed. Until the PCM gets written in-process, every
    /// reader gets the same error, even if the file shows up on disk later:
    /// readers that saw it missing have already dropped the PCMs importing it.
    S_ReadFailed,
    /// Written to the module cache, but only kept in memory.
    S_Written,
    /// Written to the module cache and flushed to disk.
    S_Flushed,
  } State = S_Unknown;
  /// The buffer we've read from disk or written to the module cache, if any.
  /// Buffers returned from \c ModuleCache::read() share ownership of this, so
  /// it can be replaced while readers still reference the previous contents.
  std::shared_ptr<const llvm::MemoryBuffer> Buffer;
  /// The modification time of the entry.
  time_t ModTime = 0;
  /// Why reading the PCM from disk failed, in \c S_ReadFailed.
  std::error_code ReadError;

  /// The build of this PCM that has been scheduled, but not started yet. It
  /// holds the lock of this entry. Guarded by \c Mutex.
  llvm::unique_function<void()> PendingBuild;
};

using ModuleCacheMapEntry =
    llvm::StringMapEntry<std::unique_ptr<ModuleCacheEntry>>;

/// The PCMs of the module cache shared by all compiler instances of a
/// dependency scanning service.
///
/// They are a snapshot of the module cache on disk, taken the first time each
/// PCM is read, whether that succeeds or not. Afterwards, only PCMs written in
/// this process change them. What other processes write to the module cache in
/// the meantime stays invisible, so that all compiler instances of the service
/// agree on whether a PCM exists and what it contains.
struct ModuleCacheEntries {
  std::mutex Mutex;
  llvm::StringMap<std::unique_ptr<ModuleCacheEntry>> Map;

  bool ValidateAgainstInvalidatedPaths = false;

  void addInvalidatedPath(StringRef Path);
  std::optional<bool> isDirectoryInvalidated(StringRef Directory) const;

  /// Adds \p MapEntry into the queue of entries to be flushed.
  void scheduleFlush(ModuleCacheMapEntry &MapEntry);

  /// Starts a background thread that flushes PCMs built in-process to disk as
  /// soon as they're written, replacing their in-memory buffers with
  /// memory-mapped files.
  void startBackgroundFlushing(AtomicLineLogger &Logger);

  /// Stops the background thread as soon as it finishes flushing the current
  /// PCM. PCMs it didn't get to are left for \c flushLeftovers().
  void stopBackgroundFlushing();

  /// Flushes all PCMs built in-process that haven't been flushed yet.
  void flushLeftovers(AtomicLineLogger &Logger);

  /// Whether the PCM \p Filename has been built in this process.
  bool isBuilt(StringRef Filename);

  ~ModuleCacheEntries();

  ModuleCacheMapEntry &getOrCreateMapEntry(StringRef Filename);
  ModuleCacheEntry &getOrCreateEntry(StringRef Filename) {
    return *getOrCreateMapEntry(Filename).second;
  }

  /// Registers \p Build as the not-yet-started build of the PCM \p Filename.
  /// The build must own the lock of the PCM and release it when it finishes
  /// or gets destroyed.
  ///
  /// \returns The function to schedule. It runs the build, unless it has
  /// been taken over by someone who needed the PCM sooner: waiting for the
  /// lock of a PCM whose build has not started runs the build in place. This
  /// way nobody ever waits for work that is merely queued, which keeps a
  /// bounded number of threads from starving each other.
  std::function<void()> deferBuild(StringRef Filename,
                                   llvm::unique_function<void()> Build);

  /// If set, invoked with \c true right before a thread blocks waiting for
  /// a lock and with \c false once it resumes. Must be set before the
  /// entries get used concurrently.
  std::function<void(bool)> OnWaitingForLock;

  /// Makes the functions returned from \c deferBuild() drop the builds that
  /// have not started yet instead of running them.
  void cancelDeferredBuilds() { DeferredBuildsCancelled = true; }
  bool areDeferredBuildsCancelled() const { return DeferredBuildsCancelled; }

  /// \name Deadlock detection
  ///
  /// Each in-process module cache instance is used by one chain of nested
  /// module compiles at a time: it owns the locks of the modules being
  /// compiled and waits for at most one lock owned by another chain. Chains
  /// waiting for each other (which happens when the module import graph has a
  /// cycle) would only get unstuck by the lock timeout, so the wait-for graph
  /// is tracked here and waiting is refused if it would close a cycle.
  /// @{
  uint64_t makeOwnerID() { return NextOwnerID.fetch_add(1); }

  /// Registers that \p Waiter is about to wait for the lock on \p Entry.
  /// \returns false (and registers nothing) if that would deadlock.
  bool beginWaiting(uint64_t Waiter, ModuleCacheEntry &Entry);
  void endWaiting(uint64_t Waiter);
  void setOwner(ModuleCacheEntry &Entry, uint64_t Owner);
  /// @}

private:
  /// Flushes a single cache entry.
  static void flushEntry(StringRef Path, ModuleCacheEntry &Entry,
                         AtomicLineLogger &Logger, bool ReadBack);

  /// Entries waiting to be flushed. These point into \c Map, whose entries have
  /// stable addresses.
  std::mutex FlushMutex;
  std::deque<ModuleCacheMapEntry *> FlushEntries;
  /// Notifies the background thread about new pending entries or stopping.
  std::condition_variable FlushCondVar;
  bool StopFlushing = false;
  std::thread Flusher;

  std::mutex WaitGraphMutex;
  /// Maps the waiting module cache instances to the entry they wait for.
  llvm::DenseMap<uint64_t, ModuleCacheEntry *> Waiting;
  std::atomic<uint64_t> NextOwnerID = 1;
  std::atomic<bool> DeferredBuildsCancelled = false;

  mutable std::mutex InvalidatedPathsMutex;
  llvm::StringSet<> InvalidatedPaths;
  std::atomic<bool> AnyInvalidatedPaths = false;
};

/// \param IsAbandoned If set, PCMs are only written while it returns false.
/// Once it returns true, writing fails and the PCMs get discarded.
std::shared_ptr<ModuleCache>
makeInProcessModuleCache(ModuleCacheEntries &Entries, AtomicLineLogger &Logger,
                         std::function<bool()> IsAbandoned = nullptr);

} // namespace dependencies
} // namespace clang

#endif // LLVM_CLANG_DEPENDENCYSCANNING_INPROCESSMODULECACHE_H

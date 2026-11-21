//===- DependencyScanningService.cpp - Scanning Service -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/DependencyScanning/DependencyScanningService.h"

#include "clang/Basic/Stack.h"
#include "llvm/Support/Chrono.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Threading.h"
#include "llvm/Support/thread.h"

#include <condition_variable>
#include <deque>
#include <mutex>

using namespace clang;
using namespace dependencies;

bool dependencies::shouldCacheNegativeStatsDefault() {
  if (std::optional<std::string> MaybeNegStats =
          llvm::sys::Process::GetEnv("CLANG_SCAN_CACHE_NEGATIVE_STATS")) {
    if (MaybeNegStats->empty())
      return true;
    return llvm::StringSwitch<bool>(*MaybeNegStats)
        .Case("1", true)
        .Case("0", false)
        .Default(false);
  }
  return false;
}

// Negative caching directories can cause build failures due to incorrectly
// configured projects.
bool dependencies::shouldCacheNegativeStatsForPath(StringRef Path) {
  StringRef Ext = llvm::sys::path::extension(Path);
  if (Ext.empty())
    return false;
  if (Ext == ".framework")
    return false;
  return true;
}

DependencyScanningServiceOptions::DependencyScanningServiceOptions()
    : MakeVFS([] { return llvm::vfs::createPhysicalFileSystem(); }),
      BuildSessionTimestamp(
          llvm::sys::toTimeT(std::chrono::system_clock::now())) {}

namespace clang {
namespace dependencies {
/// The threads compiling modules asynchronously, and the budget of running
/// threads they share with everything else the service is used for.
///
/// The budget limits the number of threads that are able to make progress
/// rather than the number of threads. Every thread doing work on behalf of
/// the service (scanning a TU, compiling a module) holds one of
/// \c MaxRunnable slots. A thread that is about to block waiting for a module
/// compiled by someone else gives its slot up and takes one again once it
/// resumes. This keeps the service within the number of cores it was given,
/// while deep import chains don't tie up the slots in waiting and wide ones
/// don't get compiled one module at a time.
class AsyncModuleCompilePool {
public:
  /// What a slot is requested for, most important first.
  enum SlotKind {
    /// Resuming after waiting for a module lock. This thread may own other
    /// module locks, so nothing else should get in its way.
    SK_Resume,
    /// Running a queued module compile. Only used by the threads of the pool.
    SK_Compile,
    /// Scanning on behalf of the client.
    SK_Scan,
  };

private:
  std::mutex Mutex;
  /// Signalled when a thread of the pool may pick up a task.
  std::condition_variable TaskCV;
  /// Signalled when a thread waiting for a slot of the given kind may take it.
  std::condition_variable SlotCV[SK_Scan + 1];
  unsigned NumWaiting[SK_Scan + 1] = {};
  std::deque<std::function<void()>> Queue;
  std::vector<llvm::thread> Threads;
  const unsigned MaxRunnable;
  /// Every thread blocked in the middle of a compile keeps the state of that
  /// compile alive, so this bounds the memory used by asynchronous compiles.
  /// Once all threads are blocked, queued compiles are left to whoever ends up
  /// waiting for them.
  const unsigned MaxThreads;
  /// The number of slots taken.
  unsigned NumRunning = 0;
  /// The number of threads of the pool waiting for a task, including those
  /// that have been spawned but did not start waiting yet.
  unsigned NumIdle = 0;
  bool ShuttingDown = false;

  /// Whether the queue is going to be served by a thread of the pool.
  bool queueIsServed() const {
    return !Queue.empty() && (NumIdle != 0 || Threads.size() < MaxThreads);
  }

  bool maySlotBeTaken(SlotKind Kind) const {
    if (NumRunning >= MaxRunnable)
      return false;
    if (Kind > SK_Resume && NumWaiting[SK_Resume] != 0)
      return false;
    if (Kind > SK_Compile && queueIsServed())
      return false;
    return true;
  }

  /// Hands a free slot (if any) to whoever is next in line. Must be called
  /// after every change to the state above.
  void wakeNext() {
    if (NumRunning >= MaxRunnable)
      return;
    if (NumWaiting[SK_Resume] != 0)
      return SlotCV[SK_Resume].notify_one();
    if (!Queue.empty()) {
      if (NumIdle != 0)
        return TaskCV.notify_one();
      // No new threads once the destructor started joining them.
      if (!ShuttingDown && Threads.size() < MaxThreads) {
        ++NumIdle;
        Threads.emplace_back(std::optional<unsigned>(DesiredStackSize),
                             [this] { processTasks(); });
        return;
      }
    }
    if (NumWaiting[SK_Scan] != 0)
      return SlotCV[SK_Scan].notify_one();
  }

  void processTasks() {
    noteBottomOfStack(/*ForceSet=*/true);
    std::unique_lock<std::mutex> Lock(Mutex);
    while (true) {
      TaskCV.wait(Lock, [&] {
        return ShuttingDown || (!Queue.empty() && maySlotBeTaken(SK_Compile));
      });
      --NumIdle;
      if (Queue.empty())
        return;
      std::function<void()> Task = std::move(Queue.front());
      Queue.pop_front();
      ++NumRunning;
      wakeNext();
      Lock.unlock();
      Task();
      Task = nullptr;
      Lock.lock();
      --NumRunning;
      ++NumIdle;
      wakeNext();
    }
  }

public:
  explicit AsyncModuleCompilePool(unsigned MaxRunnable)
      : MaxRunnable(MaxRunnable), MaxThreads(MaxRunnable * 4) {}

  ~AsyncModuleCompilePool() {
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      ShuttingDown = true;
    }
    TaskCV.notify_all();
    for (llvm::thread &Thread : Threads)
      Thread.join();
  }

  void async(std::function<void()> Task) {
    std::unique_lock<std::mutex> Lock(Mutex);
    if (ShuttingDown) {
      // Scheduled by a task that was still running when the destructor got
      // called. There might be no thread left to pick this up, so run it
      // here. Deferred builds are cancelled at this point, so this merely
      // makes the task release its resources.
      Lock.unlock();
      Task();
      return;
    }
    Queue.push_back(std::move(Task));
    wakeNext();
  }

  void acquireSlot(SlotKind Kind) {
    std::unique_lock<std::mutex> Lock(Mutex);
    ++NumWaiting[Kind];
    SlotCV[Kind].wait(Lock, [&] { return maySlotBeTaken(Kind); });
    --NumWaiting[Kind];
    ++NumRunning;
    wakeNext();
  }

  void releaseSlot() {
    std::lock_guard<std::mutex> Lock(Mutex);
    assert(NumRunning != 0 && "Releasing a slot that has not been taken");
    --NumRunning;
    wakeNext();
  }
};
} // namespace dependencies
} // namespace clang

DependencyScanningService::DependencyScanningService(
    DependencyScanningServiceOptions Opts)
    : Opts(std::move(Opts)), Logger(this->Opts.LogPath) {
  ModCacheEntries.ValidateAgainstInvalidatedPaths =
      this->Opts.ValidateAgainstInvalidatedPaths;
  ModCacheEntries.BuildSessionTimestamp = this->Opts.BuildSessionTimestamp;
  if (this->Opts.FlushModuleCache)
    ModCacheEntries.startBackgroundFlushing(Logger);
  // With a single thread to run on, discovering modules ahead of compiling
  // them can't make anything run in parallel. It would only add work.
  if (llvm::hardware_concurrency(this->Opts.AsyncScanModulesThreads)
          .compute_thread_count() < 2)
    this->Opts.AsyncScanModules = false;
  if (this->Opts.AsyncScanModules) {
    AsyncCompilePool = std::make_unique<AsyncModuleCompilePool>(
        llvm::hardware_concurrency(this->Opts.AsyncScanModulesThreads)
            .compute_thread_count());
    ModCacheEntries.OnWaitingForLock =
        [Pool = AsyncCompilePool.get()](bool Blocked) {
          if (Blocked)
            Pool->releaseSlot();
          else
            Pool->acquireSlot(AsyncModuleCompilePool::SK_Resume);
        };
  }
}

DependencyScanningService::~DependencyScanningService() {
  // Wind down the asynchronous module compiles before tearing down the state
  // they depend on.
  ModCacheEntries.cancelDeferredBuilds();
  AsyncCompilePool.reset();

  if (Opts.FlushModuleCache) {
    ModCacheEntries.stopBackgroundFlushing();
    // TODO: Consider allowing clients to skip this to terminate ASAP.
    ModCacheEntries.flushLeftovers(Logger);
  }
}

void DependencyScanningService::scheduleAsyncModuleCompile(
    std::function<void()> Compile) {
  assert(AsyncCompilePool && "Service not set up for asynchronous scanning");
  AsyncCompilePool->async(std::move(Compile));
}

/// The pool the calling thread holds a slot of through a \c ThreadSlot, which
/// makes nesting these (the tool calling into the worker) hold just one.
static thread_local AsyncModuleCompilePool *ThreadSlotHeldFor = nullptr;

DependencyScanningService::ThreadSlot::ThreadSlot(
    DependencyScanningService &Service)
    : Pool(Service.AsyncCompilePool.get()) {
  if (Pool == ThreadSlotHeldFor)
    Pool = nullptr;
  if (!Pool)
    return;
  assert(!ThreadSlotHeldFor && "Thread used by two services at once");
  Pool->acquireSlot(AsyncModuleCompilePool::SK_Scan);
  ThreadSlotHeldFor = Pool;
}

DependencyScanningService::ThreadSlot::~ThreadSlot() {
  if (!Pool)
    return;
  ThreadSlotHeldFor = nullptr;
  Pool->releaseSlot();
}

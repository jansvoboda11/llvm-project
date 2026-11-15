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
/// The threads compiling modules asynchronously.
///
/// Unlike a regular thread pool, this limits the number of threads that are
/// able to make progress rather than the number of threads: while a thread
/// is blocked waiting for a module compiled by someone else, another thread
/// may take its place. Otherwise deep import chains would tie up all threads
/// in waiting, and wide ones would be compiled one module at a time.
class AsyncModuleCompilePool {
  std::mutex Mutex;
  std::condition_variable CondVar;
  std::deque<std::function<void()>> Queue;
  std::vector<llvm::thread> Threads;
  const unsigned MaxRunnable;
  /// Every thread blocked in the middle of a compile keeps the state of that
  /// compile alive, so this bounds the memory used by asynchronous compiles.
  /// Once all threads are blocked, queued compiles are left to whoever ends up
  /// waiting for them.
  const unsigned MaxThreads;
  /// The number of threads currently running a task.
  unsigned NumBusy = 0;
  /// The number of threads currently waiting for a task.
  unsigned NumIdle = 0;
  /// The number of threads (of this pool or not) blocked on a module lock.
  unsigned NumBlocked = 0;
  bool ShuttingDown = false;

  bool mayStartTask() const { return NumBusy < MaxRunnable + NumBlocked; }

  void spawnThreadIfNeeded() {
    // No new threads once the destructor started joining them.
    if (ShuttingDown || Queue.empty() || NumIdle != 0 || !mayStartTask() ||
        Threads.size() >= MaxThreads)
      return;
    // The thread is idle until it picks up a task. Counting it right away
    // keeps the tasks scheduled in the meantime from spawning more threads.
    ++NumIdle;
    Threads.emplace_back(std::optional<unsigned>(DesiredStackSize),
                         [this] { processTasks(); });
  }

  void processTasks() {
    noteBottomOfStack(/*ForceSet=*/true);
    std::unique_lock<std::mutex> Lock(Mutex);
    while (true) {
      CondVar.wait(Lock, [&] {
        return ShuttingDown || (!Queue.empty() && mayStartTask());
      });
      --NumIdle;
      if (Queue.empty())
        return;
      std::function<void()> Task = std::move(Queue.front());
      Queue.pop_front();
      ++NumBusy;
      Lock.unlock();
      Task();
      Task = nullptr;
      Lock.lock();
      --NumBusy;
      ++NumIdle;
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
    CondVar.notify_all();
    for (llvm::thread &Thread : Threads)
      Thread.join();
  }

  void async(std::function<void()> Task) {
    {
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
      spawnThreadIfNeeded();
    }
    CondVar.notify_one();
  }

  void noteBlocked(bool Blocked) {
    {
      std::lock_guard<std::mutex> Lock(Mutex);
      if (!Blocked) {
        --NumBlocked;
        return;
      }
      ++NumBlocked;
      spawnThreadIfNeeded();
    }
    CondVar.notify_one();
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
  if (this->Opts.AsyncScanModules) {
    AsyncCompilePool = std::make_unique<AsyncModuleCompilePool>(
        llvm::hardware_concurrency(this->Opts.AsyncScanModulesThreads)
            .compute_thread_count());
    ModCacheEntries.OnWaitingForLock =
        [Pool = AsyncCompilePool.get()](bool Blocked) {
          Pool->noteBlocked(Blocked);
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

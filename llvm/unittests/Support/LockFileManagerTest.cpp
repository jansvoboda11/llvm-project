//===- unittests/LockFileManagerTest.cpp - LockFileManager tests ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/LockFileManager.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Testing/Support/Error.h"
#include "llvm/Testing/Support/SupportHelpers.h"
#include "gtest/gtest.h"
#include <chrono>

#if LLVM_ON_UNIX
#include <unistd.h>
#endif

using namespace llvm;
using llvm::unittest::TempDir;

// From TestMain.cpp.
extern const char *TestMainArgv0;

namespace {

TEST(LockFileManagerTest, Basic) {
  TempDir TmpDir("LockFileManagerTestDir", /*Unique*/ true);

  SmallString<64> LockedFile(TmpDir.path());
  sys::path::append(LockedFile, "file.lock");

  {
    // The lock file should not exist, so we should successfully acquire it.
    LockFileManager Locked1(LockedFile);
    EXPECT_THAT_EXPECTED(Locked1.tryLock(), HasValue(true));

    // Attempting to reacquire the lock should fail.  Waiting on it would cause
    // deadlock, so don't try that.
    LockFileManager Locked2(LockedFile);
    EXPECT_THAT_EXPECTED(Locked2.tryLock(), HasValue(false));
  }

  // Now that the lock is out of scope, the file should be gone.
  EXPECT_FALSE(sys::fs::exists(LockedFile.str()));
}

TEST(LockFileManagerTest, LinkLockExists) {
  TempDir LockFileManagerTestDir("LockFileManagerTestDir", /*Unique*/ true);

  SmallString<64> LockedFile(LockFileManagerTestDir.path());
  sys::path::append(LockedFile, "file");

  SmallString<64> FileLocK(LockFileManagerTestDir.path());
  sys::path::append(FileLocK, "file.lock");

  SmallString<64> TmpFileLock(LockFileManagerTestDir.path());
  sys::path::append(TmpFileLock, "file.lock-000");

  int FD;
  std::error_code EC = sys::fs::openFileForWrite(TmpFileLock.str(), FD);
  ASSERT_FALSE(EC);

  int Ret = close(FD);
  ASSERT_EQ(Ret, 0);

  EC = sys::fs::create_link(TmpFileLock.str(), FileLocK.str());
  ASSERT_FALSE(EC);

  EC = sys::fs::remove(TmpFileLock.str());
  ASSERT_FALSE(EC);

  {
    // The lock file doesn't point to a real file, so we should successfully
    // acquire it.
    LockFileManager Locked(LockedFile);
    EXPECT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));
  }

  // Now that the lock is out of scope, the file should be gone.
  EXPECT_FALSE(sys::fs::exists(LockedFile.str()));
}


TEST(LockFileManagerTest, RelativePath) {
  TempDir LockFileManagerTestDir("LockFileManagerTestDir", /*Unique*/ true);

  char PathBuf[1024];
  const char *OrigPath = getcwd(PathBuf, 1024);
  ASSERT_FALSE(chdir(LockFileManagerTestDir.c_str()));

  TempDir inner("inner");
  SmallString<64> LockedFile(inner.path());
  sys::path::append(LockedFile, "file");

  SmallString<64> FileLock(LockedFile);
  FileLock += ".lock";

  {
    // The lock file should not exist, so we should successfully acquire it.
    LockFileManager Locked(LockedFile);
    EXPECT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));
    EXPECT_TRUE(sys::fs::exists(FileLock.str()));
  }

  // Now that the lock is out of scope, the file should be gone.
  EXPECT_FALSE(sys::fs::exists(LockedFile.str()));
  EXPECT_FALSE(sys::fs::exists(FileLock.str()));

  ASSERT_FALSE(chdir(OrigPath));
}

TEST(LockFileManagerTest, NonExistentDirectory) {
  TempDir LockFileManagerTestDir("LockFileManagerTestDir", /*Unique*/ true);

  SmallString<64> NonExistentDir(LockFileManagerTestDir.path());
  sys::path::append(NonExistentDir, "does_not_exist");

  SmallString<64> LockedFile(NonExistentDir);
  sys::path::append(LockedFile, "file");

  SmallString<64> FileLock(LockedFile);
  FileLock += ".lock";

  // Ensure directory truly does not exist before test
  EXPECT_FALSE(sys::fs::exists(NonExistentDir));

  {
    LockFileManager Locked(LockedFile);
    EXPECT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));

    // Directory and lock file should now exist
    EXPECT_TRUE(sys::fs::exists(NonExistentDir));
    EXPECT_TRUE(sys::fs::exists(FileLock));
  }

  // After destruction, lock file should be removed
  EXPECT_FALSE(sys::fs::exists(FileLock));
}

static int LockFileManagerTestAnchor;

TEST(LockFileManagerTest, LockOwnedByExitedProcessIsReclaimed) {
  TempDir LockFileManagerTestDir("LockFileManagerTestDir", /*Unique*/ true);

  SmallString<64> LockedFile(LockFileManagerTestDir.path());
  sys::path::append(LockedFile, "file");

  SmallString<64> FileLock(LockedFile);
  FileLock += ".lock";

  // Acquire and release the lock once to find out how this machine identifies
  // itself in lock files.
  std::string HostID;
  {
    LockFileManager Locked(LockedFile);
    ASSERT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));
    ErrorOr<std::unique_ptr<MemoryBuffer>> Contents =
        MemoryBuffer::getFile(FileLock);
    ASSERT_TRUE(bool(Contents));
    HostID = (*Contents)->getBuffer().split(' ').first.str();
  }
  ASSERT_FALSE(sys::fs::exists(FileLock));

  // Run a short-lived child process to get the ID of a process that exited.
  std::string Executable =
      sys::fs::getMainExecutable(TestMainArgv0, &LockFileManagerTestAnchor);
  StringRef Argv[] = {Executable, "--gtest_list_tests"};
  std::optional<StringRef> Redirects[] = {StringRef(""), StringRef(""),
                                          StringRef("")};
  std::string Error;
  sys::ProcessInfo Child =
      sys::ExecuteNoWait(Executable, Argv, /*Env=*/std::nullopt, Redirects,
                         /*MemoryLimit=*/0, &Error);
  ASSERT_NE(Child.Pid, sys::ProcessInfo::InvalidPid) << Error;
  sys::ProcessInfo Result = sys::Wait(Child, /*SecondsToWait=*/std::nullopt);
  ASSERT_EQ(Result.ReturnCode, 0);

  // Leave behind a lock file owned by that process, as if it had been
  // terminated while holding the lock.
  {
    std::error_code EC;
    raw_fd_ostream Out(FileLock, EC);
    ASSERT_FALSE(EC);
    Out << HostID << ' ' << Child.Pid;
  }

  {
    // The owner of the lock file has exited, so we should successfully acquire
    // the lock.
    LockFileManager Locked(LockedFile);
    EXPECT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));
  }

  // Now that the lock is out of scope, the file should be gone.
  EXPECT_FALSE(sys::fs::exists(FileLock));
}

#if LLVM_ON_UNIX
/// Acquires and releases a lock once to find out how this machine identifies
/// itself in lock files.
static std::string getHostIDFromLockFile(StringRef Dir) {
  SmallString<64> File(Dir);
  sys::path::append(File, "host-id");
  LockFileManager Locked(File);
  EXPECT_THAT_EXPECTED(Locked.tryLock(), HasValue(true));
  ErrorOr<std::unique_ptr<MemoryBuffer>> Contents =
      MemoryBuffer::getFile(File + ".lock");
  EXPECT_TRUE(bool(Contents));
  return Contents ? (*Contents)->getBuffer().split(' ').first.str() : "";
}

/// Makes the lock of \p File look like it's held by the process \p PID on the
/// host \p HostID, which is waiting for the lock of \p WaitingFor, if set.
static void writeLockOfAnotherProcess(StringRef File, StringRef HostID,
                                      int PID, StringRef WaitingFor = "") {
  std::error_code EC;
  {
    raw_fd_ostream Out((File + ".lock").str(), EC);
    ASSERT_FALSE(EC);
    Out << HostID << ' ' << PID;
  }
  if (WaitingFor.empty())
    return;
  SmallString<64> Record = sys::path::parent_path(File);
  sys::path::append(Record, HostID + "-" + Twine(PID) + ".lock-waiting");
  raw_fd_ostream Out(Record, EC);
  ASSERT_FALSE(EC);
  Out << WaitingFor << ".lock";
}

// The lock of "a" is held by another process that's waiting for the lock of
// "b" we hold. Waiting for "a" would deadlock.
TEST(LockFileManagerTest, DetectsDeadlock) {
  TempDir Dir("LockFileManagerTestDir", /*Unique*/ true);
  std::string HostID = getHostIDFromLockFile(Dir.path());
  SmallString<64> A(Dir.path()), B(Dir.path());
  sys::path::append(A, "a");
  sys::path::append(B, "b");
  // The parent of this process is alive, and isn't this process.
  writeLockOfAnotherProcess(A, HostID, getppid(), B);

  LockFileManager LockedB(B);
  ASSERT_THAT_EXPECTED(LockedB.tryLock(), HasValue(true));

  LockFileManager LockedA(A, /*DetectDeadlocks=*/true);
  ASSERT_THAT_EXPECTED(LockedA.tryLock(), HasValue(false));
  auto Start = std::chrono::steady_clock::now();
  EXPECT_EQ(LockedA.waitForUnlockFor(std::chrono::hours(1)),
            WaitForUnlockResult::Timeout);
  EXPECT_LT(std::chrono::steady_clock::now() - Start, std::chrono::minutes(1));

  // This process isn't waiting anymore.
  SmallString<64> Record(Dir.path());
  sys::path::append(Record, HostID + "-" +
                                Twine(sys::Process::getProcessId()) +
                                ".lock-waiting");
  EXPECT_FALSE(sys::fs::exists(Record));
}

// The lock of "a" is held by another process that isn't waiting. Waiting for
// "a" is fine.
TEST(LockFileManagerTest, WaitsForOwnerThatIsNotWaiting) {
  TempDir Dir("LockFileManagerTestDir", /*Unique*/ true);
  std::string HostID = getHostIDFromLockFile(Dir.path());
  SmallString<64> A(Dir.path());
  sys::path::append(A, "a");
  writeLockOfAnotherProcess(A, HostID, getppid());

  LockFileManager LockedA(A, /*DetectDeadlocks=*/true);
  ASSERT_THAT_EXPECTED(LockedA.tryLock(), HasValue(false));
  auto Start = std::chrono::steady_clock::now();
  EXPECT_EQ(LockedA.waitForUnlockFor(std::chrono::seconds(1)),
            WaitForUnlockResult::Timeout);
  EXPECT_GE(std::chrono::steady_clock::now() - Start, std::chrono::seconds(1));
}

// Without opting into deadlock detection, waiting goes on until the timeout.
TEST(LockFileManagerTest, IgnoresDeadlockByDefault) {
  TempDir Dir("LockFileManagerTestDir", /*Unique*/ true);
  std::string HostID = getHostIDFromLockFile(Dir.path());
  SmallString<64> A(Dir.path()), B(Dir.path());
  sys::path::append(A, "a");
  sys::path::append(B, "b");
  writeLockOfAnotherProcess(A, HostID, getppid(), B);

  LockFileManager LockedB(B);
  ASSERT_THAT_EXPECTED(LockedB.tryLock(), HasValue(true));

  LockFileManager LockedA(A);
  ASSERT_THAT_EXPECTED(LockedA.tryLock(), HasValue(false));
  auto Start = std::chrono::steady_clock::now();
  EXPECT_EQ(LockedA.waitForUnlockFor(std::chrono::seconds(1)),
            WaitForUnlockResult::Timeout);
  EXPECT_GE(std::chrono::steady_clock::now() - Start, std::chrono::seconds(1));
}
#endif

} // end anonymous namespace

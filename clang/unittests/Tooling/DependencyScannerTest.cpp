//===- DependencyScannerTest.cpp ------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/AST/ASTConsumer.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclGroup.h"
#include "clang/DependencyScanning/DependencyScanningWorker.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Frontend/TextDiagnosticBuffer.h"
#include "clang/Tooling/CompilationDatabase.h"
#include "clang/Tooling/DependencyScanningTool.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"
#include <algorithm>
#include <atomic>
#include <future>
#include <mutex>
#include <string>
#include <thread>

using namespace clang;
using namespace tooling;
using namespace dependencies;

namespace {

/// Prints out all of the gathered dependencies into a string.
class TestFileCollector : public DependencyFileGenerator {
public:
  TestFileCollector(DependencyOutputOptions &Opts,
                    std::vector<std::string> &Deps)
      : DependencyFileGenerator(Opts), Deps(Deps) {}

  void finishedMainFile(DiagnosticsEngine &Diags) override {
    auto NewDeps = getDependencies();
    llvm::append_range(Deps, NewDeps);
  }

private:
  std::vector<std::string> &Deps;
};

// FIXME: Use the regular Service/Worker/Collector APIs instead of
//        reimplementing the action.
class TestDependencyScanningAction : public tooling::ToolAction {
public:
  TestDependencyScanningAction(std::vector<std::string> &Deps) : Deps(Deps) {}

  bool runInvocation(std::shared_ptr<CompilerInvocation> Invocation,
                     FileManager *FileMgr,
                     std::shared_ptr<PCHContainerOperations> PCHContainerOps,
                     DiagnosticConsumer *DiagConsumer) override {
    CompilerInstance Compiler(std::move(Invocation),
                              std::move(PCHContainerOps));
    Compiler.setVirtualFileSystem(FileMgr->getVirtualFileSystemPtr());
    Compiler.setFileManager(FileMgr);
    Compiler.createDiagnostics(DiagConsumer, /*ShouldOwnClient=*/false);
    Compiler.createSourceManager();
    Compiler.addDependencyCollector(std::make_shared<TestFileCollector>(
        Compiler.getInvocation().getDependencyOutputOpts(), Deps));

    auto Action = std::make_unique<PreprocessOnlyAction>();
    return Compiler.ExecuteAction(*Action);
  }

private:
  std::vector<std::string> &Deps;
};

/// An in-memory file system that counts the calls overlapping with others,
/// which a file system that isn't thread-safe can't cope with, and the calls
/// made after it has been closed.
class ExclusiveAccessFS : public llvm::vfs::ProxyFileSystem {
  IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> Files;
  mutable std::atomic<bool> InUse = false;
  std::atomic<bool> Closed = false;

  template <typename Fn> auto use(Fn F) const {
    if (Closed)
      ++CallsAfterClose;
    if (InUse.exchange(true))
      ++Overlaps;
    // Give other threads the chance to run into this call.
    std::this_thread::yield();
    auto Result = F();
    InUse = false;
    return Result;
  }

public:
  mutable std::atomic<unsigned> Overlaps = 0;
  mutable std::atomic<unsigned> CallsAfterClose = 0;

  ExclusiveAccessFS()
      : ExclusiveAccessFS(
            llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>()) {}
  explicit ExclusiveAccessFS(
      IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> Files)
      : ProxyFileSystem(Files), Files(Files) {}

  void addFile(StringRef Path, StringRef Contents) {
    Files->addFile(Path, 0, llvm::MemoryBuffer::getMemBufferCopy(Contents));
  }

  void close() { Closed = true; }

  llvm::ErrorOr<llvm::vfs::Status> status(const Twine &Path) override {
    return use([&] { return ProxyFileSystem::status(Path); });
  }
  llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
  openFileForRead(const Twine &Path) override {
    return use([&] { return ProxyFileSystem::openFileForRead(Path); });
  }
  llvm::vfs::directory_iterator dir_begin(const Twine &Dir,
                                          std::error_code &EC) override {
    return use([&] { return ProxyFileSystem::dir_begin(Dir, EC); });
  }
  llvm::ErrorOr<std::string> getCurrentWorkingDirectory() const override {
    return use([&] { return ProxyFileSystem::getCurrentWorkingDirectory(); });
  }
  std::error_code setCurrentWorkingDirectory(const Twine &Path) override {
    return use(
        [&] { return ProxyFileSystem::setCurrentWorkingDirectory(Path); });
  }
  std::error_code getRealPath(const Twine &Path,
                              SmallVectorImpl<char> &Output) override {
    return use([&] { return ProxyFileSystem::getRealPath(Path, Output); });
  }
  bool exists(const Twine &Path) override {
    return use([&] { return ProxyFileSystem::exists(Path); });
  }
  std::error_code isLocal(const Twine &Path, bool &Result) override {
    return use([&] { return ProxyFileSystem::isLocal(Path, Result); });
  }
};

/// Forwards to another file system, calling a hook with the path of every
/// file looked up or opened.
class AccessHookFS : public llvm::vfs::ProxyFileSystem {
  std::function<void(StringRef)> Hook;

public:
  AccessHookFS(IntrusiveRefCntPtr<llvm::vfs::FileSystem> FS,
               std::function<void(StringRef)> Hook)
      : ProxyFileSystem(std::move(FS)), Hook(std::move(Hook)) {}

  llvm::ErrorOr<llvm::vfs::Status> status(const Twine &Path) override {
    Hook(Path.str());
    return ProxyFileSystem::status(Path);
  }
  llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
  openFileForRead(const Twine &Path) override {
    Hook(Path.str());
    return ProxyFileSystem::openFileForRead(Path);
  }
};

} // namespace

TEST(DependencyScanner, ScanDepsReuseFilemanager) {
  std::vector<std::string> Compilation = {"-c", "-E", "-MT", "test.cpp.o"};
  StringRef CWD = "/root";
  FixedCompilationDatabase CDB(CWD, Compilation);

  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);
  auto Sept = llvm::sys::path::get_separator();
  std::string HeaderPath =
      std::string(llvm::formatv("{0}root{0}header.h", Sept));
  std::string SymlinkPath =
      std::string(llvm::formatv("{0}root{0}symlink.h", Sept));
  std::string TestPath = std::string(llvm::formatv("{0}root{0}test.cpp", Sept));

  VFS->addFile(HeaderPath, 0, llvm::MemoryBuffer::getMemBuffer("\n"));
  VFS->addHardLink(SymlinkPath, HeaderPath);
  VFS->addFile(TestPath, 0,
               llvm::MemoryBuffer::getMemBuffer(
                   "#include \"symlink.h\"\n#include \"header.h\"\n"));

  ClangTool Tool(CDB, {"test.cpp"}, std::make_shared<PCHContainerOperations>(),
                 VFS);
  Tool.clearArgumentsAdjusters();
  std::vector<std::string> Deps;
  TestDependencyScanningAction Action(Deps);
  Tool.run(&Action);
  using llvm::sys::path::convert_to_slash;
  // The first invocation should return dependencies in order of access.
  ASSERT_EQ(Deps.size(), 3u);
  EXPECT_EQ(convert_to_slash(Deps[0]), "/root/test.cpp");
  EXPECT_EQ(convert_to_slash(Deps[1]), "/root/symlink.h");
  EXPECT_EQ(convert_to_slash(Deps[2]), "/root/header.h");

  // The file manager should still have two FileEntries, as one file is a
  // hardlink.
  FileManager &Files = Tool.getFiles();
  EXPECT_EQ(Files.getNumUniqueRealFiles(), 2u);

  Deps.clear();
  Tool.run(&Action);
  // The second invocation should have the same order of dependencies.
  ASSERT_EQ(Deps.size(), 3u);
  EXPECT_EQ(convert_to_slash(Deps[0]), "/root/test.cpp");
  EXPECT_EQ(convert_to_slash(Deps[1]), "/root/symlink.h");
  EXPECT_EQ(convert_to_slash(Deps[2]), "/root/header.h");

  EXPECT_EQ(Files.getNumUniqueRealFiles(), 2u);
}

TEST(DependencyScanner, ScanDepsReuseFilemanagerSkippedFile) {
  std::vector<std::string> Compilation = {"-c", "-E", "-MT", "test.cpp.o"};
  StringRef CWD = "/root";
  FixedCompilationDatabase CDB(CWD, Compilation);

  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);
  auto Sept = llvm::sys::path::get_separator();
  std::string HeaderPath =
      std::string(llvm::formatv("{0}root{0}header.h", Sept));
  std::string SymlinkPath =
      std::string(llvm::formatv("{0}root{0}symlink.h", Sept));
  std::string TestPath = std::string(llvm::formatv("{0}root{0}test.cpp", Sept));
  std::string Test2Path =
      std::string(llvm::formatv("{0}root{0}test2.cpp", Sept));

  VFS->addFile(HeaderPath, 0,
               llvm::MemoryBuffer::getMemBuffer("#pragma once\n"));
  VFS->addHardLink(SymlinkPath, HeaderPath);
  VFS->addFile(TestPath, 0,
               llvm::MemoryBuffer::getMemBuffer(
                   "#include \"header.h\"\n#include \"symlink.h\"\n"));
  VFS->addFile(Test2Path, 0,
               llvm::MemoryBuffer::getMemBuffer(
                   "#include \"symlink.h\"\n#include \"header.h\"\n"));

  ClangTool Tool(CDB, {"test.cpp", "test2.cpp"},
                 std::make_shared<PCHContainerOperations>(), VFS);
  Tool.clearArgumentsAdjusters();
  std::vector<std::string> Deps;
  TestDependencyScanningAction Action(Deps);
  Tool.run(&Action);
  using llvm::sys::path::convert_to_slash;
  ASSERT_EQ(Deps.size(), 6u);
  EXPECT_EQ(convert_to_slash(Deps[0]), "/root/test.cpp");
  EXPECT_EQ(convert_to_slash(Deps[1]), "/root/header.h");
  EXPECT_EQ(convert_to_slash(Deps[2]), "/root/symlink.h");
  EXPECT_EQ(convert_to_slash(Deps[3]), "/root/test2.cpp");
  EXPECT_EQ(convert_to_slash(Deps[4]), "/root/symlink.h");
  EXPECT_EQ(convert_to_slash(Deps[5]), "/root/header.h");
}

TEST(DependencyScanner, ScanDepsReuseFilemanagerHasInclude) {
  std::vector<std::string> Compilation = {"-c", "-E", "-MT", "test.cpp.o"};
  StringRef CWD = "/root";
  FixedCompilationDatabase CDB(CWD, Compilation);

  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);
  auto Sept = llvm::sys::path::get_separator();
  std::string HeaderPath =
      std::string(llvm::formatv("{0}root{0}header.h", Sept));
  std::string SymlinkPath =
      std::string(llvm::formatv("{0}root{0}symlink.h", Sept));
  std::string TestPath = std::string(llvm::formatv("{0}root{0}test.cpp", Sept));

  VFS->addFile(HeaderPath, 0, llvm::MemoryBuffer::getMemBuffer("\n"));
  VFS->addHardLink(SymlinkPath, HeaderPath);
  VFS->addFile(
      TestPath, 0,
      llvm::MemoryBuffer::getMemBuffer("#if __has_include(\"header.h\") && "
                                       "__has_include(\"symlink.h\")\n#endif"));

  ClangTool Tool(CDB, {"test.cpp", "test.cpp"},
                 std::make_shared<PCHContainerOperations>(), VFS);
  Tool.clearArgumentsAdjusters();
  std::vector<std::string> Deps;
  TestDependencyScanningAction Action(Deps);
  Tool.run(&Action);
  using llvm::sys::path::convert_to_slash;
  ASSERT_EQ(Deps.size(), 6u);
  EXPECT_EQ(convert_to_slash(Deps[0]), "/root/test.cpp");
  EXPECT_EQ(convert_to_slash(Deps[1]), "/root/header.h");
  EXPECT_EQ(convert_to_slash(Deps[2]), "/root/symlink.h");
  EXPECT_EQ(convert_to_slash(Deps[3]), "/root/test.cpp");
  EXPECT_EQ(convert_to_slash(Deps[4]), "/root/header.h");
  EXPECT_EQ(convert_to_slash(Deps[5]), "/root/symlink.h");
}

TEST(DependencyScanner, ScanDepsWithFS) {
  std::vector<std::string> CommandLine = {"clang",
                                          "-target",
                                          "x86_64-apple-macosx10.7",
                                          "-c",
                                          "test.cpp",
                                          "-o"
                                          "test.cpp.o"};
  StringRef CWD = "/root";

  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);
  auto Sept = llvm::sys::path::get_separator();
  std::string HeaderPath =
      std::string(llvm::formatv("{0}root{0}header.h", Sept));
  std::string TestPath = std::string(llvm::formatv("{0}root{0}test.cpp", Sept));

  VFS->addFile(HeaderPath, 0, llvm::MemoryBuffer::getMemBuffer("\n"));
  VFS->addFile(TestPath, 0,
               llvm::MemoryBuffer::getMemBuffer("#include \"header.h\"\n"));

  DependencyScanningServiceOptions Opts;
  Opts.MakeVFS = [&] { return VFS; };
  DependencyScanningService Service(std::move(Opts));
  DependencyScanningTool ScanTool(Service);

  TextDiagnosticBuffer DiagConsumer;
  std::optional<std::string> DepFile = ScanTool.getDependencyFile(
      CommandLine, CWD, CallbackActionController::lookupUnreachableModuleOutput,
      DiagConsumer);
  ASSERT_TRUE(DepFile.has_value());
  EXPECT_EQ(llvm::sys::path::convert_to_slash(*DepFile),
            "test.cpp.o: /root/test.cpp /root/header.h\n");
}

TEST(DependencyScanner, ScanDepsWithModuleLookup) {
  std::vector<std::string> CommandLine = {
      "clang",
      "-target",
      "x86_64-apple-macosx10.7",
      "-c",
      "test.m",
      "-o"
      "test.m.o",
      "-fmodules",
      "-I/root/SomeSources",
  };
  StringRef CWD = "/root";

  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);
  auto Sept = llvm::sys::path::get_separator();
  std::string OtherPath =
      std::string(llvm::formatv("{0}root{0}SomeSources{0}other.h", Sept));
  std::string TestPath = std::string(llvm::formatv("{0}root{0}test.m", Sept));

  VFS->addFile(OtherPath, 0, llvm::MemoryBuffer::getMemBuffer("\n"));
  VFS->addFile(TestPath, 0, llvm::MemoryBuffer::getMemBuffer("@import Foo;\n"));

  struct InterceptorFS : llvm::vfs::ProxyFileSystem {
    std::vector<std::string> StatPaths;
    std::vector<std::string> ReadFiles;

    InterceptorFS(IntrusiveRefCntPtr<FileSystem> UnderlyingFS)
        : ProxyFileSystem(UnderlyingFS) {}

    llvm::ErrorOr<llvm::vfs::Status> status(const Twine &Path) override {
      StatPaths.push_back(Path.str());
      return ProxyFileSystem::status(Path);
    }

    llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
    openFileForRead(const Twine &Path) override {
      ReadFiles.push_back(Path.str());
      return ProxyFileSystem::openFileForRead(Path);
    }
  };

  auto InterceptFS = llvm::makeIntrusiveRefCnt<InterceptorFS>(VFS);

  DependencyScanningServiceOptions Opts;
  Opts.MakeVFS = [&] { return InterceptFS; };
  DependencyScanningService Service(std::move(Opts));
  DependencyScanningTool ScanTool(Service);

  // This will fail with "fatal error: module 'Foo' not found" but it doesn't
  // matter, the point of the test is to check that files are not read
  // unnecessarily.
  TextDiagnosticBuffer DiagConsumer;
  std::optional<std::string> DepFile = ScanTool.getDependencyFile(
      CommandLine, CWD, CallbackActionController::lookupUnreachableModuleOutput,
      DiagConsumer);
  ASSERT_FALSE(DepFile.has_value());

  EXPECT_TRUE(!llvm::is_contained(InterceptFS->StatPaths, OtherPath));
  EXPECT_EQ(InterceptFS->ReadFiles, std::vector<std::string>{"test.m"});
}

// When scanning from a TU buffer, the in-memory TU lives ONLY
// in the overlay filesystem built from that buffer, never on the base VFS. If
// DependencyScanningWorker::computeDependencies moves the overlay away before
// initializing the scan CompilerInstance, the scanner falls back to the base
// VFS, cannot find its input, and the scan fails.
TEST(DependencyScanner, ScanDepsTUBufferOverlayReachesScan) {
  std::vector<std::string> CommandLine = {
      "clang", "-target", "x86_64-apple-macosx10.7", "-c", "-o", "tu.o"};
  StringRef CWD = "/root";

  // Base VFS intentionally does NOT contain the TU file.
  auto VFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  VFS->setCurrentWorkingDirectory(CWD);

  DependencyScanningServiceOptions Opts;
  Opts.MakeVFS = [&] { return VFS; };
  DependencyScanningService Service(std::move(Opts));
  DependencyScanningTool ScanTool(Service);

  auto Sept = llvm::sys::path::get_separator();
  std::string TUPath = std::string(llvm::formatv("{0}root{0}tu.c", Sept));
  auto TU = llvm::MemoryBuffer::getMemBuffer("int main(void) { return 0; }\n",
                                             TUPath);

  TextDiagnosticBuffer DiagConsumer;
  llvm::DenseSet<ModuleID> AlreadySeen;
  auto Result = ScanTool.getTranslationUnitDependencies(
      CommandLine, CWD, DiagConsumer, AlreadySeen,
      CallbackActionController::lookupUnreachableModuleOutput,
      TU->getMemBufferRef());
  ASSERT_TRUE(Result.has_value());
  EXPECT_TRUE(llvm::any_of(Result->FileDeps,
                           [](StringRef F) { return F.contains("tu.c"); }));
}

// Modules compiled asynchronously run on a VFS of their own. It must expose
// the same files as the VFS of the scan they are compiled for, including the
// ones that only exist in the file system overlaid for that scan or in the
// file system local to its worker. Neither of these needs to be thread-safe.
TEST(DependencyScanner, AsyncModuleCompilesSeeOverlayAndLocalFS) {
  SmallString<128> Root;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("async-vfs-layers", Root));
  auto Path = [&](StringRef Rel) {
    SmallString<128> P(Root);
    llvm::sys::path::append(P, Rel);
    llvm::sys::path::native(P);
    return std::string(P);
  };
  auto Write = [&](StringRef Rel, StringRef Contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(
        llvm::sys::path::parent_path(Path(Rel))));
    std::error_code EC;
    llvm::raw_fd_ostream OS(Path(Rel), EC);
    ASSERT_FALSE(EC);
    OS << Contents;
  };
  Write("include/module.modulemap",
        "module A { header \"a.h\" }\nmodule B { header \"b.h\" }\n");
  Write("include/a.h", "#include \"from_overlay.h\"\n");
  Write("include/b.h", "#include \"from_local.h\"\n");
  Write("tu.c", "#include \"a.h\"\n#include \"b.h\"\n");

  auto OverlayFS = llvm::makeIntrusiveRefCnt<ExclusiveAccessFS>();
  OverlayFS->addFile(Path("include/from_overlay.h"), "void overlay(void);\n");

  std::vector<std::string> CommandLine = {"clang",
                                          "-fmodules",
                                          "-fmodules-cache-path=" +
                                              Path("cache"),
                                          "-I" + Path("include"),
                                          "-c",
                                          "tu.c",
                                          "-o",
                                          "tu.o"};

  for (bool Async : {false, true}) {
    SCOPED_TRACE(Async ? "async" : "sync");
    llvm::sys::fs::remove_directories(Path("cache"));
    std::string LogPath = Path(Async ? "async.log" : "sync.log");

    std::optional<TranslationUnitDeps> Result;
    TextDiagnosticBuffer DiagConsumer;
    std::atomic<unsigned> NumLocalFS = 0;
    {
      DependencyScanningServiceOptions Opts;
      Opts.AsyncScanModules = Async;
      Opts.AsyncScanModulesThreads = 2;
      Opts.LogPath = LogPath;
      DependencyScanningService Service(std::move(Opts));
      DependencyScanningWorker Worker(Service, [&] {
        ++NumLocalFS;
        auto LocalFS =
            llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
        LocalFS->addFile(
            Path("include/from_local.h"), 0,
            llvm::MemoryBuffer::getMemBuffer("void local(void);\n"));
        return LocalFS;
      });

      llvm::DenseSet<ModuleID> AlreadySeen;
      FullDependencyConsumer Consumer(AlreadySeen);
      auto LookupOutput = [&](const ModuleDeps &MD, ModuleOutputKind) {
        return Path("out/" + MD.ID.ModuleName + ".pcm");
      };
      CallbackActionController Controller(LookupOutput);
      ASSERT_TRUE(tooling::computeDependencies(Worker, Root, CommandLine,
                                               Consumer, Controller,
                                               DiagConsumer, OverlayFS));
      Result = Consumer.takeTranslationUnitDeps();
    }
    EXPECT_EQ(DiagConsumer.getNumErrors(), 0u);

    auto ModuleDependsOn = [&](StringRef Module, StringRef Filename) {
      for (const ModuleDeps &MD : Result->ModuleGraph) {
        if (MD.ID.ModuleName != Module)
          continue;
        bool Found = false;
        MD.forEachFileDep([&](StringRef File) {
          Found |= llvm::sys::path::filename(File) == Filename;
        });
        return Found;
      }
      return false;
    };
    ASSERT_EQ(Result->ModuleGraph.size(), 2u);
    EXPECT_TRUE(ModuleDependsOn("A", "from_overlay.h"));
    EXPECT_TRUE(ModuleDependsOn("B", "from_local.h"));

    // The worker and each module compile get a local file system of their
    // own.
    EXPECT_EQ(NumLocalFS, Async ? 3u : 1u);
    EXPECT_EQ(OverlayFS->Overlaps, 0u);

    // Make sure the modules were in fact compiled asynchronously rather than
    // by the scan on its own VFS.
    auto Log = llvm::MemoryBuffer::getFile(LogPath);
    ASSERT_TRUE(Log);
    EXPECT_EQ((*Log)->getBuffer().count("pcm_compile: "), 2u);
    EXPECT_EQ((*Log)->getBuffer().count("async pcm_compile: "),
              Async ? 2u : 0u);
  }

  llvm::sys::fs::remove_directories(Root);
}

// The caller may modify or destroy the file system it overlaid for a scan as
// soon as the scan returns, while modules discovered on behalf of the scan may
// still be compiling. These compiles must not access the overlay anymore, nor
// write PCMs whose contents could depend on it. They also must not keep later
// scans from compiling the modules asynchronously.
TEST(DependencyScanner, AsyncModuleCompilesLetGoOfOverlay) {
  SmallString<128> Root;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("async-overlay-gone", Root));
  auto Path = [&](StringRef Rel) {
    SmallString<128> P(Root);
    llvm::sys::path::append(P, Rel);
    llvm::sys::path::native(P);
    return std::string(P);
  };
  auto Write = [&](StringRef Rel, StringRef Contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(
        llvm::sys::path::parent_path(Path(Rel))));
    std::error_code EC;
    llvm::raw_fd_ostream OS(Path(Rel), EC);
    ASSERT_FALSE(EC);
    OS << Contents;
  };
  // Discovering the modules of tu.c enters c.h, which starts like a header
  // with an include guard. The scan itself skips its contents, since module
  // A defines X, so B only gets compiled speculatively.
  Write("include/module.modulemap",
        "module A { header \"a.h\" }\nmodule B { header \"b.h\" }\n");
  Write("include/a.h", "#include \"a2.h\"\n#define X\n");
  Write("include/a2.h", "#include \"from_overlay.h\"\n");
  Write("include/c.h", "#ifndef X\n#include \"b.h\"\n#endif\n");
  Write("include/b.h", "#include \"b2.h\"\n");
  Write("include/b2.h", "void b(void);\n");
  Write("tu.c", "#include \"a.h\"\n#include \"c.h\"\n");
  Write("tu-b.c", "#include \"b.h\"\n");

  // Keep the compile of B in the middle of reading b2.h until the first scan
  // returned, and make sure it gets there before that.
  std::promise<void> BReached, Release;
  std::shared_future<void> BReachedFuture = BReached.get_future().share();
  std::shared_future<void> ReleaseFuture = Release.get_future().share();
  std::once_flag BReachedOnce;
  bool Released = false;
  llvm::scope_exit ReleaseOnExit([&] {
    if (!Released)
      Release.set_value();
  });

  std::string LogPath = Path("log.txt");
  auto OverlayFS = llvm::makeIntrusiveRefCnt<ExclusiveAccessFS>();
  OverlayFS->addFile(Path("include/from_overlay.h"), "void a(void);\n");
  {
    DependencyScanningServiceOptions Opts;
    Opts.AsyncScanModules = true;
    Opts.AsyncScanModulesThreads = 3;
    Opts.LogPath = LogPath;
    Opts.MakeVFS = [&] {
      return llvm::makeIntrusiveRefCnt<AccessHookFS>(
          llvm::vfs::createPhysicalFileSystem(), [&](StringRef File) {
            StringRef Name = llvm::sys::path::filename(File);
            if (Name == "a2.h") {
              BReachedFuture.wait();
            } else if (Name == "b2.h") {
              std::call_once(BReachedOnce, [&] { BReached.set_value(); });
              ReleaseFuture.wait();
            }
          });
    };
    DependencyScanningService Service(std::move(Opts));
    DependencyScanningWorker Worker(Service);

    auto Scan = [&](StringRef TU,
                    IntrusiveRefCntPtr<llvm::vfs::FileSystem> OverlayFS) {
      std::vector<std::string> CommandLine = {"clang",
                                              "-fmodules",
                                              "-fmodules-cache-path=" +
                                                  Path("cache"),
                                              "-I" + Path("include"),
                                              "-c",
                                              TU.str(),
                                              "-o",
                                              "tu.o"};
      llvm::DenseSet<ModuleID> AlreadySeen;
      FullDependencyConsumer Consumer(AlreadySeen);
      auto LookupOutput = [&](const ModuleDeps &MD, ModuleOutputKind) {
        return Path("out/" + MD.ID.ModuleName + ".pcm");
      };
      CallbackActionController Controller(LookupOutput);
      TextDiagnosticBuffer DiagConsumer;
      bool Success =
          tooling::computeDependencies(Worker, Root, CommandLine, Consumer,
                                       Controller, DiagConsumer, OverlayFS);
      EXPECT_TRUE(Success);
      EXPECT_EQ(DiagConsumer.getNumErrors(), 0u);
      std::vector<std::string> Modules;
      for (const ModuleDeps &MD :
           Consumer.takeTranslationUnitDeps().ModuleGraph)
        Modules.push_back(MD.ID.ModuleName);
      return Modules;
    };

    EXPECT_EQ(Scan("tu.c", OverlayFS), std::vector<std::string>{"A"});
    // The overlay is the caller's again.
    EXPECT_EQ(OverlayFS->UseCount(), 1u);
    OverlayFS->close();
    OverlayFS->addFile(Path("include/b2.h"), "#error from the overlay\n");
    Released = true;
    Release.set_value();

    // Wait for the compile of B to give up.
    ModuleCacheEntries &Entries = Service.getModuleCacheEntries();
    ModuleCacheEntry *BEntry = nullptr;
    {
      std::lock_guard<std::mutex> Lock(Entries.Mutex);
      for (const auto &Entry : Entries.Map)
        if (llvm::sys::path::filename(Entry.getKey()).starts_with("B-"))
          BEntry = Entry.getValue().get();
    }
    ASSERT_TRUE(BEntry);
    {
      std::unique_lock<std::mutex> Lock(BEntry->Mutex);
      ASSERT_TRUE(BEntry->CondVar.wait_for(Lock, std::chrono::minutes(1),
                                           [&] { return !BEntry->Locked; }));
    }

    EXPECT_EQ(Scan("tu-b.c", nullptr), std::vector<std::string>{"B"});
  }
  EXPECT_EQ(OverlayFS->Overlaps, 0u);
  EXPECT_EQ(OverlayFS->CallsAfterClose, 0u);

  // B got compiled twice, asynchronously both times, but only the second
  // compile wrote its PCM.
  auto Log = llvm::MemoryBuffer::getFile(LogPath);
  ASSERT_TRUE(Log);
  SmallVector<StringRef> Lines;
  (*Log)->getBuffer().split(Lines, '\n');
  auto CountLines = [&](StringRef Event, StringRef File) {
    return llvm::count_if(Lines, [&](StringRef Line) {
      return Line.contains(Event) && Line.contains(File);
    });
  };
  EXPECT_EQ(CountLines("async pcm_compile: ", "B-"), 2);
  EXPECT_EQ(CountLines("pcm_write: ", "B-"), 1);

  llvm::sys::fs::remove_directories(Root);
}

// Scans the same translation units from several threads, synchronously and
// with modules compiled asynchronously (with fewer threads allowed to run than
// there are scans, so that they keep handing their slots over), and expects
// the very same module graphs.
TEST(DependencyScanner, AsyncScanMatchesSyncUnderContention) {
  SmallString<128> Root;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("async-stress", Root));
  auto Path = [&](StringRef Rel) {
    SmallString<128> P(Root);
    llvm::sys::path::append(P, Rel);
    llvm::sys::path::native(P);
    return std::string(P);
  };
  auto Write = [&](StringRef Rel, StringRef Contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(
        llvm::sys::path::parent_path(Path(Rel))));
    std::error_code EC;
    llvm::raw_fd_ostream OS(Path(Rel), EC);
    ASSERT_FALSE(EC);
    OS << Contents;
  };

  // A chain M0 -> M1 -> ... with shortcuts, so that modules are reachable
  // through several importers at once.
  constexpr unsigned NumModules = 12, NumContexts = 4, NumTUs = 6;
  std::string ModuleMap;
  for (unsigned I = 0; I != NumModules; ++I) {
    ModuleMap += llvm::formatv("module M{0} {{ header \"m{0}.h\" }\n", I);
    std::string Header = llvm::formatv("#ifndef M{0}_H\n#define M{0}_H\n", I);
    for (unsigned Next : {I + 1, I + 3, I + 4})
      if (Next < NumModules)
        Header += llvm::formatv("#include \"m{0}.h\"\n", Next);
    Header += "#if CTX % 2\nvoid odd(void);\n#endif\n#endif\n";
    Write(llvm::formatv("include/m{0}.h", I).str(), Header);
  }
  Write("include/module.modulemap", ModuleMap);
  for (unsigned T = 0; T != NumTUs; ++T)
    Write(llvm::formatv("tu{0}.c", T).str(),
          llvm::formatv("#include \"m{0}.h\"\n#include \"m{1}.h\"\n", T,
                        (T * 5 + 2) % NumModules)
              .str());

  using Graph = std::vector<std::string>;
  auto Scan = [&](bool Async, StringRef CacheDir) {
    std::vector<Graph> Results(NumContexts * NumTUs);
    DependencyScanningServiceOptions Opts;
    Opts.AsyncScanModules = Async;
    Opts.AsyncScanModulesThreads = 3;
    Opts.FlushModuleCache = false;
    DependencyScanningService Service(std::move(Opts));
    std::atomic<unsigned> Next = 0;
    std::atomic<bool> Failed = false;
    std::vector<std::thread> Threads;
    for (unsigned Thread = 0; Thread != 6; ++Thread)
      Threads.emplace_back([&] {
        DependencyScanningTool ScanTool(Service);
        for (unsigned I = Next++; I < Results.size(); I = Next++) {
          unsigned Ctx = I % NumContexts, TU = I / NumContexts;
          std::vector<std::string> CommandLine = {
              "clang",
              "-fmodules",
              "-fmodules-cache-path=" + Path(CacheDir),
              "-I" + Path("include"),
              "-DCTX=" + std::to_string(Ctx),
              "-c",
              Path(llvm::formatv("tu{0}.c", TU).str()),
              "-o",
              "tu.o"};
          TextDiagnosticBuffer DiagConsumer;
          auto LookupOutput = [&](const ModuleDeps &MD, ModuleOutputKind) {
            return Path("out/" + MD.ID.ModuleName + ".pcm");
          };
          auto Result = ScanTool.getTranslationUnitDependencies(
              CommandLine, Root, DiagConsumer, {}, LookupOutput);
          if (!Result) {
            Failed = true;
            continue;
          }
          Graph &G = Results[I];
          for (const ModuleDeps &MD : Result->ModuleGraph) {
            std::string Line = MD.ID.ModuleName + "@" + MD.ID.ContextHash + ":";
            for (const ModuleID &Dep : MD.ClangModuleDeps)
              Line += " " + Dep.ModuleName;
            MD.forEachFileDep([&](StringRef File) {
              Line += " " + llvm::sys::path::filename(File).str();
            });
            G.push_back(std::move(Line));
          }
          llvm::sort(G);
        }
      });
    for (std::thread &Thread : Threads)
      Thread.join();
    EXPECT_FALSE(Failed);
    return Results;
  };

  std::vector<Graph> Sync = Scan(false, "cache-sync");
  for (unsigned Round = 0; Round != 3; ++Round) {
    SCOPED_TRACE(Round);
    std::vector<Graph> Async =
        Scan(true, llvm::formatv("cache-async-{0}", Round).str());
    ASSERT_EQ(Sync.size(), Async.size());
    for (unsigned I = 0; I != Sync.size(); ++I) {
      EXPECT_FALSE(Sync[I].empty());
      EXPECT_EQ(Sync[I], Async[I]) << "scan " << I;
    }
  }

  llvm::sys::fs::remove_directories(Root);
}

// A service is tied to a single build, so a path invalidated after the service
// built a module depending on it doesn't cause a rebuild. Rebuilding would
// write a different module file than the one already in the service's module
// cache.
TEST(DependencyScanner, InvalidatedPathAfterModuleBuilt) {
  SmallString<128> Root;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("invalidated-path", Root));
  auto Path = [&](StringRef Rel) {
    SmallString<128> P(Root);
    llvm::sys::path::append(P, Rel);
    llvm::sys::path::native(P);
    return std::string(P);
  };
  auto Write = [&](StringRef Rel, StringRef Contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(
        llvm::sys::path::parent_path(Path(Rel))));
    std::error_code EC;
    llvm::raw_fd_ostream OS(Path(Rel), EC);
    ASSERT_FALSE(EC);
    OS << Contents;
  };
  Write("include/module.modulemap", "module Umb { umbrella \"dir\" }\n");
  Write("include/dir/a.h", "");
  Write("tu.c", "#include \"dir/a.h\"\n");

  std::vector<std::string> CommandLine = {"clang",
                                          "-fmodules",
                                          "-fmodules-cache-path=" +
                                              Path("cache"),
                                          "-I" + Path("include"),
                                          "-c",
                                          "tu.c",
                                          "-o",
                                          "tu.o"};

  DependencyScanningServiceOptions Opts;
  Opts.ValidateAgainstInvalidatedPaths = true;
  DependencyScanningService Service(std::move(Opts));
  DependencyScanningTool ScanTool(Service);
  auto ScanModuleFileDeps = [&]() -> std::vector<std::string> {
    TextDiagnosticBuffer DiagConsumer;
    auto Result = ScanTool.getTranslationUnitDependencies(
        CommandLine, Root, DiagConsumer, {},
        [&](const ModuleDeps &MD, ModuleOutputKind) {
          return Path("out/" + MD.ID.ModuleName + ".pcm");
        });
    if (!Result || Result->ModuleGraph.size() != 1)
      return {};
    std::vector<std::string> Deps;
    Result->ModuleGraph[0].forEachFileDep([&](StringRef File) {
      Deps.push_back(llvm::sys::path::filename(File).str());
    });
    return Deps;
  };

  std::vector<std::string> Expected = {"module.modulemap", "a.h"};
  EXPECT_EQ(ScanModuleFileDeps(), Expected);

  Write("include/dir/b.h", "");
  Service.addInvalidatedPath(Path("include/dir"));
  EXPECT_EQ(ScanModuleFileDeps(), Expected);

  llvm::sys::fs::remove_directories(Root);
}

/// Test fixture for module map resolution without module loading.
class GetModuleMapsForModulesTest : public ::testing::Test {
protected:
  GetModuleMapsForModulesTest()
      : VFS(llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>()),
        Service(makeServiceOptions(VFS)), ScanTool(Service) {
    VFS->setCurrentWorkingDirectory(CWD);
  }

  void addFile(StringRef Path, StringRef Contents) {
    VFS->addFile(Path, 0, llvm::MemoryBuffer::getMemBufferCopy(Contents));
  }

  /// Wrapper to get the defined modulemaps for /p ModuleNames, without loading.
  std::optional<llvm::StringMap<std::string>>
  getModuleMaps(ArrayRef<std::string> CommandLine,
                ArrayRef<StringRef> ModuleNames,
                DiagnosticConsumer &DiagConsumer) {
    CallbackActionController Controller(
        CallbackActionController::lookupUnreachableModuleOutput);
    return ScanTool.getModuleMapsForModules(CWD, CommandLine, DiagConsumer,
                                            Controller, ModuleNames);
  }

  /// Get the modulemap that defines the module \p Name by doing a full module
  /// load. If not found, return an empty string.
  std::string scanModuleMapFile(ArrayRef<std::string> CommandLine,
                                StringRef Name,
                                DiagnosticConsumer &DiagConsumer) {
    llvm::DenseSet<ModuleID> AlreadySeen;
    FullDependencyConsumer Consumer(AlreadySeen);
    auto LookupModuleOutput = [](const ModuleDeps &MD, ModuleOutputKind) {
      return "/root/out/" + MD.ID.ModuleName + ".pcm";
    };
    CallbackActionController Controller(LookupModuleOutput);
    bool Queried = false;
    auto GetNextName = [&Queried, Name]() -> std::optional<std::string> {
      if (Queried)
        return std::nullopt;
      Queried = true;
      return Name.str();
    };
    if (!ScanTool.getByNameDependencies(CWD, CommandLine, DiagConsumer,
                                        Controller, GetNextName, Consumer))
      return "";
    TranslationUnitDeps Deps = Consumer.takeTranslationUnitDeps();
    for (const ModuleDeps &MD : Deps.ModuleGraph)
      if (MD.ID.ModuleName == Name)
        return MD.ClangModuleMapFile;
    return "";
  }

  static constexpr StringRef CWD = "/root";
  IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> VFS;
  DependencyScanningService Service;
  DependencyScanningTool ScanTool;

private:
  static DependencyScanningServiceOptions
  makeServiceOptions(IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> VFS) {
    DependencyScanningServiceOptions Opts;
    Opts.MakeVFS = [VFS] { return VFS; };
    return Opts;
  }
};

TEST_F(GetModuleMapsForModulesTest, Found) {
  std::vector<std::string> CommandLine = {
      "clang",     "-target",  "x86_64-apple-macosx10.7",
      "-c",        "test.m",   "-fmodules",
      "-I/root/a", "-I/root/b"};
  addFile("/root/test.m", "\n");
  addFile("/root/a/module.modulemap", "module A { header \"a.h\" }\n");
  addFile("/root/a/a.h", "\n");
  addFile("/root/b/module.modulemap", "module B { header \"b.h\" }\n");
  addFile("/root/b/b.h", "\n");

  TextDiagnosticBuffer DiagConsumer;
  std::optional<llvm::StringMap<std::string>> ModuleMaps =
      getModuleMaps(CommandLine, {"A", "B"}, DiagConsumer);
  ASSERT_TRUE(ModuleMaps);
  using llvm::sys::path::convert_to_slash;
  EXPECT_EQ(ModuleMaps->size(), 2u);
  EXPECT_EQ(convert_to_slash(ModuleMaps->lookup("A")),
            "/root/a/module.modulemap");
  EXPECT_EQ(convert_to_slash(ModuleMaps->lookup("B")),
            "/root/b/module.modulemap");
}

// Verify a module provided by a prebuilt module file is omitted, even though
// it's resolvable through search paths.
TEST_F(GetModuleMapsForModulesTest, PrebuiltModule) {
  // Set up a scenario where 'A' is a prebuilt module but its modulemap is
  // resolved during the lookup for a different module 'B'.
  std::vector<std::string> CommandLine = {
      "clang",  "-target",   "x86_64-apple-macosx10.7",     "-c",
      "test.m", "-fmodules", "-fmodule-file=A=/root/a.pcm", "-I/root/a"};
  addFile("/root/test.m", "\n");
  addFile("/root/a.pcm", "");
  addFile("/root/a/module.modulemap", "module A { header \"a.h\" }\n"
                                      "module B { header \"b.h\" }\n");
  addFile("/root/a/a.h", "\n");
  addFile("/root/a/b.h", "\n");

  TextDiagnosticBuffer DiagConsumer;
  std::optional<llvm::StringMap<std::string>> ModuleMaps =
      getModuleMaps(CommandLine, {"A", "B"}, DiagConsumer);
  ASSERT_TRUE(ModuleMaps);
  EXPECT_EQ(ModuleMaps->size(), 1u);
  EXPECT_EQ(llvm::sys::path::convert_to_slash(ModuleMaps->lookup("B")),
            "/root/a/module.modulemap");
  EXPECT_FALSE(ModuleMaps->contains("A"));
}

// Verify a module that is not found is omitted, leaving an empty result.
TEST_F(GetModuleMapsForModulesTest, NotFound) {
  std::vector<std::string> CommandLine = {
      "clang",     "-target",  "x86_64-apple-macosx10.7", "-c", "test.m",
      "-fmodules", "-I/root/a"};
  addFile("/root/test.m", "\n");
  addFile("/root/a/a.h", "\n");

  TextDiagnosticBuffer DiagConsumer;
  std::optional<llvm::StringMap<std::string>> ModuleMaps =
      getModuleMaps(CommandLine, {"Missing"}, DiagConsumer);
  ASSERT_TRUE(ModuleMaps);
  EXPECT_TRUE(ModuleMaps->empty());
}

// Verify a modulemap that can only be resolved with subdirectory search, fails
// when disabled but passes otherwise.
TEST_F(GetModuleMapsForModulesTest, SubdirectorySearch) {
  addFile("/root/test.m", "\n");
  addFile("/root/a/Sub/module.modulemap", "module A { header \"a.h\" }\n");
  addFile("/root/a/Sub/a.h", "\n");

  SmallString<128> CacheDir;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("subdirectory-search", CacheDir));

  std::pair<StringRef, StringRef> Cases[] = {
      {"-fmodulemap-allow-subdirectory-search", "/root/a/Sub/module.modulemap"},
      {"-fno-modulemap-allow-subdirectory-search", ""}};
  for (auto [Flag, Expected] : Cases) {
    SCOPED_TRACE(Flag);
    std::vector<std::string> CommandLine = {
        "clang",     "-target", "x86_64-apple-macosx10.7",
        "-c",        "test.m",  "-fmodules",
        "-I/root/a", Flag.str()};
    CommandLine.push_back(("-fmodules-cache-path=" + CacheDir).str());

    TextDiagnosticBuffer ScanDiags;
    EXPECT_EQ(llvm::sys::path::convert_to_slash(
                  scanModuleMapFile(CommandLine, "A", ScanDiags)),
              Expected);

    TextDiagnosticBuffer LookupDiags;
    std::optional<llvm::StringMap<std::string>> ModuleMaps =
        getModuleMaps(CommandLine, {"A"}, LookupDiags);
    ASSERT_TRUE(ModuleMaps);
    EXPECT_EQ(llvm::sys::path::convert_to_slash(ModuleMaps->lookup("A")),
              Expected);
  }
}

// Verify a command line that cannot be set up reports
// an error.
TEST_F(GetModuleMapsForModulesTest, IllFormedCommandLine) {
  std::vector<std::string> CommandLine = {"clang", "-cc1", "-not-a-real-flag"};

  TextDiagnosticBuffer DiagConsumer;
  std::optional<llvm::StringMap<std::string>> ModuleMaps =
      getModuleMaps(CommandLine, {"A"}, DiagConsumer);
  EXPECT_FALSE(ModuleMaps);
  ASSERT_NE(DiagConsumer.err_begin(), DiagConsumer.err_end());
  EXPECT_EQ(DiagConsumer.err_begin()->second,
            "unknown argument: '-not-a-real-flag'");
}

// Verify a resolution error isn't diagnosed by the lookup, but is by a
// later scan.
TEST_F(GetModuleMapsForModulesTest, SkipsRedefinition) {
  // Set up module redefinition error scenario.
  // Both search paths define a module named 'A', and the compiler
  // instance encounters both.
  std::vector<std::string> CommandLine = {
      "clang",     "-target",  "x86_64-apple-macosx10.7",
      "-c",        "test.m",   "-fmodules",
      "-I/root/a", "-I/root/b"};
  addFile("/root/test.m", "\n");
  addFile("/root/a/module.modulemap", "module A { header \"a.h\" }\n");
  addFile("/root/a/a.h", "\n");
  addFile("/root/b/module.modulemap", "module A { header \"a.h\" }\n"
                                      "module B { header \"b.h\" }\n");
  addFile("/root/b/a.h", "\n");
  addFile("/root/b/b.h", "\n");

  auto getErrors = [](TextDiagnosticBuffer &DiagConsumer) {
    std::vector<std::string> Errors;
    for (auto It = DiagConsumer.err_begin(); It != DiagConsumer.err_end(); ++It)
      Errors.push_back(It->second);
    return Errors;
  };

  TextDiagnosticBuffer LookupDiags;
  std::optional<llvm::StringMap<std::string>> ModuleMaps =
      getModuleMaps(CommandLine, {"A", "B"}, LookupDiags);
  ASSERT_TRUE(ModuleMaps);
  using llvm::sys::path::convert_to_slash;
  EXPECT_EQ(convert_to_slash(ModuleMaps->lookup("A")),
            "/root/a/module.modulemap");
  EXPECT_EQ(convert_to_slash(ModuleMaps->lookup("B")),
            "/root/b/module.modulemap");
  EXPECT_EQ(getErrors(LookupDiags), std::vector<std::string>{});

  TextDiagnosticBuffer ScanDiags;
  EXPECT_EQ(scanModuleMapFile(CommandLine, "B", ScanDiags), "");
  EXPECT_TRUE(
      llvm::is_contained(getErrors(ScanDiags), "redefinition of module 'A'"));
}

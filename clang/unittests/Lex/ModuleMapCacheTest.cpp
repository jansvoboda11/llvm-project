//===- unittests/Lex/ModuleMapCacheTest.cpp - Shared module map cache -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Lex/ModuleMapCache.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticLex.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Basic/TargetInfo.h"
#include "clang/Basic/TargetOptions.h"
#include "clang/Lex/HeaderSearch.h"
#include "clang/Lex/HeaderSearchOptions.h"
#include "clang/Lex/ModuleMap.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "gtest/gtest.h"

#include <atomic>
#include <thread>
#include <vector>

using namespace clang;

namespace {

llvm::MemoryBufferRef bufferRef(StringRef Text) {
  return llvm::MemoryBufferRef(Text, "module.modulemap");
}

TEST(ModuleMapCacheTest, SameContentsShareAnEntry) {
  ModuleMapCache Cache;
  std::string A = "module A { header \"a.h\" }\n";
  std::string B = A;
  const auto &EA = Cache.getOrParse(bufferRef(A));
  const auto &EB = Cache.getOrParse(bufferRef(B));
  EXPECT_EQ(&EA, &EB);
  ASSERT_TRUE(EA.OwnedBuffer);
  EXPECT_EQ(EA.OwnedBuffer->getBuffer(), A);

  // The entry doesn't refer to the buffers it was looked up with.
  const auto &MD = std::get<modulemap::ModuleDecl>(EA.Decls[0]);
  const auto &HD = std::get<modulemap::HeaderDecl>(MD.Decls[0]);
  A.assign(A.size(), 'x');
  B.assign(B.size(), 'x');
  EXPECT_EQ(HD.Path, "a.h");
  EXPECT_EQ(MD.Id[0].first, "A");
}

TEST(ModuleMapCacheTest, DifferentContentsDontShare) {
  ModuleMapCache Cache;
  const auto &EA = Cache.getOrParse(bufferRef("module A {}\n"));
  const auto &EB = Cache.getOrParse(bufferRef("module B {}\n"));
  const auto &EC = Cache.getOrParse(bufferRef("module A {}\n "));
  EXPECT_NE(&EA, &EB);
  EXPECT_NE(&EA, &EC);
  EXPECT_EQ(std::get<modulemap::ModuleDecl>(EB.Decls[0]).Id[0].first, "B");
}

TEST(ModuleMapCacheTest, HashCollisionsAreResolvedByContents) {
  ModuleMapCache Cache([](StringRef) -> uint64_t { return 42; });
  const auto &EA = Cache.getOrParse(bufferRef("module A {}\n"));
  const auto &EB = Cache.getOrParse(bufferRef("module B {}\n"));
  EXPECT_NE(&EA, &EB);
  EXPECT_EQ(&Cache.getOrParse(bufferRef("module A {}\n")), &EA);
  EXPECT_EQ(&Cache.getOrParse(bufferRef("module B {}\n")), &EB);
  EXPECT_EQ(std::get<modulemap::ModuleDecl>(EA.Decls[0]).Id[0].first, "A");
  EXPECT_EQ(std::get<modulemap::ModuleDecl>(EB.Decls[0]).Id[0].first, "B");
}

TEST(ModuleMapCacheTest, FailedParsesAreCachedWithDiagnostics) {
  ModuleMapCache Cache;
  const auto &E = Cache.getOrParse(bufferRef("module A {\n"));
  EXPECT_TRUE(E.Failed);
  EXPECT_FALSE(E.Diagnostics.empty());
  EXPECT_EQ(&Cache.getOrParse(bufferRef("module A {\n")), &E);
}

// Many threads looking up the same contents concurrently all get the same
// entry for each of them. Run with -fsanitize=thread to check for races.
TEST(ModuleMapCacheTest, ConcurrentLookups) {
  ModuleMapCache Cache;
  constexpr unsigned NumContents = 64, NumThreads = 8, NumRounds = 20;
  std::vector<std::string> Contents;
  for (unsigned I = 0; I != NumContents; ++I)
    Contents.push_back("module M" + std::to_string(I) + " { header \"h" +
                       std::to_string(I) + ".h\" }\n");

  std::vector<std::vector<const modulemap::ParsedModuleMapContents *>> Results(
      NumThreads,
      std::vector<const modulemap::ParsedModuleMapContents *>(NumContents));
  std::atomic<bool> Go(false);
  std::vector<std::thread> Threads;
  for (unsigned T = 0; T != NumThreads; ++T)
    Threads.emplace_back([&, T] {
      while (!Go.load())
        std::this_thread::yield();
      for (unsigned R = 0; R != NumRounds; ++R)
        for (unsigned I = 0; I != NumContents; ++I) {
          // Each thread visits the contents in a different order, and with
          // its own copy of the buffer.
          unsigned J = (I * (2 * T + 1) + R) % NumContents;
          std::string Copy = Contents[J];
          const auto &E = Cache.getOrParse(bufferRef(Copy));
          if (R == 0)
            Results[T][J] = &E;
          else
            EXPECT_EQ(Results[T][J], &E);
          const auto &MD = std::get<modulemap::ModuleDecl>(E.Decls[0]);
          EXPECT_EQ(MD.Id[0].first, "M" + std::to_string(J));
        }
    });
  Go = true;
  for (auto &T : Threads)
    T.join();
  for (unsigned T = 1; T != NumThreads; ++T)
    EXPECT_EQ(Results[T], Results[0]);
}

/// Collects the diagnostics it's given.
class CollectingDiagConsumer : public DiagnosticConsumer {
public:
  std::vector<StoredDiagnostic> Diags;

  void HandleDiagnostic(DiagnosticsEngine::Level Level,
                        const Diagnostic &Info) override {
    DiagnosticConsumer::HandleDiagnostic(Level, Info);
    Diags.emplace_back(Level, Info);
  }
};

/// The parts of a compiler instance that a ModuleMap needs.
struct Instance {
  IntrusiveRefCntPtr<llvm::vfs::InMemoryFileSystem> FS;
  FileSystemOptions FSOpts;
  FileManager FileMgr;
  DiagnosticOptions DiagOpts;
  CollectingDiagConsumer *Consumer;
  DiagnosticsEngine Diags;
  SourceManager SrcMgr;
  LangOptions LangOpts;
  std::shared_ptr<TargetOptions> TargetOpts;
  IntrusiveRefCntPtr<TargetInfo> Target;
  HeaderSearchOptions HSOpts;
  HeaderSearch HS;

  Instance(std::shared_ptr<ModuleMapCache> Cache, StringRef ModuleMap,
           unsigned Padding)
      : FS(llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>()),
        FileMgr(FSOpts, FS), Consumer(new CollectingDiagConsumer),
        Diags(DiagnosticIDs::create(), DiagOpts, Consumer),
        SrcMgr(Diags, FileMgr), TargetOpts(new TargetOptions),
        HS(HSOpts, SrcMgr, Diags, LangOpts, /*Target=*/nullptr) {
    TargetOpts->Triple = "arm64-apple-macosx";
    Target = TargetInfo::CreateTargetInfo(Diags, *TargetOpts);
    HS.setTarget(*Target);
    Diags.setSourceManager(&SrcMgr);
    if (Cache)
      HS.setModuleMapCache(std::move(Cache));
    // Shift the module map's FileID by a different amount in each instance.
    FS->addFile("/pad.h", 0,
                llvm::MemoryBuffer::getMemBufferCopy(std::string(Padding, ' ')));
    SrcMgr.createFileID(*FileMgr.getOptionalFileRef("/pad.h"), SourceLocation(),
                        SrcMgr::C_User);
    FS->addFile("/m/module.modulemap", 0,
                llvm::MemoryBuffer::getMemBufferCopy(ModuleMap));
    FS->addFile("/m/a.h", 0, llvm::MemoryBuffer::getMemBufferCopy(""));
  }

  bool parseAndLoad() {
    auto File = FileMgr.getOptionalFileRef("/m/module.modulemap");
    return HS.getModuleMap().parseAndLoadModuleMapFile(
        *File, /*IsSystem=*/false, /*ImplicitlyDiscovered=*/false,
        File->getDir());
  }

  bool parse() {
    auto File = FileMgr.getOptionalFileRef("/m/module.modulemap");
    return HS.getModuleMap().parseModuleMapFile(
        *File, /*IsSystem=*/false, /*ImplicitlyDiscovered=*/false,
        File->getDir());
  }

  /// The names of the loaded top-level modules, in load order.
  std::vector<std::string> loadModulesForHeader(StringRef Path) {
    FS->addFile(Path, 0, llvm::MemoryBuffer::getMemBufferCopy(""));
    HS.getModuleMap().loadParsedModulesForHeader(
        *FileMgr.getOptionalFileRef(Path));
    std::vector<std::string> Names;
    for (StringRef Name : {"A", "B", "C", "D", "E"})
      if (HS.getModuleMap().findModule(Name))
        Names.push_back(Name.str());
    return Names;
  }
};

// The modules that lazy module map loading loads for a header are the same
// whether the parsed module map file comes from the shared cache or not.
TEST(ModuleMapCacheTest, LazyLoadingIndexMatchesUnshared) {
  StringRef Text = "module A { header \"x/A.h\" }\n"
                   "module B { module Sub { header \"./a.h\" } }\n"
                   "module C { umbrella \"u\" }\n"
                   "framework module D { umbrella header \"D.h\" }\n"
                   "module E { header \"other.h\" }\n";
  auto Cache = std::make_shared<ModuleMapCache>();
  for (StringRef Header : {"/m/a.h", "/m/u/v/w.h", "/m/D.framework/Headers/x.h",
                           "/m/none.h"}) {
    std::vector<std::vector<std::string>> Results;
    for (bool Shared : {false, true, true}) {
      Instance I(Shared ? Cache : nullptr, Text, /*Padding=*/0);
      ASSERT_FALSE(I.parse());
      Results.push_back(I.loadModulesForHeader(Header));
    }
    EXPECT_EQ(Results[0], Results[1]) << Header;
    EXPECT_EQ(Results[0], Results[2]) << Header;
  }

  Instance I(Cache, Text, /*Padding=*/0);
  ASSERT_FALSE(I.parse());
  EXPECT_EQ(I.loadModulesForHeader("/m/a.h"),
            (std::vector<std::string>{"A", "B"}));
  Instance J(Cache, Text, /*Padding=*/0);
  ASSERT_FALSE(J.parse());
  EXPECT_EQ(J.loadModulesForHeader("/m/u/v/w.h"),
            (std::vector<std::string>{"C"}));
}

TEST(ModuleMapCacheTest, EachInstanceReportsDiagnosticsAtItsLocations) {
  auto Cache = std::make_shared<ModuleMapCache>();
  StringRef Text = "module A [unknown_attr] {\n"
                   "  header \"a.h\"\n"
                   "  module B { use A }\n"
                   "}\n";
  for (unsigned Padding : {0u, 100u, 0u}) {
    Instance I(Cache, Text, Padding);
    I.parseAndLoad();
    Module *M = I.HS.getModuleMap().findModule("A");
    ASSERT_TRUE(M);

    // The diagnostic from parsing and the one from loading.
    ASSERT_EQ(I.Consumer->Diags.size(), 2u);
    const StoredDiagnostic &W = I.Consumer->Diags[0];
    EXPECT_EQ(W.getID(), unsigned(diag::warn_mmap_unknown_attribute));
    PresumedLoc PL = I.SrcMgr.getPresumedLoc(W.getLocation());
    EXPECT_STREQ(PL.getFilename(), "/m/module.modulemap");
    EXPECT_EQ(PL.getLine(), 1u);
    EXPECT_EQ(PL.getColumn(), 11u);

    PL = I.SrcMgr.getPresumedLoc(M->DefinitionLoc);
    EXPECT_EQ(PL.getLine(), 1u);
    EXPECT_EQ(PL.getColumn(), 8u);

    const StoredDiagnostic &E = I.Consumer->Diags[1];
    EXPECT_EQ(E.getID(), unsigned(diag::err_mmap_use_decl_submodule));
    PL = I.SrcMgr.getPresumedLoc(E.getLocation());
    EXPECT_EQ(PL.getLine(), 3u);
    EXPECT_EQ(PL.getColumn(), 14u);
  }
}

} // namespace

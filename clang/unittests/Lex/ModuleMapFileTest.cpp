//===- unittests/Lex/ModuleMapFileTest.cpp - Module map parser tests ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Lex/ModuleMapFile.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticLex.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "gtest/gtest.h"

using namespace clang;
using namespace clang::modulemap;

namespace {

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

std::unique_ptr<ParsedModuleMapContents> parse(StringRef Text,
                                               unsigned Start = 0,
                                               bool Copy = false) {
  return parseModuleMapContents(llvm::MemoryBufferRef(Text, "module.modulemap"),
                                Start, Copy);
}

TEST(ModuleMapFileTest, LocationsAreOffsets) {
  StringRef Text = "module A {\n"
                   "  header \"a.h\"\n"
                   "  export *\n"
                   "}\n"
                   "extern module B \"b/module.modulemap\"\n";
  auto C = parse(Text);
  ASSERT_FALSE(C->Failed);
  EXPECT_EQ(C->StartOffset, 0u);
  EXPECT_EQ(C->EndOffset, Text.size());
  ASSERT_EQ(C->Decls.size(), 2u);

  const auto &MD = std::get<ModuleDecl>(C->Decls[0]);
  EXPECT_EQ(MD.Location.getOffset(), Text.find("module A"));
  ASSERT_EQ(MD.Id.size(), 1u);
  EXPECT_EQ(MD.Id[0].first, "A");
  EXPECT_EQ(MD.Id[0].second.getOffset(), Text.find("A {"));
  ASSERT_EQ(MD.Decls.size(), 2u);
  const auto &HD = std::get<HeaderDecl>(MD.Decls[0]);
  EXPECT_EQ(HD.Path, "a.h");
  EXPECT_EQ(HD.Location.getOffset(), Text.find("header"));
  EXPECT_EQ(HD.PathLoc.getOffset(), Text.find("\"a.h\""));
  // Strings point into the parsed buffer.
  EXPECT_EQ(HD.Path.data(), Text.data() + Text.find("a.h"));

  const auto &EMD = std::get<ExternModuleDecl>(C->Decls[1]);
  EXPECT_EQ(EMD.Location.getOffset(), Text.find("extern"));
  EXPECT_EQ(EMD.Path, "b/module.modulemap");
  EXPECT_TRUE(C->Diagnostics.empty());
}

TEST(ModuleMapFileTest, CopyBuffer) {
  std::string Text = "module A { header \"a.h\" }\n";
  auto C = parse(Text, 0, /*Copy=*/true);
  ASSERT_TRUE(C->OwnedBuffer);
  const auto &MD = std::get<ModuleDecl>(C->Decls[0]);
  const auto &HD = std::get<HeaderDecl>(MD.Decls[0]);
  // The parse result doesn't refer to the original buffer.
  Text.assign(Text.size(), 'x');
  EXPECT_EQ(HD.Path, "a.h");
  EXPECT_EQ(HD.Path.data(),
            C->OwnedBuffer->getBufferStart() + StringRef("module A { header \"").size());
}

TEST(ModuleMapFileTest, StartAndEndOffset) {
  StringRef Text = "garbage\nmodule A {}\n"
                   "#pragma clang module contents\n"
                   "int x;\n";
  auto C = parse(Text, Text.find("module"));
  ASSERT_FALSE(C->Failed);
  EXPECT_EQ(C->StartOffset, Text.find("module"));
  EXPECT_EQ(C->Decls.size(), 1u);
  // Parsing stops at the pragma.
  EXPECT_EQ(C->EndOffset, Text.find("#pragma"));
}

TEST(ModuleMapFileTest, HeaderIndexData) {
  StringRef Text = "module A {\n"
                   "  header \"Sub/./A.h\"\n"
                   "  umbrella header \"inc/A_umbrella.h\"\n"
                   "  module * { export * }\n"
                   "  explicit module S { private header \"s.h\" }\n"
                   "}\n"
                   "extern module X \"x.modulemap\"\n"
                   "framework module F { umbrella \"Dir\" }\n";
  auto C = parse(Text);
  ASSERT_FALSE(C->Failed);
  EXPECT_FALSE(C->HeaderIndex);
  computeHeaderIndexData(*C);
  ASSERT_TRUE(C->HeaderIndex);

  const auto &Names = C->HeaderIndex->HeaderNames;
  ASSERT_EQ(Names.size(), 2u);
  EXPECT_EQ(Names[0].Key, "a.h");
  EXPECT_EQ(Names[0].KeyHash, llvm::StringMapImpl::hash("a.h"));
  EXPECT_EQ(Names[0].TopLevelModule, "A");
  EXPECT_EQ(Names[1].Key, "s.h");
  EXPECT_EQ(Names[1].TopLevelModule, "A");

  const auto &Umbrellas = C->HeaderIndex->UmbrellaPaths;
  ASSERT_EQ(Umbrellas.size(), 2u);
  EXPECT_EQ(Umbrellas[0].Path, "inc");
  EXPECT_FALSE(Umbrellas[0].Framework);
  EXPECT_EQ(Umbrellas[0].TopLevelModule, "A");
  EXPECT_EQ(Umbrellas[1].Path, "Dir");
  EXPECT_TRUE(Umbrellas[1].Framework);
  EXPECT_EQ(Umbrellas[1].TopLevelModule, "F");
}

TEST(ModuleMapFileTest, RecordedDiagnostics) {
  StringRef Text = "module A [unknown_attr] {\n"
                   "  link framework 42\n"
                   "}\n";
  auto C = parse(Text);
  EXPECT_TRUE(C->Failed);
  ASSERT_GE(C->Diagnostics.size(), 2u);

  const RecordedDiagnostic &W = C->Diagnostics[0];
  EXPECT_EQ(W.DiagID, unsigned(diag::warn_mmap_unknown_attribute));
  EXPECT_EQ(W.Location.getOffset(), Text.find("unknown_attr"));
  ASSERT_EQ(W.Args.size(), 1u);
  EXPECT_EQ(std::get<std::string>(W.Args[0]), "unknown_attr");

  const RecordedDiagnostic &E = C->Diagnostics[1];
  EXPECT_EQ(E.DiagID, unsigned(diag::err_mmap_expected_library_name));
  EXPECT_EQ(E.Location.getOffset(), Text.find("42"));
  ASSERT_EQ(E.Args.size(), 2u);
  EXPECT_EQ(std::get<unsigned>(E.Args[0]), 1u);
  EXPECT_EQ(std::get<LocRange>(E.Args[1]).Begin.getOffset(), Text.find("link"));
}

TEST(ModuleMapFileTest, ReportDiagnosticsInEachInstance) {
  StringRef Text = "module A [unknown_attr] {}\n"
                   "module B {}}\n";
  auto C = parse(Text, 0, /*Copy=*/true);

  // Report the same parse result in two "instances" whose FileIDs for the
  // module map start at different offsets.
  for (unsigned Padding : {0u, 1000u}) {
    auto InMemFS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    InMemFS->addFile("/pad.h", 0,
                     llvm::MemoryBuffer::getMemBuffer(std::string(Padding, ' ')));
    InMemFS->addFile("/m/module.modulemap", 0,
                     llvm::MemoryBuffer::getMemBuffer(Text));
    FileSystemOptions FSOpts;
    FileManager FM(FSOpts, InMemFS);
    DiagnosticOptions DiagOpts;
    auto *Consumer = new CollectingDiagConsumer;
    DiagnosticsEngine Diags(DiagnosticIDs::create(), DiagOpts, Consumer);
    SourceManager SM(Diags, FM);
    SM.createFileID(*FM.getOptionalFileRef("/pad.h"), SourceLocation(),
                    SrcMgr::C_User);
    auto File = FM.getOptionalFileRef("/m/module.modulemap");
    FileID FID =
        SM.createFileID(*File, SourceLocation(), SrcMgr::C_User_ModuleMap);
    Diags.setSourceManager(&SM);

    ModuleMapFile MMF(*C, FID, SM.getLocForStartOfFile(FID), File->getDir(),
                      /*IsSystem=*/false, /*ImplicitlyDiscovered=*/true);
    MMF.reportDiagnostics(Diags);

    ASSERT_EQ(Consumer->Diags.size(), 2u);
    const StoredDiagnostic &W = Consumer->Diags[0];
    EXPECT_EQ(W.getLevel(), DiagnosticsEngine::Warning);
    EXPECT_EQ(W.getMessage(), "unknown attribute 'unknown_attr'");
    PresumedLoc PL = SM.getPresumedLoc(W.getLocation());
    EXPECT_EQ(PL.getLine(), 1u);
    EXPECT_EQ(PL.getColumn(), Text.find("unknown_attr") + 1);
    EXPECT_STREQ(PL.getFilename(), "/m/module.modulemap");

    const StoredDiagnostic &E = Consumer->Diags[1];
    EXPECT_EQ(E.getLevel(), DiagnosticsEngine::Error);
    PL = SM.getPresumedLoc(E.getLocation());
    EXPECT_EQ(PL.getLine(), 2u);
    EXPECT_EQ(PL.getColumn(), 12u);
  }
}

} // namespace

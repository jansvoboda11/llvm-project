//===- unittests/Serialization/ValidateModuleFileTest.cpp -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/AST/ASTConsumer.h"
#include "clang/Basic/FileManager.h"
#include "clang/Driver/CreateInvocationFromArgs.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Lex/HeaderSearch.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Serialization/ASTReader.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "gtest/gtest.h"

using namespace llvm;
using namespace clang;

namespace {

/// Validates the PCMs of the given modules, in order, and records the result
/// and the number of module files each validation left registered with the
/// module manager.
class ValidateModuleFilesAction : public ASTFrontendAction {
  std::vector<std::string> ModuleNames;

public:
  struct Validation {
    ASTReader::ASTReadResult Result;
    int AddedModuleFiles;
  };
  std::vector<Validation> Validations;

  explicit ValidateModuleFilesAction(std::vector<std::string> ModuleNames)
      : ModuleNames(std::move(ModuleNames)) {}

  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &,
                                                 StringRef) override {
    return std::make_unique<ASTConsumer>();
  }

  void ExecuteAction() override {
    CompilerInstance &CI = getCompilerInstance();
    HeaderSearch &HS = CI.getPreprocessor().getHeaderSearchInfo();
    CI.createASTReader();
    ASTReader &Reader = *CI.getASTReader();
    for (const std::string &Name : ModuleNames) {
      Module *M = HS.lookupModule(Name);
      ASSERT_TRUE(M) << Name;
      unsigned NumModuleFiles = Reader.getModuleManager().size();
      ASTReader::ASTReadResult Result = Reader.validateModuleFile(
          HS.getCachedModuleFileName(M), serialization::MK_ImplicitModule,
          ASTReader::ARR_OutOfDate | ASTReader::ARR_Missing);
      Validations.push_back(
          {Result, static_cast<int>(Reader.getModuleManager().size()) -
                       static_cast<int>(NumModuleFiles)});
    }
  }
};

class ValidateModuleFileTest : public ::testing::Test {
  void SetUp() override {
    ASSERT_FALSE(
        sys::fs::createUniqueDirectory("validate-module-file-test", TestDir));
    ModuleCachePath = TestDir;
    sys::path::append(ModuleCachePath, "mcp");
    MCPArg = ("-fmodules-cache-path=" + ModuleCachePath).str();

    // Top imports M.
    addFile("test.m", "@import Top;\n");
    addFile("frameworks/Top.framework/Headers/top.h", "#include <M/m.h>\n");
    addFile("frameworks/Top.framework/Modules/module.modulemap",
            "framework module Top { header \"top.h\" export * }\n");
    addFile("frameworks/M.framework/Headers/m.h", "void foo(void);\n");
    addFile("frameworks/M.framework/Modules/module.modulemap",
            "framework module M { header \"m.h\" export * }\n");
  }

  void TearDown() override { sys::fs::remove_directories(TestDir); }

public:
  SmallString<256> TestDir;
  SmallString<256> ModuleCachePath;
  std::string MCPArg;

  void addFile(StringRef Path, StringRef Contents) {
    SmallString<256> AbsPath(TestDir);
    sys::path::append(AbsPath, Path);
    ASSERT_FALSE(sys::fs::create_directories(sys::path::parent_path(AbsPath)));
    std::error_code EC;
    raw_fd_ostream OS(AbsPath, EC);
    ASSERT_FALSE(EC);
    OS << Contents;
  }

  /// Runs \p Action on test.m in a fresh compiler instance (with a fresh
  /// in-memory module cache, so that PCMs get read from disk).
  bool run(FrontendAction &Action) {
    IntrusiveRefCntPtr<vfs::FileSystem> VFS = vfs::createPhysicalFileSystem();
    DiagnosticOptions DiagOpts;
    IntrusiveRefCntPtr<DiagnosticsEngine> Diags =
        CompilerInstance::createDiagnostics(*VFS, DiagOpts);
    CreateInvocationOptions CIOpts;
    CIOpts.VFS = VFS;
    CIOpts.Diags = Diags;
    const char *Args[] = {
        "clang",         "-fmodules",          "-Fframeworks",  MCPArg.c_str(),
        "-fsyntax-only", "-working-directory", TestDir.c_str(), "test.m"};
    std::shared_ptr<CompilerInvocation> Invocation =
        createInvocation(Args, CIOpts);
    if (!Invocation)
      return false;
    Invocation->getFrontendOpts().DisableFree = false;
    CompilerInstance Instance(std::move(Invocation));
    Instance.setVirtualFileSystem(VFS);
    Instance.setDiagnostics(Diags);
    return Instance.ExecuteAction(Action);
  }

  /// Implicitly builds the PCMs of Top and M.
  void buildModules() {
    SyntaxOnlyAction Action;
    ASSERT_TRUE(run(Action));
  }
};

TEST_F(ValidateModuleFileTest, MissingRemovesModuleFiles) {
  ValidateModuleFilesAction Action({"Top"});
  ASSERT_TRUE(run(Action));
  ASSERT_EQ(Action.Validations.size(), 1u);
  EXPECT_EQ(Action.Validations[0].Result, ASTReader::Missing);
  EXPECT_EQ(Action.Validations[0].AddedModuleFiles, 0);
}

TEST_F(ValidateModuleFileTest, SuccessKeepsModuleFiles) {
  buildModules();

  ValidateModuleFilesAction Action({"Top", "M", "Top"});
  ASSERT_TRUE(run(Action));
  ASSERT_EQ(Action.Validations.size(), 3u);
  // Validating Top registers both Top and M.
  EXPECT_EQ(Action.Validations[0].Result, ASTReader::Success);
  EXPECT_EQ(Action.Validations[0].AddedModuleFiles, 2);
  // Validating them again finds them registered already.
  EXPECT_EQ(Action.Validations[1].Result, ASTReader::Success);
  EXPECT_EQ(Action.Validations[1].AddedModuleFiles, 0);
  EXPECT_EQ(Action.Validations[2].Result, ASTReader::Success);
  EXPECT_EQ(Action.Validations[2].AddedModuleFiles, 0);
}

TEST_F(ValidateModuleFileTest, OutOfDateImportRemovesModuleFiles) {
  buildModules();

  // Make M out of date by changing the size of its header.
  addFile("frameworks/M.framework/Headers/m.h",
          "void foo(void);\nvoid bar(void);\n");

  // Validating Top runs into M being out of date. Neither Top nor M may stay
  // registered, otherwise validating Top once more would succeed.
  ValidateModuleFilesAction Action({"Top", "Top"});
  ASSERT_TRUE(run(Action));
  ASSERT_EQ(Action.Validations.size(), 2u);
  EXPECT_EQ(Action.Validations[0].Result, ASTReader::OutOfDate);
  EXPECT_EQ(Action.Validations[0].AddedModuleFiles, 0);
  EXPECT_EQ(Action.Validations[1].Result, ASTReader::OutOfDate);
  EXPECT_EQ(Action.Validations[1].AddedModuleFiles, 0);
}

} // namespace

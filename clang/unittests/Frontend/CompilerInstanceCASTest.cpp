//===- unittests/Frontend/CompilerInstanceCASTest.cpp --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/TextDiagnosticBuffer.h"
#include "llvm/CAS/ActionCache.h"
#include "llvm/CAS/ObjectStore.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Testing/Support/Error.h"
#include "llvm/Testing/Support/SupportHelpers.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace clang;

namespace {

/// Builds a CompilerInstance configured with -fcas-path pointing at a fresh
/// temporary directory, mirroring how a real -cc1 invocation turns the
/// `-fcas-*` flags added in the previous commit into a live CAS.
class CompilerInstanceCASTest : public ::testing::Test {
public:
  DiagnosticOptions DiagOpts;
  IntrusiveRefCntPtr<DiagnosticsEngine> Diags;
  std::unique_ptr<CompilerInstance> Instance;

  CompilerInstanceCASTest()
      : Diags(CompilerInstance::createDiagnostics(
            *llvm::vfs::getRealFileSystem(), DiagOpts,
            new TextDiagnosticBuffer())) {}

  void SetUp() override {
    if (!llvm::cas::isOnDiskCASEnabled())
      GTEST_SKIP();

    CASDir = std::make_unique<unittest::TempDir>("compiler-instance-cas",
                                                 /*Unique=*/true);

    std::string CASPath = CASDir->path("cas").str().str();
    auto Invocation = std::make_shared<CompilerInvocation>();
    const char *Args[] = {"-fcas-path", CASPath.c_str()};
    ASSERT_TRUE(CompilerInvocation::CreateFromArgs(*Invocation, Args, *Diags));

    Instance = std::make_unique<CompilerInstance>(std::move(Invocation));
    Instance->setDiagnostics(Diags);
  }

private:
  std::unique_ptr<unittest::TempDir> CASDir;
};

TEST_F(CompilerInstanceCASTest, GetOrCreateObjectStoreAndActionCache) {
  llvm::cas::ObjectStore &CAS = Instance->getOrCreateObjectStore();
  llvm::cas::ActionCache &Cache = Instance->getOrCreateActionCache();

  // The ObjectStore should actually work: storing and loading a blob should
  // round-trip through it.
  std::optional<llvm::cas::ObjectRef> Ref;
  ASSERT_THAT_ERROR(CAS.storeFromString({}, "hello").moveInto(Ref),
                    Succeeded());
  std::optional<llvm::cas::ObjectProxy> Proxy;
  ASSERT_THAT_ERROR(CAS.getProxy(*Ref).moveInto(Proxy), Succeeded());
  EXPECT_EQ(Proxy->getData(), "hello");

  // The ActionCache should actually work: putting and getting a result for a
  // given key should round-trip through it.
  ASSERT_THAT_ERROR(Cache.put(CAS.getID(*Ref), CAS.getID(*Ref)), Succeeded());
  std::optional<llvm::cas::CASID> Result;
  ASSERT_THAT_ERROR(Cache.get(CAS.getID(*Ref)).moveInto(Result), Succeeded());
  ASSERT_TRUE(Result);
  EXPECT_EQ(*Result, CAS.getID(*Ref));
}

TEST_F(CompilerInstanceCASTest, GetOrCreateCASDatabasesIsIdempotent) {
  // Per its own doc comment, "Future calls will use the same CAS."
  auto [CAS1, Cache1] = Instance->getOrCreateCASDatabases();
  auto [CAS2, Cache2] = Instance->getOrCreateCASDatabases();

  ASSERT_TRUE(CAS1);
  ASSERT_TRUE(Cache1);
  EXPECT_EQ(CAS1, CAS2);
  EXPECT_EQ(Cache1, Cache2);

  // getOrCreateObjectStore()/getOrCreateActionCache() must agree with
  // getOrCreateCASDatabases() about which instances are in use.
  EXPECT_EQ(CAS1.get(), &Instance->getOrCreateObjectStore());
  EXPECT_EQ(Cache1.get(), &Instance->getOrCreateActionCache());
}

TEST_F(CompilerInstanceCASTest, SetCASDatabasesAcceptsMatchingPair) {
  // A fresh CompilerInstance with nothing set yet: setting a real,
  // non-null pair together must succeed and be visible via
  // getCASDatabases()/getOrCreate*().
  auto [CAS, Cache] = Instance->getOrCreateCASDatabases();
  Instance->releaseCASDatabases();
  ASSERT_FALSE(Instance->getCASDatabases().first);
  ASSERT_FALSE(Instance->getCASDatabases().second);

  Instance->setCASDatabases(CAS, Cache);
  EXPECT_EQ(CAS, Instance->getCASDatabases().first);
  EXPECT_EQ(Cache, Instance->getCASDatabases().second);
}

#if !defined(NDEBUG) && GTEST_HAS_DEATH_TEST
// Regression test for a hardening fix flagged in review: setCASDatabases()'s
// asserts originally only guarded against *replacing* an already-non-null
// member (`!this->CAS || this->CAS == CAS`), but didn't guard against a
// mismatched null/non-null *pair* being set together. Without this check,
// `setCASDatabases(nullptr, RealActionCache)` would succeed silently,
// leaving CAS == nullptr and ActionCache == RealActionCache simultaneously
// held -- a state that later confuses getOrCreateCASDatabases()'s
// `if (CAS && ActionCache)` early-return, causing it to silently construct
// an unrelated replacement pair and discard the ActionCache that had
// already been set.
TEST_F(CompilerInstanceCASTest, SetCASDatabasesRejectsMismatchedNullPair) {
  auto [CAS, Cache] = Instance->getOrCreateCASDatabases();
  Instance->releaseCASDatabases();

  EXPECT_DEATH(Instance->setCASDatabases(nullptr, Cache),
               "CAS and ActionCache must be set .* together");
  EXPECT_DEATH(Instance->setCASDatabases(CAS, nullptr),
               "CAS and ActionCache must be set .* together");
}
#endif

} // anonymous namespace

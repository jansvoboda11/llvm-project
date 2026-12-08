//===- unittests/Serialization/SerializedKindReaderTest.cpp ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Tests that the abstract AST readers reject an out-of-range serialized kind.
//
// The readers under test (the TableGen-generated readDeclarationName() and the
// hand-written DataStreamBasicReader::readNestedNameSpecifier()) are templates
// over the concrete reader. Instead of producing and corrupting a real AST
// file, instantiate them with a minimal reader that decodes a hand-written
// sequence of integers.
//
//===----------------------------------------------------------------------===//

#include "clang/AST/ASTContext.h"
#include "clang/AST/AbstractBasicReader.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/ErrorHandling.h"
#include "gtest/gtest.h"

using namespace clang;
using namespace clang::serialization;

namespace {

/// A BasicReader over an in-memory sequence of integers. Only integers can be
/// read; any attempt to read a reference into an AST file means the reader
/// went past the kind it was supposed to reject.
class IntStreamReader : public DataStreamBasicReader<IntStreamReader> {
  llvm::ArrayRef<uint64_t> Data;

public:
  IntStreamReader(ASTContext &Ctx, llvm::ArrayRef<uint64_t> Data)
      : DataStreamBasicReader(Ctx), Data(Data) {}

  [[noreturn]] void reportFatalError(llvm::StringRef Msg) {
    llvm::reportFatalUsageError(
        llvm::Twine("malformed or corrupted AST file: ") + Msg);
  }

  uint64_t readUInt64() {
    if (Data.empty())
      reportFatalError("test: read past end of stream");
    uint64_t V = Data.front();
    Data = Data.drop_front();
    return V;
  }
  uint32_t readUInt32() { return uint32_t(readUInt64()); }
  bool readBool() { return readUInt64() != 0; }

  [[noreturn]] static void unexpected(const char *What) {
    llvm::report_fatal_error(llvm::Twine("test: unexpected read of ") + What);
  }
  IdentifierInfo *readIdentifier() { unexpected("identifier"); }
  Selector readSelector() { unexpected("selector"); }
  SourceLocation readSourceLocation() { unexpected("source location"); }
  QualType readQualType() { unexpected("type"); }
  Stmt *readStmtRef() { unexpected("statement"); }
  Decl *readDeclRef() { unexpected("declaration"); }
  template <class T> T *readDeclAs() { unexpected("declaration"); }
};

class SerializedKindReaderTest : public ::testing::Test {
protected:
  std::unique_ptr<ASTUnit> AST = tooling::buildASTFromCode("");
  ASTContext &Ctx = AST->getASTContext();

  // 31 is not a valid kind for any of the enums below.
  static constexpr uint64_t OutOfRangeKind = 31;
};

#if GTEST_HAS_DEATH_TEST
TEST_F(SerializedKindReaderTest, DeclarationNameKind) {
  const uint64_t Record[] = {/*kind=*/OutOfRangeKind};
  EXPECT_DEATH(IntStreamReader(Ctx, Record).readDeclarationName(),
               "invalid serialized DeclarationName::NameKind");
}

TEST_F(SerializedKindReaderTest, NestedNameSpecifierKind) {
  const uint64_t Record[] = {/*depth=*/1, /*kind=*/OutOfRangeKind};
  EXPECT_DEATH(IntStreamReader(Ctx, Record).readNestedNameSpecifier(),
               "invalid serialized NestedNameSpecifier::Kind");
}

TEST_F(SerializedKindReaderTest, NullNestedNameSpecifierKind) {
  const uint64_t Record[] = {
      /*depth=*/1,
      /*kind=*/uint64_t(NestedNameSpecifier::Kind::Null)};
  EXPECT_DEATH(IntStreamReader(Ctx, Record).readNestedNameSpecifier(),
               "invalid serialized NestedNameSpecifier::Kind");
}
#endif

} // namespace

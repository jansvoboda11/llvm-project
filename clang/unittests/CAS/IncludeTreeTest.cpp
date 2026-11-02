#include "clang/CAS/IncludeTree.h"
#include "llvm/CAS/ObjectStore.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"
#include <system_error>

using namespace clang;
using namespace clang::cas;

TEST(IncludeTree, IncludeTreeFileList) {
  std::shared_ptr<ObjectStore> DB = llvm::cas::createInMemoryCAS();
  SmallVector<IncludeTree::File> Files;
  for (unsigned I = 0; I < 10; ++I) {
    std::optional<IncludeTree::File> File;
    std::string Path = "/file" + std::to_string(I);
    static constexpr StringRef Bytes = "123456789";
    std::optional<ObjectRef> Content;
    ASSERT_THAT_ERROR(
        DB->storeFromString({}, Bytes.substr(0, I)).moveInto(Content),
        llvm::Succeeded());
    ASSERT_THAT_ERROR(
        IncludeTree::File::create(*DB, Path, *Content).moveInto(File),
        llvm::Succeeded());
    Files.push_back(std::move(*File));
  }

  auto MakeFileList = [&](unsigned Begin, unsigned End,
                          ArrayRef<ObjectRef> Lists) {
    SmallVector<IncludeTree::FileList::FileEntry> Entries;
    for (; Begin != End; ++Begin)
      Entries.push_back({Files[Begin].getRef(), Begin});
    return IncludeTree::FileList::create(*DB, Entries, Lists);
  };

  std::optional<IncludeTree::FileList> L89, L7, L29, L;
  ASSERT_THAT_ERROR(MakeFileList(8, 10, {}).moveInto(L89), llvm::Succeeded());
  EXPECT_EQ(L89->getNumReferences(), 2u);
  ASSERT_THAT_ERROR(MakeFileList(7, 8, {}).moveInto(L7), llvm::Succeeded());
  EXPECT_EQ(L7->getNumReferences(), 1u);
  ASSERT_THAT_ERROR(
      MakeFileList(2, 7, {L7->getRef(), L89->getRef()}).moveInto(L29),
      llvm::Succeeded());
  EXPECT_EQ(L29->getNumReferences(), 7u); // 2,3,4,5,6, {7}, {8, 9}
  ASSERT_THAT_ERROR(MakeFileList(0, 2, {L29->getRef()}).moveInto(L),
                    llvm::Succeeded());
  EXPECT_EQ(L->getNumReferences(), 3u); // 0, 1, {2, ...}

  size_t I = 0;
  ASSERT_THAT_ERROR(
      L->forEachFile([&](IncludeTree::File F, auto Size) -> llvm::Error {
        if (I >= Files.size())
          return llvm::Error::success(); // diagnosed later.
        EXPECT_EQ(F.getFilenameRef(), Files[I].getFilenameRef())
            << "filename mismatch at " << I;
        EXPECT_EQ(F.getContentsRef(), Files[I].getContentsRef())
            << "contents mismatch at " << I;
        EXPECT_EQ(Size, I) << "size mismatch at " << I;
        I += 1;
        return llvm::Error::success();
      }),
      llvm::Succeeded());
  EXPECT_EQ(I, Files.size());
}

TEST(IncludeTree, IncludeTreeFileListDuplicates) {
  std::shared_ptr<ObjectStore> DB = llvm::cas::createInMemoryCAS();
  SmallVector<IncludeTree::File> Files;
  for (unsigned I = 0; I < 10; ++I) {
    std::optional<IncludeTree::File> File;
    std::string Path = "/file" + std::to_string(I);
    static constexpr StringRef Bytes = "123456789";
    std::optional<ObjectRef> Content;
    ASSERT_THAT_ERROR(
        DB->storeFromString({}, Bytes.substr(0, I)).moveInto(Content),
        llvm::Succeeded());
    ASSERT_THAT_ERROR(
        IncludeTree::File::create(*DB, Path, *Content).moveInto(File),
        llvm::Succeeded());
    Files.push_back(std::move(*File));
  }

  auto MakeFileList = [&](unsigned Begin, unsigned End,
                          ArrayRef<ObjectRef> Lists) {
    SmallVector<IncludeTree::FileList::FileEntry> Entries;
    for (; Begin != End; ++Begin)
      Entries.push_back({Files[Begin].getRef(), Begin});
    return IncludeTree::FileList::create(*DB, Entries, Lists);
  };

  std::optional<IncludeTree::FileList> L89, L;
  ASSERT_THAT_ERROR(MakeFileList(8, 10, {}).moveInto(L89), llvm::Succeeded());
  EXPECT_EQ(L89->getNumReferences(), 2u);
  ASSERT_THAT_ERROR(
      MakeFileList(0, 9, {L89->getRef(), L89->getRef()}).moveInto(L),
      llvm::Succeeded());
  EXPECT_EQ(L->getNumReferences(), 11u); // 0, 1, ..., 8, {8, 9}, {8, 9}

  size_t I = 0;
  ASSERT_THAT_ERROR(
      L->forEachFile([&](IncludeTree::File F, auto Size) -> llvm::Error {
        if (I >= Files.size())
          return llvm::Error::success(); // diagnosed later.
        EXPECT_EQ(F.getFilenameRef(), Files[I].getFilenameRef())
            << "filename mismatch at " << I;
        EXPECT_EQ(F.getContentsRef(), Files[I].getContentsRef())
            << "contents mismatch at " << I;
        EXPECT_EQ(Size, I) << "size mismatch at " << I;
        I += 1;
        return llvm::Error::success();
      }),
      llvm::Succeeded());
  EXPECT_EQ(I, Files.size());
}

static Expected<IntrusiveRefCntPtr<llvm::vfs::FileSystem>>
createTestInclueTreeFS(ObjectStore &DB, unsigned NumFiles = 10) {
  SmallVector<IncludeTree::FileList::FileEntry> Files;
  for (unsigned I = 0; I < NumFiles; ++I) {
    std::optional<IncludeTree::File> File;
    std::string Path = "/file" + std::to_string(I);
    static constexpr StringRef Bytes = "123456789";
    std::optional<ObjectRef> Content;
    if (auto E = DB.storeFromString({}, Bytes.substr(0, I)).moveInto(Content))
      return std::move(E);
    if (auto E = IncludeTree::File::create(DB, Path, *Content).moveInto(File))
      return std::move(E);
    Files.push_back({File->getRef(), I});
  }
  return createIncludeTreeFileSystem(DB, Files);
}

TEST(IncludeTree, IncludeTreeFileSystemOverlay) {
  StringRef PathSep = llvm::sys::path::get_separator();
  std::shared_ptr<ObjectStore> DB = llvm::cas::createInMemoryCAS();
  IntrusiveRefCntPtr<llvm::vfs::FileSystem> IncludeTreeFS;
  ASSERT_THAT_ERROR(createTestInclueTreeFS(*DB).moveInto(IncludeTreeFS),
                    llvm::Succeeded());

  auto FS = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
  FS->setCurrentWorkingDirectory("/dir");
  FS->addFile("file1", 0, llvm::MemoryBuffer::getMemBuffer("str"));
  FS->addFile("file2", 0, llvm::MemoryBuffer::getMemBuffer("other"));

  llvm::vfs::OverlayFileSystem OverlayFS(std::move(FS));
  OverlayFS.pushOverlay(IncludeTreeFS);

  std::error_code EC;
  int NumFile = 0;
  for (auto I = OverlayFS.dir_begin(PathSep.str() + "dir", EC);
       !EC && I != llvm::vfs::directory_iterator(); I.increment(EC)) {
    ASSERT_FALSE(EC);
    ++NumFile;
    std::string Path = PathSep.str() + "dir" + PathSep.str() + "file" +
                       std::to_string(NumFile);
    ASSERT_EQ(I->path(), Path);
  }
  ASSERT_EQ(NumFile, 2);
}

TEST(IncludeTree, IncludeTreeFileSystemPrint) {
  std::shared_ptr<ObjectStore> DB = llvm::cas::createInMemoryCAS();
  IntrusiveRefCntPtr<llvm::vfs::FileSystem> IncludeTreeFS;
  ASSERT_THAT_ERROR(
      createTestInclueTreeFS(*DB, /*NumFiles=*/3).moveInto(IncludeTreeFS),
      llvm::Succeeded());

  {
    std::string FSStr;
    llvm::raw_string_ostream OS(FSStr);
    IncludeTreeFS->print(OS, llvm::vfs::FileSystem::PrintType::Summary);
    EXPECT_EQ(FSStr, "IncludeTreeFileSystem\n");
  }
  {
    std::string FSStr;
    llvm::raw_string_ostream OS(FSStr);
    IncludeTreeFS->print(OS, llvm::vfs::FileSystem::PrintType::Contents);
    StringRef Printed(FSStr);
    EXPECT_TRUE(Printed.consume_front("IncludeTreeFileSystem")) << Printed;
    EXPECT_TRUE(Printed.consume_front("\n  /file0 llvmcas://")) << Printed;
    Printed = Printed.drop_front(64); // 32 hash bytes in hex
    EXPECT_TRUE(Printed.consume_front("\n  /file1 llvmcas://")) << Printed;
    Printed = Printed.drop_front(64); // 32 hash bytes in hex
    EXPECT_TRUE(Printed.consume_front("\n  /file2 llvmcas://")) << Printed;
    Printed = Printed.drop_front(64); // 32 hash bytes in hex
    EXPECT_EQ(Printed, "\n");         // Final newline.
  }
}

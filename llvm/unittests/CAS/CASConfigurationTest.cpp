//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/CAS/CASConfiguration.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace llvm::cas;

TEST(CASConfigurationTest, roundTrips) {
  auto roundTripConfig = [](CASConfiguration &Config) {
    std::string Serialized;
    raw_string_ostream OS(Serialized);
    Config.writeConfigurationFile(OS);

    std::optional<CASConfiguration> NewConfig;
    ASSERT_THAT_ERROR(
        CASConfiguration::createFromConfig(Serialized).moveInto(NewConfig),
        Succeeded());
    EXPECT_EQ(Config, *NewConfig);
  };

  CASConfiguration Config;
  roundTripConfig(Config);

  Config.CASPath = "/tmp";
  roundTripConfig(Config);

  Config.PluginPath = "/test.plug";
  roundTripConfig(Config);

  Config.PluginOptions.emplace_back("a", "b");
  roundTripConfig(Config);

  Config.PluginOptions.emplace_back("c", "d");
  roundTripConfig(Config);
}

TEST(CASConfigurationTest, configFileSearch) {
  // /a/b/c
  SmallString<261> PathToC = sys::path::get_separator();
  sys::path::append(PathToC, "a", "b", "c");
  // /a/b/c/d
  SmallString<261> PathToD = PathToC;
  sys::path::append(PathToD, "d");
  // /a/b/c/d/e
  SmallString<261> PathToE = PathToD;
  sys::path::append(PathToE, "e");
  // /a/b/c/.cas-config
  SmallString<261> PathToCConfig = PathToC;
  sys::path::append(PathToCConfig, ".cas-config");
  // /a/b/c/d/.cas-config
  SmallString<261> PathToDConfig = PathToD;
  sys::path::append(PathToDConfig, ".cas-config");

  auto VFS = makeIntrusiveRefCnt<vfs::InMemoryFileSystem>();
  std::optional<std::pair<std::string, CASConfiguration>> Found;
  ASSERT_THAT_ERROR(
      CASConfiguration::createFromSearchConfigFile(PathToE.str(), VFS)
          .moveInto(Found),
      Succeeded());
  ASSERT_FALSE(Found);

  // Add an empty file.
  VFS->addFile(PathToCConfig.str(), 0,
               llvm::MemoryBuffer::getMemBufferCopy(""));
  ASSERT_THAT_ERROR(
      CASConfiguration::createFromSearchConfigFile(PathToE.str(), VFS)
          .moveInto(Found),
      Succeeded());
  ASSERT_FALSE(Found);

  VFS->addFile(PathToDConfig.str(), 0,
#ifndef _WIN32
               llvm::MemoryBuffer::getMemBufferCopy("{\"CASPath\": \"/tmp\"}"));
#else
               llvm::MemoryBuffer::getMemBufferCopy(
                   "{\"CASPath\": \"\\\\tmp\"}"));
#endif

  CASConfiguration Config;
  SmallString<261> CASPath = sys::path::get_separator();
  sys::path::append(CASPath, "tmp");
  Config.CASPath = CASPath.str();
  ASSERT_THAT_ERROR(
      CASConfiguration::createFromSearchConfigFile(PathToE.str(), VFS)
          .moveInto(Found),
      Succeeded());
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->first, PathToDConfig.str());
  EXPECT_EQ(Config, Found->second);
}

TEST(CASConfigurationTest, configFileSearchMalformed) {
  // /a/b/c
  SmallString<261> PathToC = sys::path::get_separator();
  sys::path::append(PathToC, "a", "b", "c");
  // /a/b/c/.cas-config
  SmallString<261> PathToCConfig = PathToC;
  sys::path::append(PathToCConfig, ".cas-config");

  // /x/y/z
  SmallString<261> PathToZ = sys::path::get_separator();
  sys::path::append(PathToZ, "x", "y", "z");
  // /x/y/z/.cas-config
  SmallString<261> PathToZConfig = PathToZ;
  sys::path::append(PathToZConfig, ".cas-config");

  auto VFS = makeIntrusiveRefCnt<vfs::InMemoryFileSystem>();

  // An empty (or whitespace-only) config file is explicitly treated the
  // same as a missing one -- even though it isn't valid JSON, there's
  // nothing in it that could be a typo, so the search keeps looking and
  // eventually reports "not found" rather than an error.
  VFS->addFile(PathToCConfig.str(), 0,
               llvm::MemoryBuffer::getMemBufferCopy(""));
  std::optional<std::pair<std::string, CASConfiguration>> Found;
  ASSERT_THAT_ERROR(
      CASConfiguration::createFromSearchConfigFile(PathToC.str(), VFS)
          .moveInto(Found),
      Succeeded());
  ASSERT_FALSE(Found);

  // A ".cas-config" file that exists but fails to parse as JSON must be
  // reported as an error -- not silently treated the same as a missing
  // file.
  VFS->addFile(PathToZConfig.str(), 0,
               llvm::MemoryBuffer::getMemBufferCopy("not valid json {"));
  Error E = CASConfiguration::createFromSearchConfigFile(PathToZ.str(), VFS)
                .moveInto(Found);
  ASSERT_THAT_ERROR(std::move(E), Failed());
}

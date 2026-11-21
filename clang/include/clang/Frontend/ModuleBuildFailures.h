//===- ModuleBuildFailures.h - Failed module builds -------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_FRONTEND_MODULEBUILDFAILURES_H
#define LLVM_CLANG_FRONTEND_MODULEBUILDFAILURES_H

#include "clang/Basic/LLVM.h"
#include "llvm/ADT/StringSet.h"
#include <memory>
#include <mutex>

namespace clang {

/// The module files that failed to build, so that the compiler instances
/// sharing this don't try building them again. Thread-safe.
class ModuleBuildFailures {
  mutable std::mutex Mutex;
  llvm::StringSet<> Failed;

public:
  ModuleBuildFailures() = default;
  ModuleBuildFailures(const ModuleBuildFailures &) = delete;
  ModuleBuildFailures &operator=(const ModuleBuildFailures &) = delete;
  virtual ~ModuleBuildFailures() = default;

  /// Whether building \p ModuleFileName failed.
  virtual bool contains(StringRef ModuleFileName) const {
    std::lock_guard<std::mutex> Lock(Mutex);
    return Failed.contains(ModuleFileName);
  }

  /// Records that building \p ModuleFileName failed.
  virtual void insert(StringRef ModuleFileName) {
    std::lock_guard<std::mutex> Lock(Mutex);
    Failed.insert(ModuleFileName);
  }

  /// \returns new failures starting out with the ones recorded here, for an
  /// instance that shouldn't share its failures with this one's users.
  std::shared_ptr<ModuleBuildFailures> copy() const {
    auto Copy = std::make_shared<ModuleBuildFailures>();
    std::lock_guard<std::mutex> Lock(Mutex);
    for (const auto &Entry : Failed)
      Copy->Failed.insert(Entry.getKey());
    return Copy;
  }
};

} // namespace clang

#endif // LLVM_CLANG_FRONTEND_MODULEBUILDFAILURES_H

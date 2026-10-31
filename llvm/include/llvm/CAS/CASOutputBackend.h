//===- llvm/CAS/CASOutputBackend.h ----------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CAS_CASOUTPUTBACKEND_H
#define LLVM_CAS_CASOUTPUTBACKEND_H

#include "llvm/CAS/CASReference.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/VirtualOutputBackend.h"
#include <mutex>

namespace llvm {
namespace cas {
class ObjectStore;
class CASID;

/// A \a vfs::OutputBackend that captures compiler outputs into a CAS
/// instead of writing them to real files. Each output's bytes are buffered
/// until \a vfs::OutputFile::keep() is called, at which point they're stored
/// as a CAS object and the resulting (path, \a ObjectRef) pair is recorded;
/// \a takeOutputs() hands back the accumulated list, e.g. to build a tree
/// representing everything a compilation produced.
class LLVM_ABI CASOutputBackend : public vfs::OutputBackend {
  void anchor() override;

public:
  ObjectStore &getCAS() const { return CAS; }

  struct OutputFile {
    std::string Path;
    ObjectRef Object;
  };

  SmallVector<OutputFile> takeOutputs() {
    std::lock_guard<std::mutex> Lock(OutputsMutex);
    return std::move(Outputs);
  }

  /// Add a CAS object to the path in the output backend.
  void addObject(StringRef Path, ObjectRef Object);

private:
  Expected<std::unique_ptr<vfs::OutputFileImpl>>
  createFileImpl(StringRef Path,
                 std::optional<vfs::OutputConfig> Config) override;

  /// Backend is fully thread-safe (so far). Just return a pointer to itself.
  IntrusiveRefCntPtr<vfs::OutputBackend> cloneImpl() const override {
    return IntrusiveRefCntPtr<CASOutputBackend>(
        const_cast<CASOutputBackend *>(this));
  }

public:
  CASOutputBackend(std::shared_ptr<ObjectStore> CAS);
  CASOutputBackend(ObjectStore &CAS);
  ~CASOutputBackend();

private:
  SmallVector<OutputFile> Outputs;
  std::mutex OutputsMutex;
  ObjectStore &CAS;
  std::shared_ptr<ObjectStore> OwnedCAS;
};

} // namespace cas
} // namespace llvm

#endif // LLVM_CAS_CASOUTPUTBACKEND_H

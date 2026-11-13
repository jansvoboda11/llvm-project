//===--- MemoryUsage.h - Heap memory accounting helpers ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Helpers for estimating the heap memory owned by common containers, used by
/// the memory accounting of various Clang data structures. Unlike
/// \c llvm::capacity_in_bytes(), these don't count storage that lives inside
/// the container object itself (small string or small vector storage), since
/// that's already accounted for by whatever owns the container.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_BASIC_MEMORYUSAGE_H
#define LLVM_CLANG_BASIC_MEMORYUSAGE_H

#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Allocator.h"
#include <string>
#include <type_traits>

namespace clang {

namespace memory_usage_detail {
/// Returns true if \p Data points into the storage of \p Object.
template <typename T> bool isInline(const T &Object, const void *Data) {
  const char *Begin = reinterpret_cast<const char *>(&Object);
  const char *Ptr = static_cast<const char *>(Data);
  return Ptr >= Begin && Ptr < Begin + sizeof(T);
}
} // namespace memory_usage_detail

/// Returns the heap memory owned by \p S.
inline size_t getHeapMemoryUsage(const std::string &S) {
  if (memory_usage_detail::isInline(S, S.data()))
    return 0;
  return S.capacity() + 1;
}

/// Returns the heap memory owned by the buffer of \p V, which is any
/// contiguous container like \c std::vector or \c llvm::SmallVector. This
/// doesn't include memory owned by the elements themselves.
template <typename VectorT> size_t getBufferHeapMemoryUsage(const VectorT &V) {
  if (V.capacity() == 0 || memory_usage_detail::isInline(V, V.data()))
    return 0;
  return V.capacity() * sizeof(*V.data());
}

/// Returns the heap memory owned by the bucket array and the entries (including
/// keys) of \p Map. This doesn't include memory owned by the values.
template <typename ValueT, typename AllocatorT>
size_t getHeapMemoryUsage(const llvm::StringMap<ValueT, AllocatorT> &Map) {
  // Each bucket stores an entry pointer and the full hash value.
  size_t Size = Map.getNumBuckets() * (sizeof(void *) + sizeof(unsigned));
  if constexpr (std::is_same_v<AllocatorT, llvm::MallocAllocator>) {
    for (const auto &Entry : Map)
      Size += sizeof(Entry) + Entry.getKeyLength() + 1;
  } else {
    Size += Map.getAllocator().getTotalMemory();
  }
  return Size;
}

} // namespace clang

#endif // LLVM_CLANG_BASIC_MEMORYUSAGE_H

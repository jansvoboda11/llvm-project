//===- CompileJobCacheKey.h -------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===///
///
/// \file Functions for working with compile job cache keys.
///
/// NOTE: this header currently contains only \c CachingInputKind, which the
/// scan-to-replay path (clang::dependencies::configureInvocationForCaching)
/// needs to describe what kind of CAS input a scanned invocation should be
/// replayed from. The rest of the upstream swift-llvm header -- the actual
/// cache-key creation/canonicalization API (createCompileJobCacheKey(),
/// canonicalizeAndCreateCacheKeys(), etc.) -- is Tier 2b (compile-job
/// caching proper) and lands in a later commit.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_FRONTEND_COMPILEJOBCACHEKEY_H
#define LLVM_CLANG_FRONTEND_COMPILEJOBCACHEKEY_H

namespace clang {

enum class CachingInputKind {
  IncludeTree,
  CachedCompilation,
  Object,
};

} // namespace clang

#endif // LLVM_CLANG_FRONTEND_COMPILEJOBCACHEKEY_H

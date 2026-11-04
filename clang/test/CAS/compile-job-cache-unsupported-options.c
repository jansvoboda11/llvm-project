// The compile-job caching options that this build parses but deliberately does
// not implement must be rejected with a clear diagnostic at command-line parse
// time -- not silently accepted. In particular they have to be rejected even
// *without* -fcache-compile-job, since CompileJobCache::initialize() returns
// early in that case; before this was checked in FixupInvocation() they were
// silent no-ops, contradicting their own HelpText.
//
// -verify is rejected for a different reason: it cannot work with caching in
// either direction. On a cache miss the replayed diagnostics are reported
// through the serializer's own SourceManager, which VerifyDiagnosticConsumer
// cannot match against the directives in the real source; on a cache hit the
// frontend action is never run, and VerifyDiagnosticConsumer aborts in
// CheckDiagnostics(). See CompileJobCache::initialize().
//
// This test deliberately needs no CAS: all of these are parse-time rejections,
// so the coverage does not disappear on a build without LLVM_ENABLE_ONDISK_CAS.

// RUN: not %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -fcasid-output 2>&1 | FileCheck %s -check-prefix=CASID
// CASID: error: option '-fcasid-output' is not supported in this build: requires llvm/CASObjectFormats

// RUN: not %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -fcache-compile-job -fcasid-output 2>&1 \
// RUN:   | FileCheck %s -check-prefix=CASID

// RUN: not %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -fwrite-output-hash-xattr 2>&1 | FileCheck %s -check-prefix=XATTR
// XATTR: error: option '-fwrite-output-hash-xattr' is not supported in this build: requires llvm/CASObjectFormats

// RUN: not %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -fcompilation-caching-service-path /tmp/does-not-matter.sock 2>&1 \
// RUN:   | FileCheck %s -check-prefix=SERVICE
// SERVICE: error: option '-fcompilation-caching-service-path' is not supported in this build: requires the remote caching service client

// RUN: not %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -fcache-compile-job -verify 2>&1 | FileCheck %s -check-prefix=VERIFY
// VERIFY: invalid argument '-verify' not allowed with '-fcache-compile-job'

// Without -fcache-compile-job, -verify is of course still fine.
// RUN: %clang -cc1 -triple arm64-apple-macosx -emit-obj -o /dev/null %s \
// RUN:     -verify

// expected-no-diagnostics
int unused_but_valid(void) { return 0; }

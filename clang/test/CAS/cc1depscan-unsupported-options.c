// -cc1depscan parses -fdepscan= but only implements the inline (in-process)
// scan; the scan-daemon mode is not ported. It must reject the daemon value
// with a clear diagnostic rather than silently downgrading to an inline scan,
// and reject an unknown value outright.
//
// Needs no CAS: both are rejected before any scanning happens, so this
// coverage survives a build without LLVM_ENABLE_ONDISK_CAS.

// RUN: not %clang -cc1depscan -fdepscan=daemon -o %t.rsp -cc1-args \
// RUN:     -cc1 -triple arm64-apple-macosx -emit-obj -x c -o %t.o %s 2>&1 \
// RUN:   | FileCheck %s -check-prefix=DAEMON
// DAEMON: error: CAS-based dependency scan failed: -fdepscan=daemon is not supported in this build

// RUN: not %clang -cc1depscan -fdepscan=bogus -o %t.rsp -cc1-args \
// RUN:     -cc1 -triple arm64-apple-macosx -emit-obj -x c -o %t.o %s 2>&1 \
// RUN:   | FileCheck %s -check-prefix=BOGUS
// BOGUS: error: invalid argument 'bogus' to -fdepscan=

int f(void) { return 0; }

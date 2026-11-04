// Tier 2b end-to-end compile-job caching: the full round trip that Tier 2a's
// fcas-include-tree.c deliberately stopped short of. `-cc1depscan` scans a TU
// and emits a replayable `-cc1` command line, the first compile of that
// command line is a cache miss that computes and stores a result, and a second
// identical compile is a cache hit that replays the stored outputs instead of
// recompiling. Also covers -fcache-disable-replay, which must still compute
// the key (and store) but deliberately not replay.
//
// REQUIRES: ondisk_cas
// RUN: rm -rf %t
// RUN: split-file %s %t

// Scan the TU and emit a -cc1 command line configured for caching. The
// response file records a -fcas-include-tree for the scanned inputs plus
// -fcache-compile-job; replaying it is what the rest of this test exercises.
// RUN: %clang -cc1depscan -o %t/resp.rsp -cc1-args \
// RUN:     -cc1 -triple arm64-apple-macosx -emit-obj -x c \
// RUN:     -o %t/t.o %t/t.c -fcas-path %t/cas
// RUN: FileCheck %s -check-prefix=RESP -input-file %t/resp.rsp
// RESP: "-fcas-include-tree" "llvmcas://{{[[:xdigit:]]+}}"
// RESP-SAME: "-fcache-compile-job"

// First compile: nothing in the ActionCache for this key yet, so this is a
// miss and the result gets stored.
// RUN: %clang @%t/resp.rsp -Rcompile-job-cache-hit -Rcompile-job-cache-miss 2>&1 \
// RUN:   | FileCheck %s -check-prefix=MISS
// MISS: remark: compile job cache miss for 'llvmcas://{{[[:xdigit:]]+}}'
// MISS-NOT: compile job cache hit
// RUN: cp %t/t.o %t/t.o.first

// Second compile of the identical command line: same key, now present, so the
// outputs are replayed from the CAS rather than recompiled.
// RUN: %clang @%t/resp.rsp -Rcompile-job-cache-hit -Rcompile-job-cache-miss 2>&1 \
// RUN:   | FileCheck %s -check-prefix=HIT
// HIT: remark: compile job cache hit for 'llvmcas://{{[[:xdigit:]]+}}' => 'llvmcas://{{[[:xdigit:]]+}}'
// HIT-NOT: compile job cache miss

// The replayed object file must be byte-identical to the one the real compile
// produced -- this is the property that makes the cache sound.
// RUN: cmp %t/t.o %t/t.o.first

// Rescanning the same unchanged TU must produce the same cache key, otherwise
// a second build of an untouched source would never hit.
// RUN: %clang -cc1depscan -o %t/resp2.rsp -cc1-args \
// RUN:     -cc1 -triple arm64-apple-macosx -emit-obj -x c \
// RUN:     -o %t/t.o %t/t.c -fcas-path %t/cas
// RUN: diff -u %t/resp.rsp %t/resp2.rsp

// -fcache-disable-replay still computes the key and reports it, but reports
// "skipped" rather than replaying the stored result. The remark is in the
// umbrella -Rcompile-job-cache group, not the hit/miss subgroups.
// RUN: %clang @%t/resp.rsp -fcache-disable-replay -Rcompile-job-cache 2>&1 \
// RUN:   | FileCheck %s -check-prefix=SKIPPED
// SKIPPED: remark: compile job cache skipped for 'llvmcas://{{[[:xdigit:]]+}}'
// SKIPPED-NOT: compile job cache hit

//--- t.c
#include "h.h"

int test(struct S *s) {
  return s->x + VAL;
}

//--- h.h
#ifndef _H_H_
#define _H_H_

#define VAL 42

struct S {
  int x;
};

#endif

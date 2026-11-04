// A cache hit must replay everything the real compile produced, not just the
// object file: the diagnostics (with full source-location fidelity -- caret
// art, notes and fix-it hints) and the -dependency-file output, whose content
// is *reconstructed* at replay time by CASDependencyCollector rather than
// copied out of the CAS verbatim. Nothing else in the test suite exercises
// clang/lib/Frontend/CachedDiagnostics.cpp end to end.
//
// REQUIRES: ondisk_cas
// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang -cc1depscan -o %t/resp.rsp -cc1-args \
// RUN:     -cc1 -triple arm64-apple-macosx -emit-obj -x c \
// RUN:     -o %t/t.o %t/t.c -fcas-path %t/cas

// First compile: cache miss. The -Wparentheses warning in t.c is emitted by
// the real compile, and captured into the cache entry along with the object
// file and the dependency file.
// RUN: %clang @%t/resp.rsp -dependency-file %t/t.d -MT t.o \
// RUN:     -Rcompile-job-cache-miss -Rcompile-job-cache-hit \
// RUN:     > %t/miss.txt 2>&1
// RUN: FileCheck %s -check-prefix=MISS -input-file %t/miss.txt
// RUN: FileCheck %s -check-prefix=DIAG -input-file %t/miss.txt
// RUN: cp %t/t.o %t/t.o.first
// RUN: cp %t/t.d %t/t.d.first
// RUN: rm %t/t.o %t/t.d

// MISS: remark: compile job cache miss for 'llvmcas://{{[[:xdigit:]]+}}'
// MISS-NOT: compile job cache hit

// Second compile of the same command line: cache hit, so nothing is compiled
// and both the diagnostics and the dependency file come out of the CAS.
// RUN: %clang @%t/resp.rsp -dependency-file %t/t.d -MT t.o \
// RUN:     -Rcompile-job-cache-miss -Rcompile-job-cache-hit \
// RUN:     > %t/hit.txt 2>&1
// RUN: FileCheck %s -check-prefix=HIT -input-file %t/hit.txt
// RUN: FileCheck %s -check-prefix=DIAG -input-file %t/hit.txt

// HIT: remark: compile job cache hit for 'llvmcas://{{[[:xdigit:]]+}}' => 'llvmcas://{{[[:xdigit:]]+}}'
// HIT-NOT: compile job cache miss

// The same DIAG block is checked against both runs, so the replayed rendering
// has to match the compiled one line for line -- including the caret/tilde
// underline, both notes, and the fix-it insertion art.
// DIAG:      {{.*}}t.c:3:9: warning: using the result of an assignment as a condition without parentheses [-Wparentheses]
// DIAG-NEXT:     3 |   if (a = b)
// DIAG-NEXT:       |       ~~^~~
// DIAG-NEXT: {{.*}}t.c:3:9: note: place parentheses around the assignment to silence this warning
// DIAG-NEXT:     3 |   if (a = b)
// DIAG-NEXT:       |         ^
// DIAG-NEXT:       |       (    )
// DIAG-NEXT: {{.*}}t.c:3:9: note: use '==' to turn this assignment into an equality comparison
// DIAG-NEXT:     3 |   if (a = b)
// DIAG-NEXT:       |         ^
// DIAG-NEXT:       |         ==
// DIAG-NEXT: 1 warning generated.

// The replayed object file and dependency file must both be byte-identical to
// the ones the real compile wrote.
// RUN: cmp %t/t.o %t/t.o.first
// RUN: diff -u %t/t.d %t/t.d.first
// RUN: FileCheck %s -check-prefix=DEPS -input-file %t/t.d -DPREFIX=%t
// The generator line-wraps long paths, so check the entries individually.
// DEPS:      t.o:
// DEPS:      [[PREFIX]]{{[/\\]}}t.c
// DEPS-NEXT: [[PREFIX]]{{[/\\]}}h.h

//--- t.c
#include "h.h"
int test(int a, int b) {
  if (a = b)
    return VAL;
  return 0;
}

//--- h.h
#define VAL 42

// Scoped-down test for clang-scan-deps' `-format experimental-include-tree`
// output (item 10 producer, Tier 2a) -- not the full cache-key/"-full" variant
// (Tier 2b). Confirms: (1) the tool emits a tree ID plus the recursive
// IncludeTreeRoot::print() dump for each input, in include order, and (2) the
// scan is deterministic across repeated runs against the same CAS.
//
// REQUIRES: ondisk_cas
// RUN: rm -rf %t
// RUN: split-file --leading-lines %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -compilation-database %t/cdb.json -format experimental-include-tree -cas-path %t/cas > %t/result1.txt
// Running again against the same (now pre-populated) CAS must not change output.
// RUN: clang-scan-deps -compilation-database %t/cdb.json -format experimental-include-tree -cas-path %t/cas > %t/result2.txt
// RUN: diff -u %t/result1.txt %t/result2.txt

// RUN: FileCheck %s -input-file %t/result1.txt -DPREFIX=%/t

// CHECK:      {{.*}} - [[PREFIX]]{{[/\\]}}t.c
// CHECK-NEXT: [[PREFIX]]{{[/\\]}}t.c
// CHECK-NEXT: 1:1 <built-in>
// CHECK-NEXT:   [[PREFIX]]{{[/\\]}}top.h
// CHECK-NEXT:     [[PREFIX]]{{[/\\]}}n1.h
// CHECK-NEXT: Files:
// CHECK-NEXT: [[PREFIX]]{{[/\\]}}t.c
// CHECK-NEXT: [[PREFIX]]{{[/\\]}}top.h
// CHECK-NEXT: [[PREFIX]]{{[/\\]}}n1.h
// CHECK-NOT: [[PREFIX]]

//--- cdb.json.template
[
  {
    "directory": "DIR",
    "command": "clang -fsyntax-only DIR/t.c",
    "file": "DIR/t.c"
  }
]

//--- t.c
#include "top.h"

//--- top.h
#ifndef _TOP_H_
#define _TOP_H_

#include "n1.h"

#endif

//--- n1.h
#ifndef _N1_H_
#define _N1_H_
int x;
#endif

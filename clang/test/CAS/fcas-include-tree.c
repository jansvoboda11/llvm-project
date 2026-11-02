// Scoped-down Tier 2a replay-correctness test (no CompileJobCache/cache-key
// machinery -- that's Tier 2b): clang-scan-deps emits a CAS include-tree for
// a small multi-file TU, and replaying that tree via
// `-cc1 -fcas-include-tree <id>` reproduces the same -emit-llvm output as a
// normal compile of the same TU.
//
// REQUIRES: ondisk_cas
// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: %clang_cc1 -triple x86_64-apple-macosx -emit-llvm %t/t.c -isystem %t -o %t/direct.ll

// RUN: clang-scan-deps -compilation-database %t/cdb.json -format experimental-include-tree \
// RUN:   -cas-path %t/cas > %t/tree-id.txt
// RUN: FileCheck %s -check-prefix=TREE-ID -input-file %t/tree-id.txt -DPREFIX=%t
// TREE-ID: llvmcas://{{[[:xdigit:]]+}} - [[PREFIX]]{{[/\\]}}t.c

// RUN: head -n1 %t/tree-id.txt | cut -d' ' -f1 > %t/tree-id-only.txt
// RUN: echo -n "-cc1 -triple x86_64-apple-macosx -emit-llvm -x c -isystem %t -fcas-path %t/cas -fcas-include-tree " > %t/replay.rsp
// RUN: cat %t/tree-id-only.txt >> %t/replay.rsp
// RUN: echo -n " -o %t/tree.ll" >> %t/replay.rsp
// RUN: %clang @%t/replay.rsp

// RUN: diff -u %t/direct.ll %t/tree.ll

//--- cdb.json.template
[
  {
    "directory": "DIR",
    "command": "clang -fsyntax-only DIR/t.c -isystem DIR",
    "file": "DIR/t.c"
  }
]

//--- t.c
#include "top.h"
#include "n1.h"

int test(struct S *s) {
  return s->x + gv + SOMEVAL;
}

//--- top.h
#ifndef _TOP_H_
#define _TOP_H_

#if __has_include("n1.h")
#define SOMEVAL 1
#endif

#include "n1.h"

struct S {
  int x;
};

#endif

//--- n1.h
#ifndef _N1_H_
#define _N1_H_

#pragma once

int gv;

#endif

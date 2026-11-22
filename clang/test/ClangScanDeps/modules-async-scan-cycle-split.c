// Check that a cycle in the module import graph gets diagnosed when it is
// entered from two places at once. The TU schedules both C and A, A's compile
// schedules B, and the cycle A -> B -> C -> A isn't on the module build stack
// of any of these compiles. Only the lock wait-for graph sees it. Without it,
// the compiles would wait for each other until the (raised) lock timeout.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.in > %t/cdb.json

// RUN: not clang-scan-deps -compilation-database %t/cdb.json -j 4 \
// RUN:   -format experimental-full -async-scan-modules 2>&1 | FileCheck %s

// CHECK: fatal error: cyclic dependency in module '{{A|B|C}}'

//--- cdb.json.in
[{
  "directory": "DIR",
  "command": "clang -c DIR/tu.c -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps -Xclang -fimplicit-modules-lock-timeout=3600",
  "file": "DIR/tu.c"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
module C { header "c.h" }

//--- a.h
#pragma once
#include "b.h"
//--- b.h
#pragma once
#include "c.h"
//--- c.h
#pragma once
#include "a.h"

//--- tu.c
#include "c.h"
#include "a.h"

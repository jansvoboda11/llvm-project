// Verify that scanning modules asynchronously makes progress when there are
// fewer threads allowed to run than there are scans and module compiles
// waiting for each other: every waiter has to hand its slot over to whoever
// it is waiting for.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.in > %t/cdb.json

// RUN: clang-scan-deps -no-async-scan-modules -compilation-database %t/cdb.json -j 1 \
// RUN:   -format experimental-full > %t/sync.json

// With a single thread nothing can run in parallel, so discovering modules
// ahead of time would be pure overhead: the scan stays synchronous.
// RUN: rm -rf %t/module-cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 1 \
// RUN:   -async-scan-modules -format experimental-full \
// RUN:   -log-path=%t/log-1.txt > %t/async-1.json
// RUN: diff -u %t/sync.json %t/async-1.json
// RUN: not grep "async pcm_compile" %t/log-1.txt
// RUN: not grep "prescan_modules" %t/log-1.txt

// RUN: rm -rf %t/module-cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules -format experimental-full > %t/async-2.json
// RUN: diff -u %t/sync.json %t/async-2.json

// RUN: FileCheck %s < %t/sync.json
// CHECK-DAG: "name": "A"
// CHECK-DAG: "name": "B"
// CHECK-DAG: "name": "C"
// CHECK-DAG: "name": "D"
// CHECK-DAG: "name": "E"

//--- cdb.json.in
[{
  "directory": "DIR",
  "command": "clang -c DIR/tu1.c -o DIR/tu1.o -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu1.c"
},{
  "directory": "DIR",
  "command": "clang -c DIR/tu2.c -o DIR/tu2.o -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu2.c"
},{
  "directory": "DIR",
  "command": "clang -c DIR/tu3.c -o DIR/tu3.o -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu3.c"
},{
  "directory": "DIR",
  "command": "clang -c DIR/tu4.c -o DIR/tu4.o -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu4.c"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
module C { header "c.h" }
module D { header "d.h" }
module E { header "e.h" }

//--- a.h
#include "b.h"
#include "c.h"
//--- b.h
#include "d.h"
//--- c.h
#include "d.h"
#include "e.h"
//--- d.h
#include "e.h"
//--- e.h
void e(void);

//--- tu1.c
#include "a.h"
//--- tu2.c
#include "a.h"
#include "e.h"
//--- tu3.c
#include "c.h"
#include "b.h"
//--- tu4.c
#include "d.h"
#include "a.h"

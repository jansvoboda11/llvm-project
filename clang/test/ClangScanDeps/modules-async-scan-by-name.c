// Verify that scanning by module name compiles modules asynchronously, and
// that the result matches the synchronous scan.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 1 \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other > %t/sync.json

// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other \
// RUN:   -log-path=%t/cold.txt > %t/async.json
// RUN: diff -u %t/sync.json %t/async.json

// All five modules were compiled, none of them by the scan itself.
// RUN: grep "pcm_compile" %t/cold.txt | count 5
// RUN: grep "async pcm_compile" %t/cold.txt | count 5

// Nothing gets compiled when the PCMs are up-to-date.
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other \
// RUN:   -log-path=%t/warm.txt > %t/warm.json
// RUN: diff -u %t/sync.json %t/warm.json
// RUN: not grep "pcm_compile" %t/warm.txt

// RUN: FileCheck %s < %t/async.json
// CHECK-DAG: "name": "Top"
// CHECK-DAG: "name": "Left"
// CHECK-DAG: "name": "Right"
// CHECK-DAG: "name": "Leaf"
// CHECK-DAG: "name": "Other"

//--- cdb.json.template
[{
  "file": "",
  "directory": "DIR",
  "command": "clang -fmodules -fmodules-cache-path=DIR/cache -I DIR -x c"
}]

//--- module.modulemap
module Top { header "top.h" }
module Left { header "left.h" }
module Right { header "right.h" }
module Leaf { header "leaf.h" }
module Other { header "other.h" }
//--- top.h
#include "left.h"
#include "right.h"
//--- left.h
#include "leaf.h"
//--- right.h
#include "leaf.h"
//--- leaf.h
void leaf(void);
//--- other.h
void other(void);

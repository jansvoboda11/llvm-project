// Verify that scanning by module name compiles modules asynchronously, and
// that the result matches the synchronous scan.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -no-async-scan-modules -compilation-database %t/cdb.json -j 1 \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other > %t/sync.json

// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other \
// RUN:   -log-path=%t/cold.txt > %t/async.json
// RUN: diff -u %t/sync.json %t/async.json

// "Top" and "Other" get handed over to the asynchronous compiles. "Leaf" has
// been compiled as an import of "Top" by the time it is asked for.
// RUN: grep "async scan_by_name: Top" %t/cold.txt | count 1
// RUN: grep "async scan_by_name: Other" %t/cold.txt | count 1
// RUN: not grep "async scan_by_name: Leaf" %t/cold.txt
// All five modules were compiled, none of them by the scan itself.
// RUN: grep "pcm_compile" %t/cold.txt | count 5
// RUN: grep "async pcm_compile" %t/cold.txt | count 5

// Nothing gets compiled (or handed over) when the PCMs are up-to-date.
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -module-names=Top,Leaf,Other \
// RUN:   -log-path=%t/warm.txt > %t/warm.json
// RUN: diff -u %t/sync.json %t/warm.json
// RUN: not grep "async scan_by_name" %t/warm.txt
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

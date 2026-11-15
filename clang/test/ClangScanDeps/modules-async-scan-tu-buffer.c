// Verify that modules get compiled asynchronously when the scan runs with a
// file system overlaid by the caller (here, the one providing the contents of
// the TU), and that the result matches the synchronous scan.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -no-async-scan-modules -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full -tu-buffer-path %t/tu.c > %t/sync.json

// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -tu-buffer-path %t/tu.c \
// RUN:   -log-path=%t/log.txt > %t/async.json
// RUN: diff -u %t/sync.json %t/async.json

// All three modules were compiled, none of them by the scan itself.
// RUN: grep "pcm_compile" %t/log.txt | count 3
// RUN: grep "async pcm_compile" %t/log.txt | count 3

// RUN: FileCheck %s < %t/async.json
// CHECK-DAG: "name": "A"
// CHECK-DAG: "name": "B"
// CHECK-DAG: "name": "C"

//--- cdb.json.template
[{
  "file": "",
  "directory": "DIR",
  "command": "clang -fmodules -fmodules-cache-path=DIR/cache -I DIR -x c -c"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
module C { header "c.h" }
//--- a.h
#include "b.h"
//--- b.h
void b(void);
//--- c.h
void c(void);
//--- tu.c
#include "a.h"
#include "c.h"

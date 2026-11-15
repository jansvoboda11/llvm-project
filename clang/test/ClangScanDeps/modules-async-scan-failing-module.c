// Check that a module that fails to build doesn't get built again by every
// asynchronous compile that imports it. The asynchronous compiles give up on
// it, and only the scan (which needs to diagnose the failure) tries once more.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: not clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -no-async-scan-modules -format experimental-full \
// RUN:   -log-path=%t/sync.txt 2> %t/sync.err
// RUN: grep "pcm_compile: .*/F-" %t/sync.txt | count 1

// RUN: rm -rf %t/cache
// RUN: not clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules -format experimental-full \
// RUN:   -log-path=%t/async.txt 2> %t/async.err
// RUN: diff -u %t/sync.err %t/async.err
// RUN: grep "async pcm_compile: .*/F-" %t/async.txt | count 1
// RUN: grep "pcm_compile: .*/F-" %t/async.txt | count 2

//--- cdb.json.template
[{
  "file": "DIR/tu.c",
  "directory": "DIR",
  "command": "clang -c DIR/tu.c -o DIR/tu.o -fmodules -fmodules-cache-path=DIR/cache -I DIR"
}]

//--- module.modulemap
module F { header "f.h" }
module A { header "a.h" }
module B { header "b.h" }
module C { header "c.h" }

//--- f.h
#include "missing.h"
//--- a.h
#include "f.h"
//--- b.h
#include "f.h"
//--- c.h
#include "f.h"

//--- tu.c
#include "a.h"
#include "b.h"
#include "c.h"

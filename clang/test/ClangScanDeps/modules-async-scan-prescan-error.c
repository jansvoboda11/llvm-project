// Discovering the imports of a module ahead of compiling it cannot see the
// macros of the modules it skips over, so it may run into errors the compile
// itself does not. Verify that such errors don't make the scanner throw the
// successfully compiled module away and compile it once more.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -no-async-scan-modules -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full > %t/sync.json

// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules \
// RUN:   -format experimental-full -log-path=%t/log.txt > %t/async.json
// RUN: diff -u %t/sync.json %t/async.json

// RUN: grep "pcm_compile: .*A-" %t/log.txt | count 1
// RUN: grep "pcm_compile: .*B-" %t/log.txt | count 1

//--- cdb.json.template
[{
  "file": "DIR/tu.c",
  "directory": "DIR",
  "command": "clang -c DIR/tu.c -o DIR/tu.o -fmodules -fmodules-cache-path=DIR/cache -I DIR"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
//--- a.h
#include "b.h"
// The discovery pass takes the last branch, which only works out when the
// macro of B is not visible.
#if 0
#elif B_HAS_A
void a(void);
#else
#include "does-not-exist.h"
#endif
//--- b.h
#define B_HAS_A 1
//--- tu.c
#include "a.h"

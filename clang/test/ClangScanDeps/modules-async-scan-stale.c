// Check that rescanning after a header changed compiles each out-of-date
// module exactly once with -async-scan-modules, even though the scans and the
// asynchronous compiles all find the old PCMs out of date and drop them.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules -format experimental-full > %t/first.json

// RUN: echo "// changed" >> %t/c.h
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -async-scan-modules -format experimental-full \
// RUN:   -log-path=%t/log.txt > %t/second.json
// RUN: diff -u %t/first.json %t/second.json

// RUN: grep "pcm_compile: .*/A-" %t/log.txt | count 1
// RUN: grep "pcm_compile: .*/B-" %t/log.txt | count 1
// RUN: grep "pcm_compile: .*/C-" %t/log.txt | count 1

//--- cdb.json.template
[{
  "file": "DIR/tu1.c",
  "directory": "DIR",
  "command": "clang -c DIR/tu1.c -o DIR/tu1.o -fmodules -fmodules-cache-path=DIR/cache -I DIR"
},
{
  "file": "DIR/tu2.c",
  "directory": "DIR",
  "command": "clang -c DIR/tu2.c -o DIR/tu2.o -fmodules -fmodules-cache-path=DIR/cache -I DIR"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
module C { header "c.h" }

//--- a.h
#include "b.h"
//--- b.h
#include "c.h"
//--- c.h

//--- tu1.c
#include "a.h"
//--- tu2.c
#include "a.h"

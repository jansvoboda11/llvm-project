// Check that with -async-scan-modules, the modules of a TU only get discovered
// for asynchronous compilation once the scan runs into a module that actually
// needs to be compiled. When all PCMs are up-to-date, the discovery is pure
// overhead (an extra preprocessing pass over each TU).

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.in > %t/cdb.json

// Cold: modules get discovered and compiled asynchronously.
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full -async-scan-modules \
// RUN:   -log-path=%t/cold.txt > %t/cold.json
// RUN: grep "prescan_modules" %t/cold.txt
// RUN: grep "async pcm_compile" %t/cold.txt

// Warm: nothing to compile, nothing to discover.
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full -async-scan-modules \
// RUN:   -log-path=%t/warm.txt > %t/warm.json
// RUN: not grep "prescan_modules" %t/warm.txt
// RUN: not grep "pcm_compile" %t/warm.txt
// RUN: diff -u %t/cold.json %t/warm.json

// Stale: discovery kicks in again once a module needs to be rebuilt.
// RUN: sleep 1
// RUN: echo "void b2(void);" >> %t/b.h
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full -async-scan-modules \
// RUN:   -log-path=%t/stale.txt > %t/stale.json
// RUN: grep "prescan_modules" %t/stale.txt
// RUN: grep "pcm_compile" %t/stale.txt

//--- cdb.json.in
[{
  "directory": "DIR",
  "command": "clang -c DIR/tu1.c -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu1.c"
},
{
  "directory": "DIR",
  "command": "clang -c DIR/tu2.c -IDIR -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "DIR/tu2.c"
}]

//--- module.modulemap
module A { header "a.h" }
module B { header "b.h" }
//--- a.h
#include "b.h"
void a(void);
//--- b.h
void b(void);
//--- tu1.c
#include "a.h"
//--- tu2.c
#include "b.h"

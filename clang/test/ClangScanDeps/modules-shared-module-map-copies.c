// Check that byte-identical module map files in different directories, which
// share a parsed module map file, still describe modules in their own
// directories, both with eager and with lazy module map loading.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" -e "s|LAZY||g" %t/cdb.json.in > %t/cdb-eager.json
// RUN: sed -e "s|DIR|%/t|g" -e "s|LAZY|-Xclang -fmodules-lazy-load-module-maps|g" \
// RUN:   %t/cdb.json.in > %t/cdb-lazy.json

// RUN: clang-scan-deps -compilation-database %t/cdb-lazy.json -j 1 \
// RUN:   -format experimental-full > %t/lazy.json
// RUN: cat %t/lazy.json | sed 's:\\\\\?:/:g' | FileCheck %s -DPREFIX=%/t
// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb-lazy.json -j 1 \
// RUN:   -share-parsed-module-maps=false -format experimental-full \
// RUN:   > %t/lazy-unshared.json
// RUN: diff %t/lazy.json %t/lazy-unshared.json

// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb-eager.json -j 1 \
// RUN:   -format experimental-full > %t/eager.json
// RUN: cat %t/eager.json | sed 's:\\\\\?:/:g' | FileCheck %s -DPREFIX=%/t
// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb-eager.json -j 1 \
// RUN:   -share-parsed-module-maps=false -format experimental-full \
// RUN:   > %t/eager-unshared.json
// RUN: diff %t/eager.json %t/eager-unshared.json

// CHECK:      "modules": [
// CHECK-NEXT:   {
// CHECK:          "clang-modulemap-file": "[[PREFIX]]/[[DIR1:dir1|dir2]]/module.modulemap"
// CHECK:          "file-deps": [
// CHECK-NEXT:       "[[PREFIX]]/[[DIR1]]/module.modulemap"
// CHECK-NEXT:       "[[PREFIX]]/[[DIR1]]/sub/m.h"
// CHECK-NEXT:     ]
// CHECK:          "name": "M"
// CHECK-NEXT:   }
// CHECK-NEXT:   {
// CHECK:          "clang-modulemap-file": "[[PREFIX]]/[[DIR2:dir1|dir2]]/module.modulemap"
// CHECK:          "file-deps": [
// CHECK-NEXT:       "[[PREFIX]]/[[DIR2]]/module.modulemap"
// CHECK-NEXT:       "[[PREFIX]]/[[DIR2]]/sub/m.h"
// CHECK-NEXT:     ]
// CHECK:          "name": "M"
// CHECK-NEXT:   }
// CHECK-NEXT: ]

//--- cdb.json.in
[{
  "directory": "DIR",
  "command": "clang -fsyntax-only DIR/tu1.c -I DIR/dir1 -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache LAZY",
  "file": "DIR/tu1.c"
},{
  "directory": "DIR",
  "command": "clang -fsyntax-only DIR/tu2.c -I DIR/dir2 -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache LAZY",
  "file": "DIR/tu2.c"
}]

//--- dir1/module.modulemap
module M { umbrella "sub" }
//--- dir1/sub/m.h
//--- dir2/module.modulemap
module M { umbrella "sub" }
//--- dir2/sub/m.h

//--- tu1.c
#include "sub/m.h"

//--- tu2.c
#include "sub/m.h"

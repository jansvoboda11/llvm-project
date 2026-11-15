// The scanner reuses parts of the module dependency information across
// translation units. Check that translation units in the same context get the
// same modules, and that a translation unit in a different context that uses
// the same module files (warning options don't affect them) gets different
// modules, including for a module whose dependency differs only by context.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed "s|DIR|%/t|g" %t/cdb.json.template > %t/cdb.json

// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 1 \
// RUN:   -format experimental-full > %t/deps.json
// RUN: cat %t/deps.json | sed 's:\\\\\?:/:g' \
// RUN:   | %scan-deps-filter --fields=clang-module-deps,command-line,context-hash,input-file,name \
// RUN:   | FileCheck -DPREFIX=%/t %s

// CHECK:      {
// CHECK-NEXT:   "modules": [
// CHECK-NEXT:     {
// CHECK-NEXT:       "clang-module-deps": [
// CHECK-NEXT:         {
// CHECK-NEXT:           "context-hash": "[[B_HASH1:.*]]"
// CHECK-NEXT:           "module-name": "B"
// CHECK-NEXT:         }
// CHECK-NEXT:       ]
// CHECK-NEXT:       "command-line": [
// CHECK:              "-Wall"
// CHECK:            ]
// CHECK-NEXT:       "context-hash": "[[A_HASH1:.*]]"
// CHECK-NEXT:       "name": "A"
// CHECK-NEXT:     }
// CHECK-NEXT:     {
// CHECK-NEXT:       "clang-module-deps": [
// CHECK-NEXT:         {
// CHECK-NEXT:           "context-hash": "[[B_HASH2:.*]]"
// CHECK-NEXT:           "module-name": "B"
// CHECK-NEXT:         }
// CHECK-NEXT:       ]
// CHECK-NEXT:       "command-line": [
// CHECK-NOT:          "-Wall"
// CHECK:            ]
// CHECK-NEXT:       "context-hash": "[[A_HASH2:.*]]"
// CHECK-NEXT:       "name": "A"
// CHECK-NEXT:     }
// CHECK-NEXT:     {
// CHECK-NEXT:       "clang-module-deps": []
// CHECK-NEXT:       "command-line": [
// CHECK:              "-Wall"
// CHECK:            ]
// CHECK-NEXT:       "context-hash": "[[B_HASH1]]"
// CHECK-NEXT:       "name": "B"
// CHECK-NEXT:     }
// CHECK-NEXT:     {
// CHECK-NEXT:       "clang-module-deps": []
// CHECK-NEXT:       "command-line": [
// CHECK-NOT:          "-Wall"
// CHECK:            ]
// CHECK-NEXT:       "context-hash": "[[B_HASH2]]"
// CHECK-NEXT:       "name": "B"
// CHECK-NEXT:     }
// CHECK-NEXT:   ]
// CHECK-NEXT:   "translation-units": [
// CHECK-NEXT:     {
// CHECK:            "clang-module-deps": [
// CHECK-NEXT:         {
// CHECK-NEXT:           "context-hash": "[[A_HASH1]]"
// CHECK-NEXT:           "module-name": "A"
// CHECK-NEXT:         }
// CHECK-NEXT:       ]
// CHECK:            "input-file": "{{.*}}tu1.c"
// CHECK-NEXT:     }
// CHECK:          {
// CHECK:            "clang-module-deps": [
// CHECK-NEXT:         {
// CHECK-NEXT:           "context-hash": "[[A_HASH2]]"
// CHECK-NEXT:           "module-name": "A"
// CHECK-NEXT:         }
// CHECK-NEXT:       ]
// CHECK:            "input-file": "{{.*}}tu2.c"
// CHECK-NEXT:     }
// CHECK:          {
// CHECK:            "clang-module-deps": [
// CHECK-NEXT:         {
// CHECK-NEXT:           "context-hash": "[[A_HASH1]]"
// CHECK-NEXT:           "module-name": "A"
// CHECK-NEXT:         }
// CHECK-NEXT:       ]
// CHECK:            "input-file": "{{.*}}tu3.c"
// CHECK-NEXT:     }

//--- cdb.json.template
[
  {
    "directory": "DIR",
    "command": "clang -Wall -fsyntax-only DIR/tu1.c -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache",
    "file": "DIR/tu1.c"
  },
  {
    "directory": "DIR",
    "command": "clang -fsyntax-only DIR/tu2.c -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache",
    "file": "DIR/tu2.c"
  },
  {
    "directory": "DIR",
    "command": "clang -Wall -fsyntax-only DIR/tu3.c -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache",
    "file": "DIR/tu3.c"
  },
]

//--- module.modulemap
module A { header "A.h" }
module B { header "B.h" }

//--- A.h
#include "B.h"

//--- B.h

//--- tu1.c
#include "A.h"

//--- tu2.c
#include "A.h"

//--- tu3.c
#include "A.h"

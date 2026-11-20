// Check that compiler instances that share parsed module map files each
// report the diagnostics from parsing them, at the right locations, and that
// sharing them doesn't change the scan result.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.in > %t/cdb.json

// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 1 \
// RUN:   -format experimental-full -o %t/shared.json 2> %t/shared.err
// RUN: FileCheck %s --input-file=%t/shared.err
// RUN: rm -rf %t/cache
// RUN: clang-scan-deps -compilation-database %t/cdb.json -j 1 \
// RUN:   -share-parsed-module-maps=false \
// RUN:   -format experimental-full -o %t/unshared.json 2> %t/unshared.err
// RUN: diff %t/shared.json %t/unshared.json
// RUN: diff %t/shared.err %t/unshared.err

// The warning is reported by the instance scanning each TU and by the
// instance building the module it imports, with and without sharing.
// CHECK:      Diagnostics while scanning dependencies for '{{.*}}tu1.c':
// CHECK-NEXT: {{.*}}module.modulemap:1:11: warning: unknown attribute 'tu_attr'
// CHECK-NEXT: {{.*}}module.modulemap:1:11: warning: unknown attribute 'tu_attr'
// CHECK-NEXT: Diagnostics while scanning dependencies for '{{.*}}tu2.c':
// CHECK-NEXT: {{.*}}module.modulemap:1:11: warning: unknown attribute 'tu_attr'
// CHECK-NEXT: {{.*}}module.modulemap:1:11: warning: unknown attribute 'tu_attr'

// RUN: not clang-scan-deps -share-parsed-module-maps=maybe 2>&1 \
// RUN:   | FileCheck %s --check-prefix=BAD-VALUE
// BAD-VALUE: for the --share-parsed-module-maps option: invalid value 'maybe', expected 'true' or 'false'

//--- cdb.json.in
[{
  "directory": "DIR",
  "command": "clang -fsyntax-only DIR/tu1.c -I DIR/inc -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache -Xclang -fmodules-lazy-load-module-maps",
  "file": "DIR/tu1.c"
},{
  "directory": "DIR",
  "command": "clang -fsyntax-only DIR/tu2.c -I DIR/inc -fmodules -fimplicit-module-maps -fmodules-cache-path=DIR/cache -Xclang -fmodules-lazy-load-module-maps",
  "file": "DIR/tu2.c"
}]

//--- inc/module.modulemap
module A [tu_attr] { header "a.h" }
module B { header "b.h" }

//--- inc/a.h
//--- inc/b.h

//--- tu1.c
#include "a.h"

//--- tu2.c
#include "b.h"

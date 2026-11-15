// Check that modules compiled asynchronously resolve relative paths against
// the working directory of the compilation rather than that of the scanner
// process. Such PCMs used to be built from whatever was found relative to the
// process working directory, only to be rejected and rebuilt by the real scan.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: sed -e "s|DIR|%/t|g" %t/cdb.json.in > %t/cdb.json

// RUN: cd %t/decoy && clang-scan-deps -compilation-database %t/cdb.json -j 2 \
// RUN:   -format experimental-full -async-scan-modules \
// RUN:   -log-path=%t/log.txt > %t/async.json
// RUN: FileCheck %s --input-file=%t/async.json -DPREFIX=%/t

// The module is compiled exactly once, and what was compiled asynchronously
// does not get dropped by the real scan.
// RUN: grep "pcm_compile" %t/log.txt | count 1
// RUN: grep "async pcm_compile" %t/log.txt | count 1
// RUN: not grep "pcm_dropped" %t/log.txt

// CHECK:      "file-deps": [
// CHECK-NEXT:   "[[PREFIX]]/proj/include/module.modulemap",
// CHECK-NEXT:   "[[PREFIX]]/proj/include/a.h"
// CHECK-NOT:  decoy

//--- cdb.json.in
[{
  "directory": "DIR/proj",
  "command": "clang -c main.c -Iinclude -fmodules -fmodules-cache-path=DIR/module-cache -fimplicit-modules -fimplicit-module-maps",
  "file": "main.c"
}]

//--- proj/include/module.modulemap
module A { header "a.h" }
//--- proj/include/a.h
void a_real(void);
//--- proj/main.c
#include "a.h"

//--- decoy/include/module.modulemap
module A { header "a.h" }
//--- decoy/include/a.h
#include "decoy_only.h"
void a_decoy(void);
//--- decoy/include/decoy_only.h

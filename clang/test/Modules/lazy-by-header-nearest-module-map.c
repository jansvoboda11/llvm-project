// Test that lazily loading module maps by header name only considers the
// nearest module map in the header's directory hierarchy, like eager loading,
// even if that module map doesn't cover the header.

// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-eager -E %t/tu.c -o %t/eager.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-lazy -E %t/tu.c -o %t/lazy.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager.i
// RUN: FileCheck %s --input-file=%t/lazy.i

// CHECK-NOT: #pragma clang module import
// CHECK: int a;

//--- module.modulemap
module Outer { header "sub/a.h" }

//--- sub/module.modulemap
module Inner { header "x.h" }

//--- sub/x.h
//--- sub/a.h
int a;

//--- tu.c
#include "sub/a.h"

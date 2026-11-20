// REQUIRES: case-insensitive-filesystem

// Test that lazily loading module maps by header name finds modules whose
// headers are spelled with different case in the module map than in the
// include directive on case-insensitive file systems, like eager loading
// (which matches headers by file).

// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-eager -E %t/tu.c -o %t/eager.i \
// RUN:   -Wno-nonportable-include-path
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-lazy -E %t/tu.c -o %t/lazy.i \
// RUN:   -Wno-nonportable-include-path -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager.i
// RUN: FileCheck %s --input-file=%t/lazy.i

// CHECK: #pragma clang module import A
// CHECK: #pragma clang module import B.x

//--- module.modulemap
module A { header "Foo.h" }
module B {
  umbrella "Inc"
  module * { export * }
}

//--- Foo.h
//--- Inc/x.h

//--- tu.c
#include "foo.h"
#include "inc/x.h"

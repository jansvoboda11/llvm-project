// Test that lazily loading module maps by header name finds modules whose
// headers are spelled differently in the module map than in the include
// directive, like eager loading (which matches headers by file).

// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-eager -E %t/tu.c -o %t/eager.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t \
// RUN:   -fmodules-cache-path=%t/cache-lazy -E %t/tu.c -o %t/lazy.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager.i
// RUN: FileCheck %s --input-file=%t/lazy.i

// CHECK: #pragma clang module import Dot
// CHECK: #pragma clang module import DoubleSlash
// CHECK: #pragma clang module import DotDot
// CHECK: #pragma clang module import UmbrellaDot.u

//--- module.modulemap
module Dot { header "./dot.h" }
module DoubleSlash { header "sub//double-slash.h" }
module DotDot { header "sub/../dot-dot.h" }
module UmbrellaDot {
  umbrella "./umbrella"
  module * { export * }
}

//--- dot.h
//--- sub/double-slash.h
//--- dot-dot.h
//--- umbrella/u.h

//--- tu.c
#include "dot.h"
#include "sub/double-slash.h"
#include "dot-dot.h"
#include "umbrella/u.h"

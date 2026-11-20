// REQUIRES: symlinks

// Test that lazily loading module maps by header name finds the module of a
// header that is included through a symlink to a header listed in the module
// map, like eager loading (which matches headers by file). This layout is used
// e.g. by `pthread.h -> pthread/pthread.h` in Darwin SDKs.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: ln -s sub/p.h %t/root/p.h

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/root \
// RUN:   -fmodules-cache-path=%t/cache-eager -E %t/tu.c -o %t/eager.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/root \
// RUN:   -fmodules-cache-path=%t/cache-lazy -E %t/tu.c -o %t/lazy.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager.i
// RUN: FileCheck %s --input-file=%t/lazy.i

// CHECK: #pragma clang module import P

//--- root/module.modulemap
module P { header "sub/p.h" }
module Q { header "q.h" }
// Modules with umbrella headers are always candidates, they must not prevent
// looking at the real path.
module U { umbrella header "u.h" }

//--- root/sub/p.h
//--- root/q.h
//--- root/u.h

//--- tu.c
#include "p.h"

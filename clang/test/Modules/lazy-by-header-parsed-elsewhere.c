// Test that lazily loading module maps by header name finds modules from module
// map files that were already parsed even if they are not in the header's
// directory hierarchy (below the search root), like eager loading, which loads
// all modules of every module map file it finds.

// RUN: rm -rf %t
// RUN: split-file %s %t

// A header found relative to its includer, below the search directory that has
// the module map.
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/includer \
// RUN:   -fmodules-cache-path=%t/cache-eager -E %t/tu-includer.c -o %t/eager-includer.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/includer \
// RUN:   -fmodules-cache-path=%t/cache-lazy -E %t/tu-includer.c -o %t/lazy-includer.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --check-prefix=INCLUDER --input-file=%t/eager-includer.i
// RUN: FileCheck %s --check-prefix=INCLUDER --input-file=%t/lazy-includer.i

// INCLUDER: int x;
// INCLUDER: #pragma clang module import E

// A header outside of the directory of the module map that declares it.
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/outside/mm \
// RUN:   -I%t/outside/include -fmodules-cache-path=%t/cache-eager \
// RUN:   -E %t/tu-outside.m -o %t/eager-outside.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/outside/mm \
// RUN:   -I%t/outside/include -fmodules-cache-path=%t/cache-lazy \
// RUN:   -E %t/tu-outside.m -o %t/lazy-outside.i -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --check-prefix=OUTSIDE --input-file=%t/eager-outside.i
// RUN: FileCheck %s --check-prefix=OUTSIDE --input-file=%t/lazy-outside.i

// OUTSIDE: #pragma clang module import B

//--- includer/module.modulemap
module D { textual header "d/x.h" }
module E { header "d/y.h" }
//--- includer/d/x.h
int x;
#include "y.h"
//--- includer/d/y.h
//--- tu-includer.c
#include <d/x.h>

//--- outside/mm/module.modulemap
module A { header "a.h" }
module B { header "../include/b.h" }
//--- outside/mm/a.h
//--- outside/include/b.h
//--- tu-outside.m
@import A;
#include "b.h"

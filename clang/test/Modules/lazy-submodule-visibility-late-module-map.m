// Test that visibility propagated through submodules that haven't been
// deserialized yet still applies when the module map defining them is loaded
// afterwards, which deserializes them.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x objective-c -I%t/inc \
// RUN:   -emit-module -fmodule-name=Lazy %t/inc/module.modulemap \
// RUN:   -o %t/Lazy.pcm

// Importing Lazy.G deserializes just Lazy and Lazy.G.
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -fimplicit-module-maps \
// RUN:   -fmodule-file=Lazy=%t/Lazy.pcm -fsyntax-only %t/tu-stats.m \
// RUN:   -print-stats 2>&1 | FileCheck %s
// CHECK: 2/5 submodules read

// Including a header next to the module map loads it after Lazy.B and Lazy.C
// have been made visible.
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -fimplicit-module-maps \
// RUN:   -fmodule-file=Lazy=%t/Lazy.pcm -fsyntax-only %t/tu.m -verify

//--- inc/module.modulemap
module Lazy {
  explicit module B { header "B.h" export C }
  explicit module C { header "C.h" }
  explicit module G { header "G.h" export B }
  explicit module D { header "D.h" }
}
//--- inc/B.h
#define B_MACRO
extern int b_val;
//--- inc/C.h
#define C_MACRO
extern int c_val;
//--- inc/G.h
#define G_MACRO
extern int g_val;
//--- inc/D.h
#define D_MACRO
extern int d_val;
//--- inc/NotModular.h
#define NOT_MODULAR_MACRO

//--- tu-stats.m
@import Lazy.G;

//--- tu.m
// expected-no-diagnostics
@import Lazy.G;
#include "inc/NotModular.h"
#if !defined(G_MACRO) || !defined(B_MACRO) || !defined(C_MACRO)
#error G_MACRO, B_MACRO and C_MACRO should be visible
#endif
#ifdef D_MACRO
#error D_MACRO should not be visible yet
#endif
int *gbc[] = {&g_val, &b_val, &c_val};
@import Lazy.D;
int *d = &d_val;

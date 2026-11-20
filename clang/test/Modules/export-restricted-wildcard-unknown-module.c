// Test that a wildcard export restricted to a module that isn't imported
// doesn't re-export anything after being loaded from a module file, like when
// the module is built from source.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x c -I%t -emit-module \
// RUN:   -fmodule-name=Other %t/module.modulemap -o %t/Other.pcm
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x c -I%t -emit-module \
// RUN:   -fmodule-name=W -fmodule-file=Other=%t/Other.pcm \
// RUN:   %t/module.modulemap -o %t/W.pcm
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x c -I%t \
// RUN:   -fmodule-file=W=%t/W.pcm -fmodule-file=Other=%t/Other.pcm \
// RUN:   -fsyntax-only -verify %t/tu.c

//--- module.modulemap
module Other { header "Other.h" }
module Unrelated { header "Unrelated.h" }
module W { header "W.h" export Unrelated.* }

//--- Other.h
#define OTHER_MACRO
extern int other_val;

//--- Unrelated.h

//--- W.h
#include "Other.h"
extern int w_val;

//--- tu.c
#pragma clang module import W
#ifdef OTHER_MACRO
#error OTHER_MACRO should not be visible
#endif
int *w = &w_val;
int *other = &other_val; // expected-error{{missing '#include "Other.h"'; 'other_val' must be declared before it is used}}
                         // expected-note@Other.h:2{{declaration here is not visible}}

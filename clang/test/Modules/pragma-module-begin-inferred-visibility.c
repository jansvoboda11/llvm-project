// Test that a submodule inferred by '#pragma clang module begin' doesn't share
// its visibility ID with another module, which would make that module visible
// along with it.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x c -emit-module \
// RUN:   -fmodule-name=First %t/module.modulemap -o %t/First.pcm
// RUN: %clang_cc1 -fmodules -fno-implicit-modules \
// RUN:   -fmodules-local-submodule-visibility -fmodule-name=M \
// RUN:   -fmodule-map-file=%t/module.modulemap -fmodule-file=%t/First.pcm \
// RUN:   -fsyntax-only -verify %t/tu.c

//--- module.modulemap
module First { header "First.h" }
module M { umbrella "M" module * {} }

//--- First.h
extern int first_val;

//--- M/Inferred.h

//--- tu.c
#pragma clang module begin M.Inferred
int *p = &first_val; // expected-error{{missing '#include "First.h"'; 'first_val' must be declared before it is used}}
                     // expected-note@First.h:1{{declaration here is not visible}}
#pragma clang module end

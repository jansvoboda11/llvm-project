// Test that the exports of a lazily deserialized submodule reflect imports
// added to it after deserialization, instead of just what the visibility graph
// in the module file says.

// RUN: rm -rf %t
// RUN: split-file %s %t
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x objective-c -I%t \
// RUN:   -emit-module -fmodule-name=Other %t/module.modulemap -o %t/Other.pcm
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x objective-c -I%t \
// RUN:   -emit-module -fmodule-name=Lazy %t/module.modulemap -o %t/Lazy.pcm
// RUN: %clang_cc1 -fmodules -fno-implicit-modules -x objective-c -I%t \
// RUN:   -emit-module -fmodule-name=Top -fmodule-file=Lazy=%t/Lazy.pcm \
// RUN:   %t/module.modulemap -o %t/Top.pcm

// Importing Top deserializes Lazy.B lazily (without the module map), and the
// TU then adds an import to it, which it re-exports.
// RUN: %clang_cc1 -fmodules -fno-implicit-modules \
// RUN:   -fmodules-local-submodule-visibility -fmodule-name=Lazy \
// RUN:   -fmodule-file=Top=%t/Top.pcm -fmodule-file=Lazy=%t/Lazy.pcm \
// RUN:   -fmodule-file=Other=%t/Other.pcm -fsyntax-only %t/tu.m -verify

//--- module.modulemap
module Other { header "Other.h" }
module Lazy {
  explicit module B { header "B.h" export * }
}
module Top { header "Top.h" }

//--- Other.h
#define OTHER_MACRO
extern int other_val;
//--- B.h
extern int b_val;
//--- Top.h
@import Lazy.B;

//--- tu.m
// expected-no-diagnostics
@import Top;
#pragma clang module begin Lazy.B
#pragma clang module import Other
#pragma clang module end
#pragma clang module import Lazy.B
#ifndef OTHER_MACRO
#error OTHER_MACRO should be visible
#endif
int *p = &other_val;

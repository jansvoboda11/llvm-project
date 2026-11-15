// In single-module-parse-mode, conditionals on undefined identifiers get
// skipped entirely, since the identifier might be defined by a module whose
// import was skipped. Check that this does not apply to include guards, which
// would otherwise hide the whole contents of guarded headers.

// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang_cc1 -fmodules -fmodules-cache-path=%t/cache \
// RUN:   -emit-module %t/module.modulemap -fmodule-name=B -o %t/cache/B.pcm \
// RUN:   -fmodules-single-module-parse-mode 2>&1 | FileCheck %s

// Guarded with #ifndef.
// CHECK:     B1.h:3:2: warning: success
// Guarded with #if !defined().
// CHECK:     B2.h:3:2: warning: success
// The guard only gets entered once.
// CHECK-NOT: B1.h:3:2: warning: success

// #ifndef that's not the first thing in the file is still skipped.
// CHECK-NOT: B3.h:3:2: error: unreachable
// So is nested #ifndef.
// CHECK-NOT: B3.h:7:2: error: unreachable
// And #ifdef in place of the guard.
// CHECK-NOT: B4.h:2:2: error: unreachable

//--- module.modulemap
module B {
  header "B1.h"
  header "B2.h"
  header "B3.h"
  header "B4.h"
}
//--- B1.h
#ifndef B1_H
#define B1_H
#warning success
#endif
//--- B2.h
#if !defined(B2_H)
#define B2_H
#warning success
#include "B1.h"
#endif
//--- B3.h
#define B3_SOMETHING
#ifndef UNDEFINED
#error unreachable
#endif
#ifdef B3_SOMETHING
#ifndef UNDEFINED
#error unreachable
#endif
#endif
//--- B4.h
#ifdef UNDEFINED
#error unreachable
#endif

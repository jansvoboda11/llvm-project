// Test that lazily parsed module map files that extend or redefine an already
// loaded top-level module are handled the same way as with eager loading.

// RUN: rm -rf %t
// RUN: split-file %s %t

// A submodule of an already loaded module declared in another module map file
// is added to the existing module.
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/ext/A -I%t/ext/Ext \
// RUN:   -fmodules-cache-path=%t/cache-ext-eager -fsyntax-only %t/tu-ext.c -verify
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/ext/A -I%t/ext/Ext \
// RUN:   -fmodules-cache-path=%t/cache-ext-lazy -fsyntax-only %t/tu-ext.c -verify \
// RUN:   -fmodules-lazy-load-module-maps

// A redefinition of an already loaded module in a module map file that was
// found through a header of a different module is diagnosed.
// RUN: not %clang_cc1 -fmodules -fimplicit-module-maps -I%t/redef/d1 -I%t/redef/d2 \
// RUN:   -fmodules-cache-path=%t/cache-redef-eager -fsyntax-only %t/tu-redef.c 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REDEF
// RUN: not %clang_cc1 -fmodules -fimplicit-module-maps -I%t/redef/d1 -I%t/redef/d2 \
// RUN:   -fmodules-cache-path=%t/cache-redef-lazy -fsyntax-only %t/tu-redef.c 2>&1 \
// RUN:   -fmodules-lazy-load-module-maps | FileCheck %s --check-prefix=REDEF

// REDEF: d2{{[/\\]}}module.modulemap:1:8: error: redefinition of module 'A'
// REDEF: d1{{[/\\]}}module.modulemap:1:8: note: previously defined here

//--- ext/A/module.modulemap
module A { header "a.h" }
//--- ext/A/a.h
//--- ext/Ext/module.modulemap
module A.Sub { header "sub.h" }
//--- ext/Ext/sub.h

//--- tu-ext.c
#include "a.h"
#include "sub.h" // expected-warning {{missing submodule 'A.Sub'}}

//--- redef/d1/module.modulemap
module A { header "a.h" }
//--- redef/d1/a.h
//--- redef/d2/module.modulemap
module A { header "a2.h" }
module Other { header "o.h" }
//--- redef/d2/a2.h
//--- redef/d2/o.h

//--- tu-redef.c
#include "a.h"
#include "o.h"

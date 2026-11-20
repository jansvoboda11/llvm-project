// Test that lazy module map loading does not stop looking for module maps
// covering a header just because the header is already known to belong to some
// module, if a module map that eager loading would have loaded can provide a
// better owner for the header (non-textual, public, available).

// RUN: rm -rf %t
// RUN: split-file %s %t

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/textual \
// RUN:   -fmodules-cache-path=%t/cache-eager-textual -E %t/tu.c -o %t/eager-textual.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/textual \
// RUN:   -fmodules-cache-path=%t/cache-lazy-textual -E %t/tu.c -o %t/lazy-textual.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager-textual.i
// RUN: FileCheck %s --input-file=%t/lazy-textual.i

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/textual-sibling \
// RUN:   -fmodules-cache-path=%t/cache-eager-sibling -E %t/tu.c -o %t/eager-sibling.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/textual-sibling \
// RUN:   -fmodules-cache-path=%t/cache-lazy-sibling -E %t/tu.c -o %t/lazy-sibling.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager-sibling.i
// RUN: FileCheck %s --input-file=%t/lazy-sibling.i

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/private \
// RUN:   -fmodules-cache-path=%t/cache-eager-private -E %t/tu.c -o %t/eager-private.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/private \
// RUN:   -fmodules-cache-path=%t/cache-lazy-private -E %t/tu.c -o %t/lazy-private.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager-private.i
// RUN: FileCheck %s --input-file=%t/lazy-private.i

// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/unavailable \
// RUN:   -fmodules-cache-path=%t/cache-eager-unavail -E %t/tu.c -o %t/eager-unavail.i
// RUN: %clang_cc1 -fmodules -fimplicit-module-maps -I%t/unavailable \
// RUN:   -fmodules-cache-path=%t/cache-lazy-unavail -E %t/tu.c -o %t/lazy-unavail.i \
// RUN:   -fmodules-lazy-load-module-maps
// RUN: FileCheck %s --input-file=%t/eager-unavail.i
// RUN: FileCheck %s --input-file=%t/lazy-unavail.i

// CHECK: #pragma clang module import A
// CHECK: #pragma clang module import B

//--- tu.c
#include "a.h"
#include "sub/b.h"

// Same module map: A lists b.h as textual, B owns it. Lazily loading A for
// a.h must not make b.h textual.
//--- textual/module.modulemap
module A { header "a.h" textual header "sub/b.h" }
module B { header "sub/b.h" }
//--- textual/a.h
//--- textual/sub/b.h

// Sibling module map: B owns sub/b.h in a module map next to the header.
//--- textual-sibling/module.modulemap
module A { header "a.h" textual header "sub/b.h" }
//--- textual-sibling/sub/module.modulemap
module B { header "b.h" }
//--- textual-sibling/a.h
//--- textual-sibling/sub/b.h

// A private header in A must not hide the public header in B.
//--- private/module.modulemap
module A { header "a.h" private header "sub/b.h" }
//--- private/sub/module.modulemap
module B { header "b.h" }
//--- private/a.h
//--- private/sub/b.h

// A header in an unavailable module must not hide an available module.
//--- unavailable/module.modulemap
module A {
  header "a.h"
  module S {
    requires nonexistent_feature
    header "sub/b.h"
  }
}
//--- unavailable/sub/module.modulemap
module B { header "b.h" }
//--- unavailable/a.h
//--- unavailable/sub/b.h

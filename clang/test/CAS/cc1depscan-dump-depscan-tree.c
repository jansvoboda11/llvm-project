// -cc1depscan's -dump-depscan-tree= writes the scanned include-tree's CASID to
// a side file. A failure to open that file must be a hard error: it used to
// report the diagnostic and then carry on writing to the bad stream and return
// 0, so `-dump-depscan-tree=/bad/path` printed `error:` and exited
// successfully.
//
// REQUIRES: ondisk_cas
// RUN: rm -rf %t
// RUN: split-file %s %t

// The happy path: the dumped ID is the -fcas-include-tree ID in the response
// file.
// RUN: %clang -cc1depscan -dump-depscan-tree=%t/tree.txt -o %t/resp.rsp \
// RUN:     -cc1-args -cc1 -triple arm64-apple-macosx -emit-obj -x c \
// RUN:     -o %t/t.o %t/t.c -fcas-path %t/cas
// RUN: FileCheck %s -check-prefix=TREE -input-file %t/tree.txt
// TREE: llvmcas://{{[[:xdigit:]]+}}
// RUN: FileCheck %s -check-prefix=RESP -input-file %t/resp.rsp
// RESP: "-fcas-include-tree" "llvmcas://{{[[:xdigit:]]+}}"

// The failure path: a diagnostic *and* a non-zero exit status.
// RUN: not %clang -cc1depscan -dump-depscan-tree=%t/no-such-dir/tree.txt \
// RUN:     -o %t/resp2.rsp -cc1-args -cc1 -triple arm64-apple-macosx \
// RUN:     -emit-obj -x c -o %t/t.o %t/t.c -fcas-path %t/cas 2>&1 \
// RUN:   | FileCheck %s -check-prefix=BADPATH
// BADPATH: error: unable to open output file '{{.*}}no-such-dir{{[/\\]}}tree.txt'

//--- t.c
int f(void) { return 0; }

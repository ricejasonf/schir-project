// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   %s -o %t
// RUN: %t

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

// Check a chain of results that needs 11 iterations of nbdl-flatten.

namespace {
namespace foo {
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp f0 f1 f2 f3 f4 f5 f6 f7 f8 f9)

; // Define each function after the function that it visits.
(define-fn f9 ((X : 'int)) -> (!nbdl.unknown) (return X))
(define-fn f8 ((X : 'int)) -> (!nbdl.unknown) (return (visit f9 X)))
(define-fn f7 ((X : 'int)) -> (!nbdl.unknown) (return (visit f8 X)))
(define-fn f6 ((X : 'int)) -> (!nbdl.unknown) (return (visit f7 X)))
(define-fn f5 ((X : 'int)) -> (!nbdl.unknown) (return (visit f6 X)))
(define-fn f4 ((X : 'int)) -> (!nbdl.unknown) (return (visit f5 X)))
(define-fn f3 ((X : 'int)) -> (!nbdl.unknown) (return (visit f4 X)))
(define-fn f2 ((X : 'int)) -> (!nbdl.unknown) (return (visit f3 X)))
(define-fn f1 ((X : 'int)) -> (!nbdl.unknown) (return (visit f2 X)))
(define-fn f0 ((X : 'int)) -> (!nbdl.unknown) (return (visit f1 X)))
(finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  SCHIR_ASSERT(foo::f0(5) == 5);
}

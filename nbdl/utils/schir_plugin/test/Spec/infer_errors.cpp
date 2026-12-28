// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_NOT_INFERRED -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_RETURN_MISMATCH -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_NOT_CONVERGED -fsyntax-only -Xclang -verify %s

#include <nbdl/spec.hpp>

// Errors from the inference passes are raised by finalize-module
// with notes at the locations of the operations.
// expected-error@* {{nbdl inference passes failed}}

#ifdef TEST_NOT_INFERRED
// expected-note@+5 {{unable to infer result type of function: ::identity}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp identity)
(define-fn identity ((A : !nbdl.unknown)) -> (!nbdl.unknown)
  (return A))
(finalize-module)
}
#endif

#ifdef TEST_RETURN_MISMATCH
// expected-note@+6 {{type of return ('f32') does not match the type of a previous return ('i32')}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp bad_returns)
(define-fn bad_returns ((A : 'bool)) -> (!nbdl.unknown)
  (match-if A (return 1) (return 2.5)))
(finalize-module)
}
#endif

#ifdef TEST_NOT_CONVERGED
// expected-note@* {{nbdl-flatten did not converge after 64 iterations}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) - > current-source-loc list number->string
                           string-append string->symbol))

(define (Name N)
  (string->symbol (string-append "f" (number->string N))))

; // Define N functions that each visit the previous one.
(define (define-chain N Callee)
  (if (> N 0)
    (define-chain (- N 1)
      (make-fn (current-source-loc) (Name N) (list 'int) (list !nbdl.unknown)
        (lambda (X)
          (return (if Callee (visit Callee X) X)))))))

(define-chain 64 #f)
(finalize-module)
}
#endif

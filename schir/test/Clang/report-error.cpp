// RUN: clang++ -I %schir_module_path -fsyntax-only -fplugin=SchirClang.so -Xclang -verify %s

// Report each caught error and continue to the end of the pragma.
// expected-error@15{{first error}}
// expected-note@16{{note of the first error}}
// expected-error@17{{second error}}
// expected-error@13{{uncaught exception of non-error type: 42}}
// expected-error@19{{last error}}
#pragma schir_scheme
{
(import (schir base) (schir clang))
(define (report Thunk)
  (guard (E (else (report-error E)))
    (Thunk)))
(report (lambda () (error "first error"
                          (error-note "note of the first error" 'note))))
(report (lambda () (error "second error")))
(report (lambda () (raise 42)))
(error "last error")
}

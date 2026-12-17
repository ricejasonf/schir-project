// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

#include <nbdl/spec.hpp>

// expected-note@* 3 {{error raised here}}

// expected-error@+5 {{expecting a store to match (see lift-store)}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn match_raw_struct () -> ()
  (match (construct 'int 5)
    (else => (lambda (X) (return))))
  (return))
(finalize-module)
}

// expected-error@+6 {{expecting a member name as a struct key: foo::key}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct struct_with_bad_key ()
  (member: '.x 'int (init-args: 1))
  (member: 'foo::key 'int (init-args: 2)))
(finalize-module)
}

// expected-error@+5 {{operation failed verification}}
// expected-note@+6 {{'nbdl.define_member' op member is defined more than once: x}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct struct_with_duplicate_member ()
  (member: '.x 'int (init-args: 1))
  (member: '.x 'int (init-args: 2)))
(finalize-module)
}

// expected-error@+17 {{operation failed verification}}
// expected-note@+16 {{'nbdl.define_struct' op expecting only members in the body: nbdl.construct}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) current-source-loc list source-loc)
        (only (schir mlir) create-op result))
(define (build-int)
  (result (create-op "nbdl.construct"
                     (loc: 0)
                     (operands:)
                     (attributes:)
                     (result-types: (!cpp 'int)))))
(make-struct (current-source-loc) "struct_with_body_op" '()
  (lambda (Self)
    (define V (build-int))
    (define A '.a)
    (define B '.b)
    (list (list A V (source-loc A)) (list B V (source-loc B)))))
(finalize-module)
}

// expected-error@+5 {{expecting a store as the root of a path (see lift-store)}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn get_raw_struct ((Sink : 'int)) -> ()
  (visit Sink (get (construct 'int 5) '.x))
  (return))
(finalize-module)
}

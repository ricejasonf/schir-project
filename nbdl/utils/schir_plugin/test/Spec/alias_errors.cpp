// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

#include <nbdl/spec.hpp>

// expected-note@* 1 {{error raised here}}
// expected-error@* {{nbdl inference passes failed}}

// expected-error@+4 {{expecting a type: }}
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias raw_alias
  (construct 'int 5))
}

// expected-note@+8 {{unable to get with a key from an alias that is not visible to C++: named_point}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct point ()
  (member: '.x 'int (init-args: 1)))
(define-alias named_point point)
(define-fn point_z ((P : named_point)) -> ((!cpp 'int))
  (match (get (lift-store P) '.z)
    (else => (lambda (Z) (return Z)))))
(finalize-module)
}

// Leave a definition that fails verification last.
// expected-error@+5 {{operation failed verification}}
// expected-note@+4 {{aliased type is not resolved: '!nbdl.unknown'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias unresolved_alias !auto)
}

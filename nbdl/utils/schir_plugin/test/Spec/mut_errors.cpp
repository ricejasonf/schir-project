// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -Xclang -verify %s

#include <nbdl/spec.hpp>

// expected-note@* 4 {{error raised here}}

// Reject mut! within a path.
// expected-error@+6 {{mut! is only valid as an operand of visit}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp mut_in_get)
(define-match-fn mut_in_get (X Fn)
  (visit Fn (get (mut! X) '.a)))
(finalize-module)
}

// Reject mut! on the callee of a visit.
// expected-error@+6 {{mut! is only valid as an operand of visit}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp mut_callee)
(define-match-fn mut_callee (X Fn)
  (visit (mut! Fn) X))
(finalize-module)
}

// Reject child-stable-mut! outside of a visit operand.
// expected-error@+6 {{child-stable-mut! is only valid as an operand of visit}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec impl))
(export-cpp child_stable_in_get)
(define-match-fn child_stable_in_get (X Fn)
  (visit Fn (get (child-stable-mut! X) '.a)))
(finalize-module)
}

// Reject assign! as an operand of visit.
// expected-error@+6 {{assign! has no result}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp assign_operand)
(define-match-fn assign_operand (X Y Fn)
  (visit Fn (assign! X Y)))
(finalize-module)
}

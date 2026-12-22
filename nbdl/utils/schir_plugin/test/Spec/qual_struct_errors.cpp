// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_TYPES -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_MUT -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_CONST -Xclang -verify %s

#include <nbdl/spec.hpp>

#ifdef TEST_TYPES
// expected-error@+5 {{expecting a !nbdl.struct type}}
#pragma schir_scheme
{
(import (nbdl spec))
; // Qualify a type that is not a struct.
(define-fn bad_param ((X : (& 'int))) -> ()
  (return))
(finalize-module)
}

// expected-error@+5 {{expecting a !nbdl.struct type}}
#pragma schir_scheme
{
(import (nbdl spec))
; // Qualify a const type that is not a struct.
(define-fn bad_const_param ((X : (const& "int"))) -> ()
  (return))
(finalize-module)
}

// expected-error@+6 {{mlir type parse failed}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))
; // Qualify a type that is neither a C++ type nor a struct.
(define-fn bad_qual ((X : (type "!nbdl.qual<i32, const>"))) -> ()
  (return))
(finalize-module)
}
#endif

#ifdef TEST_MUT
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+10 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual<!nbdl.struct<@tally>, const, lvalue_ref>' to '!nbdl.qual<!nbdl.struct<@tally>, lvalue_ref>'}}
// expected-note@+13 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual<!nbdl.struct<@tally>, const, lvalue_ref>' to '!nbdl.qual<!nbdl.struct<@tally>, lvalue_ref>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct tally ())
(define-fn increment_tally ((T : (& tally))) -> ()
  (return))
; // Pass a struct to a mutable reference parameter without mut!.
(define-fn increment_struct ((T : tally)) -> ()
  (visit increment_tally T)
  (return))
; // Pass a mutable reference to a mutable reference parameter without mut!.
(define-fn increment_ref ((T : (& tally))) -> ()
  (visit increment_tally T)
  (return))
(finalize-module)
}
#endif

#ifdef TEST_CONST
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+9 {{Invalid visit mapping for argument 0}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct tally ())
(define-fn increment_tally ((T : (& tally))) -> ()
  (return))
; // Pass a const reference to a mutable reference parameter.
(define-fn increment_const ((T : (const& tally))) -> ()
  (visit increment_tally (mut! T))
  (return))
(finalize-module)
}
#endif

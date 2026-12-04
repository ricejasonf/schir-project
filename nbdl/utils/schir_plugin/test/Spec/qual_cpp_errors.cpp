// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 \
// RUN:   -DTEST_TYPES -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_MUT -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_RVALUE -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DTEST_CONST -Xclang -verify %s

#include <nbdl/spec.hpp>

namespace {
namespace foo {
struct counter {
  int value = 0;
};
}  // namespace foo
}  // namespace

#ifdef TEST_TYPES
// expected-error@* {{nbdl inference passes failed}}

// expected-error@+5 {{unknown type name 'not_a_type'}}
// expected-note@+4 {{clang type parsing failed for C++ typename: not_a_type&}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn bad_param ((X : (!cpp "not_a_type&"))) -> ()
  (return))
(finalize-module)
}

// expected-error@* {{a qualified C++ type cannot be an alternative of a store}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn raw_alt ((X : 'int)) -> ()
  (match-params ((Y : (!cpp "int&") (lift-store X)))
    (return)))
}
#endif

#ifdef TEST_MUT
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+13 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const>' to '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>'}}
// expected-note@+16 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const>' to '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>'}}
// expected-note@+19 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const>' to '!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, rvalue_ref>'}}
// expected-note@+26 {{'nbdl.cast_arg' op invalid cast from '!nbdl.qual_cpp<!nbdl.cpp<"tally">, const>' to '!nbdl.qual_cpp<!nbdl.cpp<"tally">, lvalue_ref>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn increment ((C : (!cpp "foo::counter&"))) -> ()
  (return))
(define-fn consume ((C : (!cpp "foo::counter&&"))) -> ()
  (return))
; // Pass a value to a mutable reference parameter without mut!.
(define-fn increment_copy ((C : 'foo::counter)) -> ()
  (visit increment C)
  (return))
; // Pass a mutable reference to a mutable reference parameter without mut!.
(define-fn increment_ref ((C : (!cpp "foo::counter&"))) -> ()
  (visit increment C)
  (return))
; // Pass a value to an rvalue reference parameter without mut!.
(define-fn consume_const ((C : 'foo::counter)) -> ()
  (visit consume C)
  (return))
(export-cpp tally)
(define-struct tally ())
(define-fn increment_tally ((T : (!cpp "tally&"))) -> ()
  (return))
; // Pass a struct to a mutable reference parameter without mut!.
(define-fn increment_struct ((T : tally)) -> ()
  (visit increment_tally T)
  (return))
(finalize-module)
}
#endif

#ifdef TEST_RVALUE
// expected-note@* 2 {{passing argument to parameter 'arg_0' here}}
// expected-error@+9 {{cannot bind to lvalue of type}}
// expected-error@+12 {{cannot bind to lvalue of type}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp consume consume_copy consume_ref)
(define-fn consume ((C : (!cpp "foo::counter&&"))) -> ()
  (return))
; // Leave binding a variable to an rvalue reference parameter to C++.
(define-fn consume_copy ((C : 'foo::counter)) -> ()
  (visit consume (mut! C))
  (return))
; // Pass an rvalue reference to an rvalue reference parameter.
(define-fn consume_ref ((C : (!cpp "foo::counter&&"))) -> ()
  (visit consume (mut! C))
  (return))
(write-nbdl-module (finalize-module))
}
#endif

#ifdef TEST_CONST
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+8 {{Invalid visit mapping for argument 0}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn increment ((C : (!cpp "foo::counter&"))) -> ()
  (return))
; // Pass a const reference to a mutable reference parameter.
(define-fn increment_const ((C : (!cpp "foo::counter const&"))) -> ()
  (visit increment (mut! C))
  (return))
(finalize-module)
}
#endif

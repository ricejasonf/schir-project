// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

#include <nbdl/spec.hpp>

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

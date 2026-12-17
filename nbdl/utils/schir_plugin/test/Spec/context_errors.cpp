// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

//
// Copyright Jason Rice 2025
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

// expected-note@* 2 {{error raised here}}

// expected-error@+5 {{operation failed verification}}
// expected-note@+6 {{'nbdl.define_member' op member is defined more than once: x}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context context_with_duplicate ()
  (member: '.x 'int (init-args: 1))
  (member: '.x 'int (init-args: 2)))
(finalize-module)
}

// expected-error@+5 {{expecting a member name as a struct key: foo::key}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context context_with_bad_key ()
  (member: 'foo::key 'int (init-args: 1)))
(finalize-module)
}

// expected-error@+4 {{unknown struct attribute: movable}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct struct_with_bad_attr () (attrs: movable)
  (member: '.x 'int (init-args: 1)))
}

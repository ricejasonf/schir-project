// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_RETURN -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_RETURN_CONTINUATION -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_ASSIGN -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_STRUCT -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_MEMBER -fsyntax-only -Xclang -verify %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

namespace {
namespace foo {
inline constexpr struct key_t { } key;
} // namespace foo
} // namespace

// expected-error@* {{nbdl inference passes failed}}

#ifdef TEST_RETURN
// expected-note@+8 {{store-compose result cannot be returned or stored}}
// expected-note@+7 {{the store-compose is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define foo::key 'foo::key)
(export-cpp compose_return)
(define-fn compose_return ((I : 'int)) -> (!nbdl.unknown)
  (return (store-compose foo::key (lift-store I) (lift-store I))))
(finalize-module)
}
#endif

#ifdef TEST_RETURN_CONTINUATION
// expected-note@+8 {{store-compose result cannot be returned or stored}}
// expected-note@+8 {{the store-compose is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define foo::key 'foo::key)
(export-cpp compose_return_continuation)
(define-fn compose_return_continuation ((I : 'int)) -> (!nbdl.unknown)
  (visit (match-fn (S) (return S))
         (store-compose foo::key (lift-store I) (lift-store I))))
(finalize-module)
}
#endif

#ifdef TEST_ASSIGN
// expected-note@+8 {{store-compose result cannot be returned or stored}}
// expected-note@+8 {{the store-compose is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define foo::key 'foo::key)
(export-cpp compose_assign)
(define-match-fn compose_assign (Dest I)
  (visit (lambda (S) (assign! Dest S))
         (store-compose foo::key I I)))
(finalize-module)
}
#endif

#ifdef TEST_STRUCT
// expected-note@+10 {{store-compose result cannot be returned or stored}}
// expected-note@+9 {{the store-compose is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define foo::key 'foo::key)
(export-cpp holder compose_struct)
(define-struct holder (S)
  (member: '.s !auto (init-args: S)))
(define-match-fn compose_struct (I Fn)
  (visit Fn (visit holder (store-compose foo::key I I))))
(finalize-module)
}
#endif

#ifdef TEST_MEMBER
// expected-note@+9 {{store-compose result cannot be returned or stored}}
// expected-note@+9 {{the store-compose is here}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define foo::key 'foo::key)
(export-cpp app)
(define-context app (I)
  (member: '.i 'int (init-args: I))
  (member: '.s !auto
    (init-args: (store-compose foo::key (lift-store I) (lift-store I)))))
(finalize-module)
}
#endif

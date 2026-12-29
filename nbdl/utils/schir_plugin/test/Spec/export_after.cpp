// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

// Export names after their definitions.

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

namespace {
namespace foo {

struct record {
  int* dest;
  void operator()(int V) const { *dest = V; }
};

#pragma schir_scheme
{
(import (nbdl spec))

; // Define a struct and use its type in every kind of definition.
; // CHECK-LABEL: "nbdl.define_struct"() <{cpp, sym_name = "::foo::point", sym_visibility = "private"}>
; // CHECK-NEXT: !nbdl.struct<@"::foo::point", cpp>, lvalue_ref>
(define-struct point ((X : 'int))
  (member: '.x 'int (init-args: X)))

; // CHECK-LABEL: nbdl.define_alias
; // CHECK-SAME: !nbdl.struct<@"::foo::point", cpp>
(define-alias point_alias point)

; // CHECK-LABEL: func.func private @"::foo::get_x"
; // CHECK-SAME: !nbdl.qual<!nbdl.struct<@"::foo::point", cpp>, lvalue_ref>
(define-fn get_x ((P : (& point)) (Fn : 'foo::record)) -> ()
  (visit pass_x (get (lift-store P) '.x) Fn)
  (return))

; // CHECK-LABEL: nbdl.define_match_fn @"::foo::pass_x.match_fn"
; // CHECK-LABEL: func.func private @"::foo::pass_x"
(define-match-fn pass_x (X Fn)
  (visit Fn X))

; // CHECK-LABEL: func.func private @"::foo::add_one"
(define-fn add_one ((X : (type "i32"))) -> ((type "i32"))
  (with-return K)
  (visit K X))

; // CHECK-LABEL: func.func private @not_exported
(define-fn not_exported () -> () (return))

(export-cpp point point_alias get_x pass_x)
}

#pragma schir_scheme
{
(export-c add_one)
(write-nbdl-module (finalize-module))
}

}  // namespace foo
}  // namespace

int main() {
  int Result = 0;
  foo::point P(42);
  foo::get_x(P, foo::record{&Result});
  SCHIR_ASSERT(Result == 42);
  foo::pass_x(5, foo::record{&Result});
  SCHIR_ASSERT(Result == 5);
  foo::point_alias A(foo::point(7));
  (void)A;
  SCHIR_ASSERT(foo::add_one(3) == 3);
}

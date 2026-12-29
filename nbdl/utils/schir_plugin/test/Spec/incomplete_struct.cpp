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

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <type_traits>

namespace {
namespace foo {

inline int add_one(int X) {
  return X + 1;
}

inline bool is_odd(int X) {
  return X % 2;
}

struct increment_t {
  void operator()(int& X) const { ++X; }
};
inline constexpr increment_t increment{};

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp complete_s
            holder_s
            outer_s
            choice_s
            holder_alias
            holder_v
            outer_v
            inited_s
            middle_s
            top_s
            inited_alias
            inited_variant_s
            inited_ref_s
            top_x)

; // Do not delay the definition of a complete struct.
; // CHECK-LABEL: sym_name = "::foo::complete_s"
; // CHECK-NOT: nbdl.delayed_def
; // CHECK-LABEL: sym_name = "::foo::holder_s"
(define-struct complete_s (X)
  (member: '.x 'int (init-args: X)))

; // Delay the definition of a struct with a member whose type is inferred.
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct holder_s (X)
  (member: '.x 'int (init-args: X))
  (member: '.v !auto
    (init-args: (extract (yield)
                  (visit yield (visit 'foo::add_one (construct 'int 3)))))))

; // Delay the definition of a struct with an incomplete struct member.
; // CHECK-LABEL: sym_name = "::foo::outer_s"
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct outer_s (X)
  (member: '.h holder_s (init-args: X)))

; // Infer a raw variant member.
; // CHECK-LABEL: sym_name = "::foo::choice_s"
; // CHECK: "nbdl.construct"()
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, f32>
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct choice_s ()
  (member: '.v !auto
    (init-args: (extract (yield)
                  (match-if (visit 'foo::is_odd
                                   (visit 'foo::add_one (construct 'int 0)))
                    (visit yield (construct 'int 1))
                    (visit yield 2.0))))))

; // Delay the definition of an alias of an incomplete struct.
; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: sym_name = "::foo::holder_alias"
; // CHECK-SAME: {nbdl.delayed_def}
(define-alias holder_alias holder_s)

; // Get a member of an incomplete struct without Clang.
; // CHECK-LABEL: func.func private @"::foo::holder_v"
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"int">>
(define-fn holder_v ((H : holder_s)) -> ((!cpp 'int))
  (match (get (lift-store H) '.v)
    (else => (lambda (V) (return V)))))

; // CHECK-LABEL: func.func private @"::foo::outer_v"
(define-fn outer_v ((O : outer_s)) -> ((!cpp 'int))
  (match (get (get (lift-store O) '.h) '.x)
    (else => (lambda (X) (return X)))))

; // Delay the definition of a struct with an init function.
; // CHECK-LABEL: sym_name = "::foo::inited_s"
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct inited_s (X)
  (member: '.x 'int (init-args: X)
           (init-store: (lambda (Self Ctx)
                          (visit 'foo::increment (mut! Self))))))

; // Delay the definition of each struct that holds a delayed one by value.
; // CHECK-LABEL: sym_name = "::foo::middle_s"
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct middle_s (X)
  (member: '.i inited_s (init-args: X)))
; // CHECK-LABEL: sym_name = "::foo::top_s"
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct top_s (X)
  (member: '.m middle_s (init-args: X)))

; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: sym_name = "::foo::inited_alias"
; // CHECK-SAME: {nbdl.delayed_def}
(define-alias inited_alias inited_s)

; // CHECK-LABEL: sym_name = "::foo::inited_variant_s"
; // CHECK: }) {nbdl.delayed_def} : () -> ()
(define-struct inited_variant_s ()
  (member: '.v (!variant-holder 'int inited_s) (init-args:)))

; // Do not delay the definition of a struct that holds a reference.
; // CHECK-LABEL: sym_name = "::foo::inited_ref_s"
; // CHECK-NOT: nbdl.delayed_def
; // CHECK-LABEL: func.func private @"::foo::top_x"
(define-struct inited_ref_s ((I : (& inited_s)))
  (member: '.i (& inited_s) (init-args: I)))

(define-fn top_x ((T : top_s)) -> ((!cpp 'int))
  (match (get (lift-store T) '.m '.i '.x)
    (else => (lambda (X) (return X)))))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  static_assert(std::is_same_v<decltype(foo::holder_s::v), int>);
  foo::holder_s H(1);
  SCHIR_ASSERT(H.x == 1);
  SCHIR_ASSERT(H.v == 4);
  SCHIR_ASSERT(foo::holder_v(H) == 4);

  foo::outer_s O(2);
  SCHIR_ASSERT(O.h.x == 2 && O.h.v == 4);
  SCHIR_ASSERT(foo::outer_v(O) == 2);

  foo::choice_s C;
  SCHIR_ASSERT(std::get<int>(C.v) == 1);

  static_assert(std::is_same_v<foo::holder_alias::value_type, foo::holder_s>);
  foo::holder_alias A{foo::holder_s(5)};
  SCHIR_ASSERT(A.nbdl_get_strong_alias_value().x == 5);

  foo::top_s T(6);
  SCHIR_ASSERT(T.m.i.x == 7);
  SCHIR_ASSERT(foo::top_x(T) == 7);

  foo::inited_alias IA{foo::inited_s(8)};
  SCHIR_ASSERT(IA.nbdl_get_strong_alias_value().x == 9);

  foo::inited_variant_s IV;
  (void)IV;

  foo::inited_ref_s IR(T.m.i);
  SCHIR_ASSERT(&IR.i == &T.m.i);
}

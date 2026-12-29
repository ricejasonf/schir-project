// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

//
// Copyright Jason Rice 2025
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>
#include <type_traits>

namespace {
namespace foo {

// A concrete callable type to receive results.
struct int_sink {
  int* dest;

  void operator()(int Value) const {
    *dest = Value;
  }
};

inline int twice(int X) {
  return X * 2;
}

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))

(define i32 (type "i32"))
(define f32 (type "f32"))

(export-cpp point
            marker
            marked_int
            doubled_int
            typed_int
            make_int
            make_point_y)

; // Define a struct where each key is a member name.
(define-struct point (X Y)
  (member: '.x 'int (init-args: X))
  (member: '.y 'int (init-args: Y))
  (member: '.name 'std::string (init-args: "point")))

; // Define a struct with a tag member.
(define-struct marker ())
(define-struct marked_int (X)
  (member: '.mark marker (init-args:))
  (member: '.x 'int (init-args: X)))

; // Define a struct with a member computed from a visit.
(define-struct doubled_int (X)
  (member: '.x 'int (init-args: X))
  (member: '.twice 'int (init-args: (visit 'foo::twice X))))

; // Infer a member type from a typed init param.
; // CHECK-LABEL: sym_name = "::foo::typed_int"
; // CHECK-NEXT: ^bb0(%arg0: !nbdl.qual<!nbdl.struct<@"::foo::typed_int", cpp>, lvalue_ref>, %arg1: !nbdl.cpp<"int">)
; // CHECK: "nbdl.construct"(%arg1)
; // CHECK-SAME: (!nbdl.cpp<"int">) -> !nbdl.cpp<"int">
(define-struct typed_int ((X : 'int))
  (member: '.x !auto (init-args: X)))

; // Construct an object.
; // CHECK-LABEL: func.func private @"::foo::make_int"
; // CHECK: [[INT:%[0-9]+]] = "nbdl.construct"({{%[0-9]+}})
; // CHECK-SAME: (i32) -> !nbdl.cpp<"int">
; // CHECK-NEXT: "nbdl.return"([[INT]])
(define-fn make_int () -> ((!cpp 'int))
  (return (construct 'int 5)))

; // Lift a constructed struct to a store to use it as the root of a path.
; // CHECK-LABEL: func.func private @"::foo::make_point_y"
; // CHECK: [[POINT:%[0-9]+]] = "nbdl.construct"
; // CHECK-SAME: -> !nbdl.struct<@"::foo::point", cpp>
; // CHECK-NEXT: [[STORE:%[0-9]+]] = "nbdl.lift_store"([[POINT]])
; // CHECK-SAME: -> !nbdl.store<!nbdl.struct<@"::foo::point", cpp>>
; // CHECK: "nbdl.get"([[STORE]],
(define-fn make_point_y ((Sink : 'foo::int_sink)) -> ()
  (visit Sink (get (lift-store (construct point 3 4)) '.y))
  (return))

; // Define structs that are not exported to C++.
(define-struct vec2_s (X Y)
  (member: '.x i32 (init-args: X))
  (member: '.y f32 (init-args: Y)))

(define-struct segment_s (A B)
  (member: '.a vec2_s (init-args: A 1.0))
  (member: '.b vec2_s (init-args: B 2.0)))

; // Resolve the member types of structs without C++.
; // CHECK-LABEL: "nbdl.define_struct"() <{sym_name = "segment_s", sym_visibility = "private"}>
; // CHECK-NEXT: ^bb0(%arg0: !nbdl.qual<!nbdl.struct<@segment_s>, lvalue_ref>,
; // CHECK: "nbdl.define_member"(%arg0) <{key = !nbdl.member_name<"a">}> ({
; // CHECK: [[A:%[0-9]+]] = "nbdl.construct"(%arg1, {{%[0-9]+}})
; // CHECK-SAME: -> !nbdl.struct<@vec2_s>
; // CHECK-NEXT: "nbdl.cont"([[A]])
; // CHECK-NEXT: }) : (!nbdl.qual<!nbdl.struct<@segment_s>, lvalue_ref>) -> ()
; // CHECK-NEXT: "nbdl.define_member"(%arg0) <{key = !nbdl.member_name<"b">}> ({
; // CHECK: [[B:%[0-9]+]] = "nbdl.construct"(%arg2, {{%[0-9]+}})
; // CHECK-NEXT: "nbdl.cont"([[B]])
; // CHECK-NEXT: }) : (!nbdl.qual<!nbdl.struct<@segment_s>, lvalue_ref>) -> ()
; // CHECK-NEXT: }) : () -> ()
; // CHECK-LABEL: func.func private @segment_b_y
; // CHECK: [[SEG:%[0-9]+]] = "nbdl.construct"(%arg0, %arg1)
; // CHECK-SAME: -> !nbdl.struct<@segment_s>
; // CHECK-NEXT: [[SEG_STORE:%[0-9]+]] = "nbdl.lift_store"([[SEG]])
; // CHECK: [[B:%[0-9]+]] = "nbdl.get"([[SEG_STORE]],
; // CHECK-SAME: -> !nbdl.store<!nbdl.struct<@vec2_s>>
; // CHECK: [[Y:%[0-9]+]] = "nbdl.get"([[B]],
; // CHECK-SAME: -> !nbdl.store<f32>
; // CHECK-NEXT: "nbdl.return"([[Y]])
(define-fn segment_b_y ((A : i32) (B : i32)) -> (f32)
  (match (get (lift-store (construct segment_s A B)) '.b '.y)
    (else => (lambda (Y) (return Y)))))

; // Infer a member type from a typed init param without C++.
; // CHECK-LABEL: "nbdl.define_struct"() <{sym_name = "typed_i32_s", sym_visibility = "private"}>
; // CHECK-NEXT: ^bb0(%arg0: !nbdl.qual<!nbdl.struct<@typed_i32_s>, lvalue_ref>, %arg1: i32)
; // CHECK: "nbdl.construct"(%arg1)
; // CHECK-SAME: (i32) -> i32
(define-struct typed_i32_s ((X : i32))
  (member: '.x !auto (init-args: X)))

; // CHECK-LABEL: func.func private @typed_i32_x
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<i32>
(define-fn typed_i32_x ((X : i32)) -> (i32)
  (match (get (lift-store (construct typed_i32_s X)) '.x)
    (else => (lambda (Y) (return Y)))))

; // Lower a struct with a tag member.
(define-struct marker_s ())
(define-struct marked_i32_s (X)
  (member: '.mark marker_s (init-args:))
  (member: '.x i32 (init-args: X)))

; // CHECK-LABEL: "nbdl.define_struct"() <{sym_name = "marked_i32_s", sym_visibility = "private"}>
; // CHECK: "nbdl.define_member"(%arg0) <{key = !nbdl.member_name<"mark">}> ({
; // CHECK-NEXT: [[MARK:%[0-9]+]] = "nbdl.construct"()
; // CHECK-SAME: -> !nbdl.struct<@marker_s>
; // CHECK-NEXT: "nbdl.cont"([[MARK]])
(define-fn marked_i32_x ((X : i32)) -> (i32)
  (match (get (lift-store (construct marked_i32_s X)) '.x)
    (else => (lambda (Y) (return Y)))))

; // CHECK-LABEL: func.func private @segment_a(%arg0: !nbdl.struct<@segment_s>)
; // CHECK-SAME: -> !nbdl.struct<@vec2_s>
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<!nbdl.struct<@vec2_s>>
(define-fn segment_a ((S : segment_s)) -> (vec2_s)
  (match (get (lift-store S) '.a)
    (else => (lambda (A) (return A)))))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  auto P = foo::point(1, 2);
  SCHIR_ASSERT(P.x == 1);
  SCHIR_ASSERT(P.y == 2);
  SCHIR_ASSERT(P.name == std::string("point"));

  auto M = foo::marked_int(7);
  SCHIR_ASSERT(M.x == 7);
  static_assert(std::is_same_v<decltype(M.mark), foo::marker>);

  auto D = foo::doubled_int(3);
  SCHIR_ASSERT(D.x == 3);
  SCHIR_ASSERT(D.twice == 6);

  auto T = foo::typed_int(8);
  static_assert(std::is_same_v<decltype(T.x), int>);
  static_assert(!std::is_constructible_v<foo::typed_int, std::string>);
  SCHIR_ASSERT(T.x == 8);

  SCHIR_ASSERT(foo::make_int() == 5);

  int Y = 0;
  foo::make_point_y(foo::int_sink{&Y});
  SCHIR_ASSERT(Y == 4);
}

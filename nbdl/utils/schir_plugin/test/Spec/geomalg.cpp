// RUN: clang++ -std=c++26 \
// RUN:   -I %schir_module_path \
// RUN:   -I %nbdl_module_path \
// RUN:   -I %geomalg_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: FileCheck --check-prefix=SPIRV %s < %t.out
// RUN: %t

// COM_RUNz: clang++ -std=c++26 \
// COM_RUNz:   -DTEST_INVALID_PARAMS=1 \
// COM_RUNz:   -I %schir_module_path \
// COM_RUNz:   -I %nbdl_module_path \
// COM_RUNz:   -I %geomalg_module_path \
// COM_RUNz:   -fplugin=SchirClang.so \
// COM_RUNz:   -fsyntax-only -Xclang -verify %s

// Copyright Jason Rice 2026

#include <geomalg/nbdl.hpp>
#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <type_traits>

namespace {
namespace foo {

#pragma schir_scheme
{
  (import (nbdl spec)
          (nbdl spec geomalg)
          (nbdl spec spirv)
          (geomalg base)
          (geomalg conformal)
          (geomalg motor))

  (export-c test_dot test_add normalize_rotate cancel_vec3)
  (export-shader test_dot test_add normalize_rotate motor_3d)
  (export-cpp test_test_dot test_test_call)

  ; // Functions with geomalg operations exported to C are lowered to LLVM
  ; // by the lowering pass registered by (nbdl spec geomalg).
  ; // CHECK-LABEL: func.func private @"::foo::test_dot"
  ; // CHECK-SAME: -> !geomalg.blade<0>
  ; // CHECK: "geomalg.dot"
  ; // CHECK: "nbdl.return"
  (define-fn test_dot ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (dot A B)))

  ; // CHECK-LABEL: func.func private @"::foo::test_add"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: "geomalg.expand"
  ; // CHECK: "nbdl.return"
  (define-fn test_add ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (sum A B)))

  ; // The math dialect ops (e.g. math.sqrt) of the lowered geomalg
  ; // operations are lowered to both LLVM and SPIRV.
  (define-fn normalize_rotate ((X : !vec2) (A : !vec2) (B : !vec2))
                              -> (!vec2)
    (return (convert (vprod X (normalize (gprod B A))) !vec2)))

  ; // A 3D motor is lowered to an array in SPIRV.
  (define-fn motor_3d ((N : !vec3) (D : !scalar)
                       (A : !vec3) (B : !vec3) (C : !vec3)) -> (!nbdl.unknown)
    (return (normalize (gprod (translator N D) (rotor A B C)))))

  ; // The trivector term of the reflection is
  ; // simplified away before the result type is inferred.
  ; // CHECK-LABEL: func.func private @test_reflect
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NOT: "geomalg.vprod"
  ; // CHECK: "nbdl.return"
  (define-fn test_reflect ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (vprod A B)))

  ; // CHECK-LABEL: @"::foo::test_test_dot"
  ; // CHECK: [[FN:%[0-9]+]] = "nbdl.func_name"() <{name = @"::foo::test_dot"}>
  ; // CHECK: "nbdl.visit"([[FN]],
  ; // CHECK-SAME: <{validCppCrossMap}>
  (define-match-fn test_test_dot (Store Fn)
    (match-params ((A : 'geomalg::vec3 (get Store '.a))
                   (B : 'geomalg::vec3 (get Store '.b)))
      (visit Fn (visit test_dot A B))))

  ; // Visit test_dot with MLIR typed results lowering to func.call.
  ; // The results of visit are not stores so they need no unwrap.
  ; // CHECK-LABEL: @"::foo::test_test_call"
  ; // CHECK: [[SUM1:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: <{validCppCrossMap}>
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: [[SUM2:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: <{validCppCrossMap}>
  ; // CHECK-NOT: "nbdl.unwrap"
  ; // CHECK: func.call @"::foo::test_dot"([[SUM1]], [[SUM2]])
  (define-match-fn test_test_call (Store Fn)
    (match-params ((A : 'geomalg::vec3 (get Store '.a))
                   (B : 'geomalg::vec3 (get Store '.b)))
      (visit test_dot (visit test_add A B) (visit test_add B A))))

  ; // CHECK-LABEL: @test_call_dot(
  ; // CHECK: ^bb0([[A:%arg[0-9]+]]: !nbdl.store<!geomalg.multivector<<1>, <2>, <4>>>):
  ; // CHECK: ^bb0([[B:%arg[0-9]+]]: !nbdl.store<!geomalg.multivector<<1>, <2>, <4>>>):
  ; // CHECK: [[UA:%[0-9]+]] = "nbdl.unwrap"([[A]])
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NEXT: [[UB:%[0-9]+]] = "nbdl.unwrap"([[B]])
  ; // CHECK-NEXT: func.call @"::foo::test_dot"([[UA]], [[UB]])
  ; // CHECK-NEXT: [[UNIT:%[0-9]+]] = "nbdl.unit"()
  ; // CHECK-NEXT: "nbdl.discard"([[UNIT]])
  (define-match-fn test_call_dot (A B Fn)
    (match-params ((X : !vec3 A)
                   (Y : !vec3 B))
      (visit test_dot X Y)))

  ; // The result types of functions defined with define-fn are inferred
  ; // by the geomalg-expand pass registered by (nbdl spec geomalg).
  ; // CHECK-LABEL: func.func private @add_vec3(
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: "geomalg.expand"
  ; // CHECK: "nbdl.return"
  ; // CHECK-SAME: (!geomalg.multivector<<1>, <2>, <4>>) -> ()
  (define-fn add_vec3 ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (sum A B)))

  ; // A !geomalg.unknown value may be returned as a placeholder.
  ; // CHECK-LABEL: func.func private @reflect_vec3(
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NOT: "geomalg.vprod"
  ; // CHECK: "nbdl.return"
  ; // CHECK-SAME: (!geomalg.multivector<<1>, <2>, <4>>) -> ()
  (define-fn reflect_vec3 ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (vprod A B)))

  ; // The result types of visits are inferred from the inferred
  ; // result types of the callees.
  ; // CHECK-LABEL: func.func private @dot_sums(
  ; // CHECK-SAME: -> !geomalg.blade<0>
  ; // CHECK: [[SUM1:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: [[SUM2:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: [[DOT:%[0-9]+]] = "nbdl.visit"({{%[0-9]+}}, [[SUM1]], [[SUM2]])
  ; // CHECK-SAME: -> !geomalg.blade<0>
  ; // CHECK-NEXT: "nbdl.return"([[DOT]])
  (define-fn dot_sums ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (visit test_dot (visit add_vec3 A B) (visit add_vec3 B A))))

  ; // An expr binds the results of visits for use with geomalg operations.
  ; // The operands are !nbdl.unknown until the visits are inferred.
  ; // CHECK-LABEL: func.func private @dot_sum_expr(
  ; // CHECK-SAME: -> !geomalg.blade<0>
  ; // CHECK: [[SUM:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NEXT: [[DOT:%[0-9]+]] = "geomalg.dot"([[SUM]], %arg1)
  ; // CHECK-SAME: (!geomalg.multivector<<1>, <2>, <4>>,
  ; // CHECK-SAME: !geomalg.multivector<<1>, <2>, <4>>) -> !geomalg.blade<0>
  ; // CHECK-NEXT: "nbdl.return"([[DOT]])
  (define-fn dot_sum_expr ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (visit (lambda (S) (dot S B))
                   (visit add_vec3 A B))))

  ; // The result type of a geomalg operation with a !nbdl.unknown
  ; // operand is inferred once the operand type is inferred.
  ; // CHECK-LABEL: func.func private @sum_sum_expr(
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK: [[SUM:%[0-9]+]] = "nbdl.visit"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NEXT: "geomalg.expand"([[SUM]])
  ; // CHECK: "nbdl.return"
  ; // CHECK-SAME: (!geomalg.multivector<<1>, <2>, <4>>) -> ()
  (define-fn sum_sum_expr ((A : !vec3) (B : !vec3)) -> (!nbdl.unknown)
    (return (visit (lambda (S) (sum S A))
                   (visit add_vec3 A B))))

  ; // A value narrowed by simplification is widened
  ; // to keep the explicit result type of the function.
  ; // CHECK-LABEL: func.func private @"::foo::cancel_vec3"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-COUNT-3: "geomalg.blade"() <{coefficient = 0.0
  ; // CHECK-NEXT: [[SUM:%[0-9]+]] = "geomalg.sum"
  ; // CHECK-SAME: -> !geomalg.multivector<<1>, <2>, <4>>
  ; // CHECK-NEXT: "nbdl.return"([[SUM]])
  (define-fn cancel_vec3 ((A : !vec3)) -> (!vec3)
    (return (sum A (negate A))))

  (write-spirv-module)
  (write-nbdl-module (finalize-module))

  ; // Functions with geomalg operations exported to a shader are lowered
  ; // to SPIRV alongside their export to C.
  ; // SPIRV-LABEL: module @nbdl_spec_spirv_module
  ; // SPIRV-NEXT: spirv.module Logical GLSL450
  ; // SPIRV: spirv.func @"::foo::test_dot"
  ; // SPIRV-SAME: (%arg0: vector<3xf32>, %arg1: vector<3xf32>) -> f32
  ; // SPIRV-COUNT-3: spirv.FMul
  ; // SPIRV: spirv.ReturnValue {{%[0-9]+}} : f32
  ; // SPIRV: spirv.func @"::foo::test_add"
  ; // SPIRV-SAME: (%arg0: vector<3xf32>, %arg1: vector<3xf32>) -> vector<3xf32>
  ; // SPIRV: spirv.ReturnValue {{%[0-9]+}} : vector<3xf32>
  ; // SPIRV: spirv.func @"::foo::normalize_rotate"
  ; // SPIRV: spirv.GL.Sqrt
  ; // SPIRV: spirv.ReturnValue {{%[0-9]+}} : vector<2xf32>
  ; // SPIRV: spirv.func @"::foo::motor_3d"
  ; // SPIRV-SAME: -> !spirv.array<8 x f32>
  ; // SPIRV: spirv.CompositeConstruct
  ; // SPIRV-SAME: -> !spirv.array<8 x f32>
  ; // SPIRV-NEXT: spirv.ReturnValue {{%[0-9]+}} : !spirv.array<8 x f32>
  ; // SPIRV-NOT: cancel_vec3
  ; // SPIRV-LABEL: module @_NBDL

#| ; // FIXME c++ preprocessor directives unavailable here
; // TODO Check incorrect type mapping.
#ifdef TEST_INVALID_PARAMS
  // expected-error@+4 {{invalid visit argument #2 or something}}
  (define-match-fn test_test_dot_fail (Store Fn)
    (match-params ((A : 'nbdl::vec_f32<3> (get Store '.a))
                   (B : 'nbdl::vec_f32<2> (get Store '.b)))
      (visit test_dot A B)))
#endif
|#

}
} // namespace foo
} // namespace

struct vec3_pair {
  geomalg::vec3 a;
  geomalg::vec3 b;
};

using geomalg::near;
using geomalg::scalar;
using geomalg::vec2;
using geomalg::vec3;

bool vec_equal(vec3 A, vec3 B) {
  return __builtin_reduce_and(A.value == B.value);
}

// The geomalg types keep the layout of their values (for the C adapters.)
static_assert(std::is_trivially_copyable_v<vec3>);
static_assert(std::is_trivially_default_constructible_v<vec3>);
static_assert(std::is_standard_layout_v<vec3>);
static_assert(std::is_trivially_copyable_v<scalar>);
static_assert(vec3{}.value.z == 0);

// A scalar converts implicitly from a float, but other blades and
// multivectors from their values do not.
static_assert(std::is_convertible_v<float, scalar>);
static_assert(!std::is_convertible_v<float, geomalg::e1>);
static_assert(!std::is_convertible_v<nbdl::vec_f32<3>, vec3>);
static_assert(vec3(nbdl::vec_f32<3>{1, 2, 3}).value.y == 2);

static_assert(near(vec2{1, 2}, vec2{1, 2.000001f}));
static_assert(!near(vec2{1, 2}, vec2{1, 2.0001f}));
static_assert(near(scalar{1}, 1.000001f));
static_assert(!near(scalar{1}, 1.0001f));

// The vector space operations.
static_assert(near(vec3{1, 2, 4} + 2 * vec3{0, 0, 1}, vec3{1, 2, 6}));
static_assert(near(vec3{1, 2, 4} - vec3{1, 1, 1} * 2, vec3{-1, 0, 2}));
static_assert(near(-vec3{1, 2, 4} / 2, vec3{-0.5, -1, -2}));

int main() {
  // Call the geomalg functions lowered to LLVM directly.
  SCHIR_ASSERT(foo::test_dot(vec3{3, 2, 4}, vec3{4, 2, 1}).value == 20);
  SCHIR_ASSERT(foo::test_dot(vec3{1, 0, 0}, vec3{0, 1, 0}).value == 0);
  SCHIR_ASSERT(foo::test_dot(vec3{-1, 2, 0.5}, vec3{2, 3, 4}).value == 6);
  SCHIR_ASSERT(vec_equal(foo::test_add(vec3{3, 2, 4}, vec3{4, 2, 1}),
                         vec3{7, 4, 5}));
  SCHIR_ASSERT(vec_equal(foo::test_add(vec3{1, 0, 0}, vec3{0, 1, 0}),
                         vec3{1, 1, 0}));
  SCHIR_ASSERT(vec_equal(foo::test_add(vec3{-1, 2, 0.5}, vec3{1, -2, -0.5}),
                         vec3{0, 0, 0}));

  // NaN coefficients are never near.
  float NaN = __builtin_nanf("");
  SCHIR_ASSERT(!near(vec2{1, NaN}, vec2{1, NaN}));
  SCHIR_ASSERT(!near(scalar{NaN}, NaN));

  // Rotate by twice the angle from A to B.
  SCHIR_ASSERT(near(foo::normalize_rotate(vec2{3, 2}, vec2{2, 0}, vec2{1, 1}),
                    vec2{-2, 3}));

  SCHIR_ASSERT(vec_equal(foo::cancel_vec3(vec3{3, 2, 4}), vec3{0, 0, 0}));

  vec3_pair Store{vec3{3, 2, 4}, vec3{4, 2, 1}};

  float Result = 0;
  foo::test_test_dot(Store, [&](scalar S) { Result = S.value; });
  SCHIR_ASSERT(Result == 20);

  // The result is discarded.
  foo::test_test_call(Store, [](auto&&) { });
}

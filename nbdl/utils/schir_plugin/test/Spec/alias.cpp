// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: FileCheck %s --check-prefix=LOWER < %t.out
// RUN: %t

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <type_traits>
#include <variant>

namespace {
namespace foo {

// A concrete callable type to receive results.
struct int_sink {
  int* dest;

  void operator()(int Value) const {
    *dest = Value;
  }
};

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))

(define i32 (type "i32"))
(define f32 (type "f32"))

(export-cpp weight
            message
            number
            point
            named_point
            same_weight
            same_message
            number_kind
            meters
            feet
            length
            length_kind)
(export-c-internal make_span span_tag)
(export-c run_span)

; // Alias a C++ type, a variant_holder, a std::variant and a struct.
; // CHECK: "nbdl.define_alias"() <{aliased_type = !nbdl.cpp<"int">
; // CHECK-SAME: cpp, sym_name = "::foo::weight", sym_visibility = "private"}>
(define-alias weight 'int)
; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: <{aliased_type = !nbdl.variant_holder<!nbdl.cpp<"std::monostate">, !nbdl.cpp<"int">>
; // CHECK-SAME: cpp, sym_name = "::foo::message", sym_visibility = "private"}>
(define-alias message (!variant-holder 'std::monostate 'int))
(define-alias number "std::variant<int, float>")

(define-struct point (X Y)
  (member: '.x 'int (init-args: X))
  (member: '.y 'int (init-args: Y)))
(define-alias named_point point)

; // Give the alias itself to a unit match on an alias of a C++ type
; // or a variant_holder.
; // CHECK-LABEL: func.func private @"::foo::same_weight"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn same_weight ((W : weight)) -> (weight)
  (match (lift-store W)
    (weight => (lambda (X) (return X)))))

; // CHECK-LABEL: func.func private @"::foo::same_message"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn same_message ((M : message)) -> (message)
  (match (lift-store M)
    (message => (lambda (X) (return X)))))

; // Leave a unit match on an alias of a type with a unit match to C++.
; // CHECK-LABEL: func.func private @"::foo::number_kind"
; // CHECK: "nbdl.match"
(define-fn number_kind ((N : number) (Sink : 'foo::int_sink)) -> ()
  (match (lift-store N)
    ('int => (lambda (X) (visit Sink 1)))
    ('float => (lambda (X) (visit Sink 2))))
  (return))

; // Select an alternative by alias in a variant of two aliases of one type.
(define-alias meters 'int)
(define-alias feet 'int)
(define-alias length "std::variant<foo::meters, foo::feet>")

; // CHECK-LABEL: func.func private @"::foo::length_kind"
; // CHECK: "nbdl.match"
; // CHECK-NEXT: ^bb0(%{{.*}}: !nbdl.store<!nbdl.struct<@"::foo::meters", cpp>>):
; // CHECK: ^bb0(%{{.*}}: !nbdl.store<!nbdl.struct<@"::foo::feet", cpp>>):
(define-fn length_kind ((L : length) (Sink : 'foo::int_sink)) -> ()
  (match (lift-store L)
    (meters => (lambda (X) (visit Sink 1)))
    (feet => (lambda (X) (visit Sink 2))))
  (return))

; // Lower an alias of a struct to the struct.
(define-struct seg_s (A B)
  (member: '.a f32 (init-args: A))
  (member: '.b f32 (init-args: B)))
(define-alias span_s seg_s)

; // LOWER-LABEL: func.func private @"::foo::make_span"
; // LOWER-SAME: -> !nbdl.tuple<f32, f32>
; // LOWER: "nbdl.tuple_pack"(%arg0, %arg1)
(define-fn make_span ((A : f32) (B : f32)) -> (span_s)
  (return (construct span_s A B)))

; // Lower a unit match on an alias of a struct to the identity.
; // LOWER-LABEL: func.func private @"::foo::span_tag"
; // LOWER-SAME: (%arg0: !nbdl.tuple<f32, f32>, %arg1: i32) -> i32
; // LOWER-NEXT: return %arg1 : i32
; // Erase the alias definitions from the lowered module.
; // LOWER-NOT: "nbdl.define_alias"
; // LOWER: module @_NBDL
(define-fn span_tag ((S : span_s) (K : i32)) -> (i32)
  (match (lift-store S)
    (span_s => (lambda (X) (return K)))))

; // Pass an alias between lowered functions in a program that is run.
(define-fn run_span ((A : f32) (B : f32) (K : i32)) -> (i32)
  (return (visit span_tag (visit make_span A B) K)))

(write-lower-module)
(write-nbdl-module (finalize-module))
} // schir_scheme
} // namespace foo
} // namespace

static_assert(!std::is_same_v<foo::weight, int>);
static_assert(std::is_same_v<foo::weight::value_type, int>);
static_assert(std::is_same_v<foo::message::value_type,
                             nbdl::variant_holder<std::monostate, int>>);

int main() {
  static_assert(std::is_same_v<foo::named_point::value_type, foo::point>);
  SCHIR_ASSERT(foo::same_weight(foo::weight(3))
                 .nbdl_get_strong_alias_value() == 3);
  static_assert(std::is_same_v<
    decltype(foo::same_message(foo::message(4))), foo::message>);
  int Kind = 0;
  foo::number_kind(foo::number(1), foo::int_sink{&Kind});
  SCHIR_ASSERT(Kind == 1);
  foo::number_kind(foo::number(1.0f), foo::int_sink{&Kind});
  SCHIR_ASSERT(Kind == 2);
  foo::length_kind(foo::length(foo::meters(3)), foo::int_sink{&Kind});
  SCHIR_ASSERT(Kind == 1);
  foo::length_kind(foo::length(foo::feet(3)), foo::int_sink{&Kind});
  SCHIR_ASSERT(Kind == 2);
  SCHIR_ASSERT(foo::run_span(1.0f, 2.0f, 7) == 7);
}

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
            number_kind)
(export-c-internal make_span)

; // Alias a C++ type, a variant_holder, a std::variant and a struct.
; // CHECK: "nbdl.define_alias"() <{aliased_type = !nbdl.cpp<"int">
; // CHECK-SAME: cpp, sym_name = "::foo::weight"}>
(define-alias weight 'int)
; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: <{aliased_type = !nbdl.variant<!nbdl.cpp<"std::monostate">, !nbdl.cpp<"int">>
; // CHECK-SAME: cpp, sym_name = "::foo::message"}>
(define-alias message (!variant 'std::monostate 'int))
(define-alias number "std::variant<int, float>")

(define-struct point (X Y)
  (member: '.x 'int (init-args: X))
  (member: '.y 'int (init-args: Y)))
(define-alias named_point point)

; // Give the alias itself to a unit match on an alias of a C++ type
; // or a variant_holder.
; // CHECK-LABEL: func.func @"::foo::same_weight"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn same_weight ((W : weight)) -> (weight)
  (match (lift-store W)
    (weight => (lambda (X) (return X)))))

; // CHECK-LABEL: func.func @"::foo::same_message"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn same_message ((M : message)) -> (message)
  (match (lift-store M)
    (message => (lambda (X) (return X)))))

; // Leave a unit match on an alias of a type with a unit match to C++.
; // CHECK-LABEL: func.func @"::foo::number_kind"
; // CHECK: "nbdl.match"
(define-fn number_kind ((N : number) (Sink : 'foo::int_sink)) -> ()
  (match (lift-store N)
    ('int => (lambda (X) (visit Sink 1)))
    ('float => (lambda (X) (visit Sink 2))))
  (return))

; // Lower an alias of a struct to the struct.
(define-struct seg_s (A B)
  (member: '.a f32 (init-args: A))
  (member: '.b f32 (init-args: B)))
(define-alias span_s seg_s)

; // LOWER-LABEL: func.func @"::foo::make_span"
; // LOWER-SAME: -> !nbdl.tuple<f32, f32>
; // LOWER: "nbdl.tuple_pack"(%arg0, %arg1)
; // Erase the alias definitions from the lowered module.
; // LOWER-NOT: "nbdl.define_alias"
; // LOWER: module @nbdl_spec_module_cpp
(define-fn make_span ((A : f32) (B : f32)) -> (span_s)
  (return (construct span_s A B)))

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
}

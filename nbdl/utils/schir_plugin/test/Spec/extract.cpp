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
#include <variant>

namespace {
namespace foo {

// Record the kind of the value received.
struct kind_sink {
  int* dest;

  void operator()(int) const { *dest = 1; }
  void operator()(float) const { *dest = 2; }
  void operator()(double) const { *dest = 3; }
};

using nested_t = std::variant<std::variant<int, float>, double>;
using raw_two_t = nbdl::raw_variant<int, float>;
using raw_nested_t = nbdl::raw_variant<int, nbdl::raw_variant<float, double>>;
using raw_overlap_t = nbdl::raw_variant<int, nbdl::raw_variant<int, float>>;

// Hold a nested std::variant as a member.
struct nested_holder {
  nested_t v;
};

inline bool positive(int N) { return N > 0; }
inline int dec(int N) { return N - 1; }

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) let)
        (only (schir mlir) type))

(define i32 (type "i32"))

(export-cpp extract_one
            extract_two
            extract_inlined
            extract_recursive
            extract_nested
            extract_nested_variant
            extract_nested_block
            extract_flattened
            extract_store_alts
            match_two
            match_flattened
            match_flattened_else
            match_cpp_variant
            match_cpp_variant_member
            extract_cpp_variant
            extract_raw_variant
            match_raw_nested
            match_raw_overlap)

; // Extract a value of a single type.
; // CHECK-LABEL: func.func private @"::foo::extract_one"
; // CHECK-SAME: -> !nbdl.cpp<"int">
; // CHECK: "nbdl.construct"() : () -> !nbdl.cpp<"int">
; // CHECK: "nbdl.scope"
; // CHECK: "nbdl.lift_store"(%arg0)
; // CHECK: "nbdl.assign"
(define-fn extract_one ((X : 'int)) -> (!nbdl.unknown)
  (return (extract (yield) (visit yield X))))

; // Extract a value of one of two types.
; // CHECK-LABEL: func.func private @"::foo::extract_two"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
; // CHECK: "nbdl.construct"()
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn extract_two ((B : 'bool) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (extract (yield)
            (match-if B (visit yield I) (visit yield F)))))

; // Match the extracted value by its type.
; // CHECK-LABEL: func.func private @"::foo::match_two"
; // CHECK: "nbdl.lift_store"(%{{[0-9]+}}) : (!nbdl.raw_variant<
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn match_two ((Sink : 'foo::kind_sink) (B : 'int) (I : 'int)
                      (F : 'float)) -> ()
  (match (lift-store (extract (yield)
                       (match-if B (visit yield I) (visit yield F))))
    ('int => (lambda (V) (visit Sink V)))
    ('float => (lambda (V) (visit Sink V))))
  (return))

; // Pass the callback to a match-fn and a closure that are inlined.
; // CHECK-LABEL: func.func private @"::foo::extract_inlined"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-match-fn yield_arg (K X)
  (visit K X))

(define-fn extract_inlined ((B : 'int) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (extract (yield)
            (match-if B
              (visit yield_arg yield I)
              (visit (match-fn (V) (visit yield V)) F)))))

; // Pass the callback unchanged through a recursive match-fn.
; // CHECK-LABEL: func.func private @"::foo::extract_recursive"
; // CHECK-SAME: -> !nbdl.cpp<"int">
; // CHECK: "nbdl.loop"
; // CHECK: "nbdl.continue"
; // CHECK: "nbdl.assign"
(define-match-fn count_down (K N)
  (match-if (visit 'foo::positive N)
    (visit count_down K (visit 'foo::dec N))
    (visit K N)))

(define-fn extract_recursive ((I : 'int)) -> (!nbdl.unknown)
  (return (extract (yield) (visit count_down yield I))))

; // Inline a nested extract into the outer one.
; // CHECK-LABEL: func.func private @"::foo::extract_nested"
; // CHECK-SAME: -> !nbdl.cpp<"int">
; // CHECK: %[[OUTER:[0-9]+]] = "nbdl.construct"() : () -> !nbdl.cpp<"int">
; // CHECK-NOT: "nbdl.construct"
; // CHECK: %[[LIFTED:[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK: "nbdl.assign"(%[[OUTER]], %[[LIFTED]])
; // CHECK-NOT: "nbdl.construct"
; // CHECK: "nbdl.return"(%[[OUTER]])
(define-fn extract_nested ((I : 'int)) -> (!nbdl.unknown)
  (return (extract (outer)
            (visit outer (extract (inner) (visit inner I))))))

; // Extract the variant of a nested extract.
; // CHECK-LABEL: func.func private @"::foo::extract_nested_variant"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
; // CHECK: "nbdl.construct"
; // CHECK-NOT: "nbdl.construct"
; // CHECK: "nbdl.return"
(define-fn extract_nested_variant ((B : 'int) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (extract (outer)
            (visit outer (extract (inner)
                           (match-if B (visit inner I) (visit inner F)))))))

; // Flatten the variant of a nested extract into the alternatives.
; // CHECK-LABEL: func.func private @"::foo::extract_flattened"
; // CHECK-SAME: -> !nbdl.raw_variant<
; // CHECK-SAME: !nbdl.cpp<"int">, !nbdl.cpp<"float">, !nbdl.cpp<"double">>
; // CHECK: "nbdl.construct"
; // CHECK-NOT: "nbdl.construct"
; // CHECK: "nbdl.return"
(define-fn extract_flattened ((B : 'int) (C : 'int) (I : 'int)
                                       (F : 'float) (D : 'double))
    -> (!nbdl.unknown)
  (return (extract (outer)
            (match-if B
              (visit outer (extract (inner)
                             (match-if C (visit inner I) (visit inner F))))
              (visit outer D)))))

; // Flatten a store with several alternatives into the alternatives.
; // CHECK-LABEL: func.func private @"::foo::extract_store_alts"
; // CHECK-SAME: -> !nbdl.raw_variant<
; // CHECK-SAME: !nbdl.cpp<"int">, !nbdl.cpp<"float">, !nbdl.cpp<"double">>
; // CHECK: "nbdl.construct"
; // CHECK-NOT: "nbdl.construct"
; // CHECK: "nbdl.return"
(define-fn extract_store_alts ((B : 'int) (C : 'int) (I : 'int)
                               (F : 'float) (D : 'double))
    -> (!nbdl.unknown)
  (return (extract (outer)
            (match-if B
              (visit outer
                     (lift-store
                       (extract (inner)
                         (match-if C (visit inner I) (visit inner F)))))
              (visit outer D)))))

; // Match the flattened variant by its type.
; // CHECK-LABEL: func.func private @"::foo::match_flattened"
; // CHECK: -> !nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">,
; // CHECK-SAME: !nbdl.cpp<"double">>
(define-fn match_flattened ((Sink : 'foo::kind_sink) (B : 'int)
                                     (C : 'int) (I : 'int) (F : 'float)
                                     (D : 'double)) -> ()
  (match (lift-store
           (extract (outer)
             (match-if B
               (visit outer (extract (inner)
                              (match-if C (visit inner I) (visit inner F))))
               (visit outer D))))
    ('int => (lambda (V) (visit Sink V)))
    ('float => (lambda (V) (visit Sink V)))
    ('double => (lambda (V) (visit Sink V))))
  (return))

; // Match the flattened variant with one overload.
; // CHECK-LABEL: func.func private @"::foo::match_flattened_else"
; // CHECK: -> !nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">,
; // CHECK-SAME: !nbdl.cpp<"double">>
(define-fn match_flattened_else ((Sink : 'foo::kind_sink) (B : 'int)
                                          (C : 'int) (I : 'int) (F : 'float)
                                          (D : 'double)) -> ()
  (match (lift-store
           (extract (outer)
             (match-if B
               (visit outer (extract (inner)
                              (match-if C (visit inner I) (visit inner F))))
               (visit outer D))))
    (else => (lambda (V) (visit Sink V))))
  (return))

; // Lift a nested std::variant to a store of the variant itself.
; // CHECK-LABEL: func.func private @"::foo::match_cpp_variant"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"std::variant<std::variant<int,
; // CHECK-SAME: float>, double>">>
(define-fn match_cpp_variant ((Sink : 'foo::kind_sink) (V : 'foo::nested_t))
    -> ()
  (match (lift-store V)
    ('int => (lambda (X) (visit Sink X)))
    ('float => (lambda (X) (visit Sink X)))
    ('double => (lambda (X) (visit Sink X))))
  (return))

; // Get a nested std::variant member as a store of the variant itself.
; // CHECK-LABEL: func.func private @"::foo::match_cpp_variant_member"
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"std::variant<std::variant<int,
; // CHECK-SAME: float>, double>">>
(define-fn match_cpp_variant_member ((Sink : 'foo::kind_sink)
                                     (H : 'foo::nested_holder)) -> ()
  (match (get (lift-store H) '.v)
    (else => (lambda (X) (visit Sink X))))
  (return))

; // Extract a nested std::variant as an alternative with another type.
; // CHECK-LABEL: func.func private @"::foo::extract_cpp_variant"
; // CHECK-SAME: -> !nbdl.raw_variant<
; // CHECK-SAME: !nbdl.cpp<"std::variant<std::variant<int, float>, double>">,
; // CHECK-SAME: !nbdl.cpp<"char">>
(define-fn extract_cpp_variant ((B : 'int) (V : 'foo::nested_t) (C : 'char))
    -> (!nbdl.unknown)
  (return (extract (yield)
            (match-if B (visit yield V) (visit yield C)))))

; // Extract the flat alternatives of a C++ raw variant with another type.
; // CHECK-LABEL: func.func private @"::foo::extract_raw_variant"
; // CHECK-SAME: -> !nbdl.raw_variant<
; // CHECK-SAME: !nbdl.cpp<"int">, !nbdl.cpp<"float">, !nbdl.cpp<"char">>
(define-fn extract_raw_variant ((B : 'int) (V : 'foo::raw_two_t) (C : 'char))
    -> (!nbdl.unknown)
  (return (extract (yield)
            (match-if B (visit yield V) (visit yield C)))))

; // Lift a nested C++ raw variant to a store of the flat alternatives.
; // CHECK-LABEL: func.func private @"::foo::match_raw_nested"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">,
; // CHECK-SAME: !nbdl.cpp<"double">>
(define-fn match_raw_nested ((Sink : 'foo::kind_sink)
                             (V : 'foo::raw_nested_t)) -> ()
  (match (lift-store V)
    (else => (lambda (X) (visit Sink X))))
  (return))

; // Lift a nested C++ raw variant with a repeated type to the distinct types.
; // CHECK-LABEL: func.func private @"::foo::match_raw_overlap"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn match_raw_overlap ((Sink : 'foo::kind_sink)
                              (V : 'foo::raw_overlap_t)) -> ()
  (match (lift-store V)
    (else => (lambda (X) (visit Sink X))))
  (return))

; // Inline a nested extract whose visit is in a nested block.
; // CHECK-LABEL: func.func private @"::foo::extract_nested_block"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"double">>
; // CHECK: "nbdl.construct"
; // CHECK-NOT: "nbdl.construct"
; // CHECK: "nbdl.return"
(define-fn extract_nested_block ((B : 'int) (I : 'int) (D : 'double))
    -> (!nbdl.unknown)
  (return (extract (outer)
            (let ((X (extract (inner) (visit inner I))))
              (match-if B (visit outer X) (visit outer D))))))

; // Define a struct member whose type is inferred from an extract.
; // CHECK-LABEL: "nbdl.define_struct"() <{sym_name = "holder_s", sym_visibility = "private"}>
; // CHECK: "nbdl.construct"() : () -> i32
; // CHECK: "nbdl.assign"
; // CHECK-LABEL: func.func private @holder_v
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<i32>
(define-struct holder_s ()
  (member: '.v !auto (init-args: (extract (yield) (visit yield 5)))))

(define-fn holder_v () -> (i32)
  (match (get (lift-store (construct holder_s)) '.v)
    (else => (lambda (V) (return V)))))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  SCHIR_ASSERT(foo::extract_one(3) == 3);

  std::variant<int, float> Two = foo::extract_two(true, 1, 2.0f);
  SCHIR_ASSERT(std::get<int>(Two) == 1);
  Two = foo::extract_two(false, 1, 2.0f);
  SCHIR_ASSERT(std::get<float>(Two) == 2.0f);

  Two = foo::extract_inlined(true, 1, 2.0f);
  SCHIR_ASSERT(std::get<int>(Two) == 1);
  Two = foo::extract_inlined(false, 1, 2.0f);
  SCHIR_ASSERT(std::get<float>(Two) == 2.0f);

  SCHIR_ASSERT(foo::extract_recursive(3) == 0);

  SCHIR_ASSERT(foo::extract_nested(4) == 4);

  std::variant<int, double> Nested = foo::extract_nested_block(true, 1, 2.0);
  SCHIR_ASSERT(std::get<int>(Nested) == 1);
  Nested = foo::extract_nested_block(false, 1, 2.0);
  SCHIR_ASSERT(std::get<double>(Nested) == 2.0);

  std::variant<foo::nested_t, char> NestedOrChar = foo::extract_cpp_variant(
      true, foo::nested_t(3.0), 'c');
  SCHIR_ASSERT(std::get<double>(std::get<foo::nested_t>(NestedOrChar)) == 3.0);
  NestedOrChar = foo::extract_cpp_variant(false, foo::nested_t(3.0), 'c');
  SCHIR_ASSERT(std::get<char>(NestedOrChar) == 'c');

  std::variant<int, float, char> Flat = foo::extract_raw_variant(
      true, foo::raw_two_t(2.0f), 'c');
  SCHIR_ASSERT(std::get<float>(Flat) == 2.0f);
  Flat = foo::extract_raw_variant(false, foo::raw_two_t(2.0f), 'c');
  SCHIR_ASSERT(std::get<char>(Flat) == 'c');

  int RawKind = 0;
  foo::match_raw_nested(foo::kind_sink{&RawKind}, foo::raw_nested_t(1));
  SCHIR_ASSERT(RawKind == 1);
  foo::match_raw_nested(foo::kind_sink{&RawKind},
      foo::raw_nested_t(nbdl::raw_variant<float, double>(3.0)));
  SCHIR_ASSERT(RawKind == 3);
  foo::match_raw_overlap(foo::kind_sink{&RawKind},
      foo::raw_overlap_t(nbdl::raw_variant<int, float>(2.0f)));
  SCHIR_ASSERT(RawKind == 2);
  foo::match_raw_overlap(foo::kind_sink{&RawKind},
      foo::raw_overlap_t(nbdl::raw_variant<int, float>(4)));
  SCHIR_ASSERT(RawKind == 1);

  Two = foo::extract_nested_variant(true, 1, 2.0f);
  SCHIR_ASSERT(std::get<int>(Two) == 1);
  Two = foo::extract_nested_variant(false, 1, 2.0f);
  SCHIR_ASSERT(std::get<float>(Two) == 2.0f);

  std::variant<int, float, double> Three =
      foo::extract_flattened(true, true, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<int>(Three) == 1);
  Three = foo::extract_flattened(true, false, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<float>(Three) == 2.0f);
  Three = foo::extract_flattened(false, true, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<double>(Three) == 3.0);

  Three = foo::extract_store_alts(true, true, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<int>(Three) == 1);
  Three = foo::extract_store_alts(true, false, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<float>(Three) == 2.0f);
  Three = foo::extract_store_alts(false, true, 1, 2.0f, 3.0);
  SCHIR_ASSERT(std::get<double>(Three) == 3.0);

  int Kind = 0;
  foo::match_two(foo::kind_sink{&Kind}, true, 1, 2.0f);
  SCHIR_ASSERT(Kind == 1);
  foo::match_two(foo::kind_sink{&Kind}, false, 1, 2.0f);
  SCHIR_ASSERT(Kind == 2);

  foo::match_flattened(foo::kind_sink{&Kind}, true, true, 1, 2.0f,
                                3.0);
  SCHIR_ASSERT(Kind == 1);
  foo::match_flattened(foo::kind_sink{&Kind}, true, false, 1, 2.0f,
                                3.0);
  SCHIR_ASSERT(Kind == 2);
  foo::match_flattened(foo::kind_sink{&Kind}, false, true, 1, 2.0f,
                                3.0);
  SCHIR_ASSERT(Kind == 3);

  foo::match_cpp_variant(foo::kind_sink{&Kind}, foo::nested_t(2.0));
  SCHIR_ASSERT(Kind == 3);
  foo::match_cpp_variant(foo::kind_sink{&Kind},
                         foo::nested_t(std::variant<int, float>(1)));
  SCHIR_ASSERT(Kind == 1);
  foo::match_cpp_variant(foo::kind_sink{&Kind},
                         foo::nested_t(std::variant<int, float>(2.0f)));
  SCHIR_ASSERT(Kind == 2);

  foo::match_cpp_variant_member(foo::kind_sink{&Kind},
      foo::nested_holder{std::variant<int, float>(2.0f)});
  SCHIR_ASSERT(Kind == 2);
  foo::match_cpp_variant_member(foo::kind_sink{&Kind},
                                foo::nested_holder{3.0});
  SCHIR_ASSERT(Kind == 3);

  foo::match_flattened_else(foo::kind_sink{&Kind}, true, true, 1,
                                     2.0f, 3.0);
  SCHIR_ASSERT(Kind == 1);
  foo::match_flattened_else(foo::kind_sink{&Kind}, true, false, 1,
                                     2.0f, 3.0);
  SCHIR_ASSERT(Kind == 2);
  foo::match_flattened_else(foo::kind_sink{&Kind}, false, true, 1,
                                     2.0f, 3.0);
  SCHIR_ASSERT(Kind == 3);
}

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
};

inline bool positive(int N) { return N > 0; }
inline int dec(int N) { return N - 1; }

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))

(define i32 (type "i32"))

(export-cpp extract_one
            extract_two
            extract_inlined
            extract_recursive
            match_two)

; // Extract a value of a single type.
; // CHECK-LABEL: func.func @"::foo::extract_one"
; // CHECK-SAME: -> !nbdl.cpp<"int">
; // CHECK: "nbdl.extract"() ({
; // CHECK: }) : () -> !nbdl.cpp<"int">
(define-fn extract_one ((X : 'int)) -> (!nbdl.unknown)
  (return (extract (yield) (visit yield X))))

; // Extract a value of one of two types.
; // CHECK-LABEL: func.func @"::foo::extract_two"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
; // CHECK: "nbdl.extract"() ({
; // CHECK: }) : () -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn extract_two ((B : 'int) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (extract (yield)
            (match-if B (visit yield I) (visit yield F)))))

; // Match the extracted value by its type.
; // CHECK-LABEL: func.func @"::foo::match_two"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<
(define-fn match_two ((Sink : 'foo::kind_sink) (B : 'int) (I : 'int)
                      (F : 'float)) -> ()
  (match (lift-store (extract (yield)
                       (match-if B (visit yield I) (visit yield F))))
    ('int => (lambda (V) (visit Sink V)))
    ('float => (lambda (V) (visit Sink V))))
  (return))

; // Pass the callback to a match-fn and a closure that are inlined.
; // CHECK-LABEL: func.func @"::foo::extract_inlined"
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
; // CHECK-LABEL: func.func @"::foo::extract_recursive"
; // CHECK-SAME: -> !nbdl.cpp<"int">
; // CHECK: "nbdl.loop"
; // CHECK: "nbdl.continue"
; // CHECK: }) : () -> !nbdl.cpp<"int">
(define-match-fn count_down (K N)
  (match-if (visit 'foo::positive N)
    (visit count_down K (visit 'foo::dec N))
    (visit K N)))

(define-fn extract_recursive ((I : 'int)) -> (!nbdl.unknown)
  (return (extract (yield) (visit count_down yield I))))

; // Extract the empty type when the callback is never visited.
; // CHECK-LABEL: func.func @extract_none
; // CHECK-SAME: -> !nbdl.empty
; // CHECK: "nbdl.extract"() ({
; // CHECK: }) : () -> !nbdl.empty
(define-fn extract_none ((Sink : 'foo::kind_sink)) -> (!nbdl.unknown)
  (return (extract (yield) (visit Sink 1))))

; // Define a struct member whose type is inferred from an extract.
; // CHECK-LABEL: "nbdl.define_struct"() <{sym_name = "holder_s"}>
; // CHECK: "nbdl.extract"() ({
; // CHECK: }) : () -> i32
; // CHECK-LABEL: func.func @holder_v
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<i32>
(define-struct holder_s ()
  (member: '.v (value: (extract (yield) (visit yield 5)))))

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

  int Kind = 0;
  foo::match_two(foo::kind_sink{&Kind}, true, 1, 2.0f);
  SCHIR_ASSERT(Kind == 1);
  foo::match_two(foo::kind_sink{&Kind}, false, 1, 2.0f);
  SCHIR_ASSERT(Kind == 2);
}

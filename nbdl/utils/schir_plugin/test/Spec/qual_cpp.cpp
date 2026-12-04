// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <concepts>

namespace {
namespace foo {

struct counter {
  int value = 0;
};

void bump(counter& C) {
  ++C.value;
}

int read(counter const& C) {
  return C.value;
}

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp increment increment_twice get_count get_count_plus_one
            get_value increment_copy observe observe_copy observe_twice
            tally increment_tally observe_tally read_tally tally_count)

; // Keep the cvref qualifiers of a !cpp parameter type.
; // CHECK-LABEL: func.func @"::foo::increment"
; // CHECK-SAME: (%arg0: !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>)
; // CHECK: "nbdl.visit"({{%[0-9]+}}, %arg0)
(define-fn increment ((C : (!cpp "foo::counter&"))) -> ()
  (visit 'foo::bump (mut! C))
  (return))

; // Call a function with a reference parameter from a function.
; // CHECK-LABEL: func.call @"::foo::increment"
; // CHECK-SAME: (!nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>)
(define-fn increment_twice ((C : (!cpp "foo::counter&"))) -> ()
  (visit increment (mut! C))
  (visit increment (mut! C))
  (return))

; // Return a !cpp result type as written.
; // CHECK-LABEL: func.func @"::foo::get_count"
; // CHECK-SAME: (%arg0: !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const, lvalue_ref>)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"int">>
(define-fn get_count ((C : (!cpp "foo::counter const&"))) -> ((!cpp 'int))
  (return (visit 'foo::read C)))

; // Visit a function with a !cpp result type to get its unqualified type.
; // CHECK-LABEL: func.func @"::foo::get_count_plus_one"
; // CHECK: "nbdl.visit"
; // CHECK-SAME: -> !nbdl.cpp<"int">
(define-fn get_count_plus_one ((C : (!cpp "foo::counter const&")))
  -> ('int)
  (return (visit '|std::plus<int>{}| (visit get_count C) 1)))

; // Lift a !cpp parameter to a store of its unqualified type.
; // CHECK-LABEL: func.func @"::foo::get_value"
; // CHECK: "nbdl.lift_store"(%arg0)
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"foo::counter">>
(define-fn get_value ((C : (!cpp "foo::counter const&"))) -> ('int)
  (match (get (lift-store C) '.value)
    (else => (lambda (V) (return V)))))

; // Pass a plain C++ value and a store to reference parameters.
; // CHECK-LABEL: func.func @"::foo::increment_copy"
; // CHECK: [[CAST:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::increment"([[CAST]])
; // CHECK: [[LIFTED:%[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK-NEXT: [[ALT:%[0-9]+]] = "nbdl.unwrap"([[LIFTED]])
; // CHECK-SAME: -> !nbdl.cpp<"foo::counter">
; // CHECK-NEXT: [[STORE_CAST:%[0-9]+]] = "nbdl.cast_arg"([[ALT]])
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::increment"([[STORE_CAST]])
(define-fn increment_copy ((C : 'foo::counter)) -> ('int)
  (visit increment (mut! C))
  (visit increment (mut! (lift-store C)))
  (return (visit get_count C)))

; // Pass a value without mut! to const reference and value parameters.
; // CHECK-LABEL: func.func @"::foo::observe_twice"
; // CHECK: [[CONST:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const>
; // CHECK-NEXT: [[REF:%[0-9]+]] = "nbdl.cast_arg"([[CONST]])
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::observe"([[REF]])
; // CHECK: [[CONST:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">, const>
; // CHECK-NEXT: [[COPY:%[0-9]+]] = "nbdl.cast_arg"([[CONST]])
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::counter">>
; // CHECK-NEXT: func.call @"::foo::observe_copy"([[COPY]])
(define-fn observe ((C : (!cpp "foo::counter const&"))) -> ()
  (return))
(define-fn observe_copy ((C : (!cpp "foo::counter"))) -> ()
  (return))
(define-fn observe_twice ((C : 'foo::counter)) -> ()
  (visit observe C)
  (visit observe_copy C)
  (return))

; // Pass a struct to reference parameters of its C++ type.
; // CHECK-LABEL: func.func @"::foo::tally_count"
; // CHECK: [[REF:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: (!nbdl.struct<@"::foo::tally", cpp>)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::tally">, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::increment_tally"([[REF]])
; // CHECK: [[CONST:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::tally">, const>
; // CHECK-NEXT: [[CONST_REF:%[0-9]+]] = "nbdl.cast_arg"([[CONST]])
; // CHECK-SAME: -> !nbdl.qual_cpp<!nbdl.cpp<"foo::tally">, const, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::observe_tally"([[CONST_REF]])
(define-struct tally ()
  (member: '.counter 'foo::counter (init-args:)))
(define-fn increment_tally ((T : (!cpp "foo::tally&"))) -> ()
  (visit increment (mut! (get (lift-store T) '.counter)))
  (return))
(define-fn observe_tally ((T : (!cpp "foo::tally const&"))) -> ()
  (return))
(define-fn read_tally ((T : (!cpp "foo::tally const&"))) -> ('int)
  (return (visit get_count (get (lift-store T) '.counter))))
(define-fn tally_count ((T : tally)) -> ('int)
  (visit increment_tally (mut! T))
  (visit observe_tally T)
  (return (visit read_tally T)))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  static_assert(std::same_as<decltype(foo::increment), void(foo::counter&)>);
  static_assert(std::same_as<decltype(foo::get_count),
                             int(foo::counter const&)>);

  foo::counter C{};
  foo::increment(C);
  SCHIR_ASSERT(C.value == 1);
  foo::increment_twice(C);
  SCHIR_ASSERT(C.value == 3);
  SCHIR_ASSERT(foo::get_count(C) == 3);
  SCHIR_ASSERT(foo::get_count_plus_one(C) == 4);
  SCHIR_ASSERT(foo::get_value(C) == 3);
  SCHIR_ASSERT(foo::increment_copy(C) == 5);
  SCHIR_ASSERT(C.value == 3);
  foo::observe_twice(C);
  foo::tally T{};
  foo::increment_tally(T);
  SCHIR_ASSERT(T.counter.value == 1);
  SCHIR_ASSERT(foo::tally_count(T) == 2);
  SCHIR_ASSERT(T.counter.value == 1);
}

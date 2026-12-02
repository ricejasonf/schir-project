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
            get_value)

; // Keep the cvref qualifiers of a !cpp parameter type.
; // CHECK-LABEL: func.func @"::foo::increment"
; // CHECK-SAME: (%arg0: !nbdl.qual_cpp<"foo::counter &", !nbdl.cpp<"foo::counter">>)
; // CHECK: "nbdl.visit"({{%[0-9]+}}, %arg0)
(define-fn increment ((C : (!cpp "foo::counter&"))) -> ()
  (visit 'foo::bump (mut! C))
  (return))

; // Call a function with a reference parameter from a function.
; // CHECK-LABEL: func.call @"::foo::increment"
; // CHECK-SAME: (!nbdl.qual_cpp<"foo::counter &", !nbdl.cpp<"foo::counter">>)
(define-fn increment_twice ((C : (!cpp "foo::counter&"))) -> ()
  (visit increment (mut! C))
  (visit increment (mut! C))
  (return))

; // Return a !cpp result type as written.
; // CHECK-LABEL: func.func @"::foo::get_count"
; // CHECK-SAME: (%arg0: !nbdl.qual_cpp<"const foo::counter &", !nbdl.cpp<"foo::counter">>)
; // CHECK-SAME: -> !nbdl.qual_cpp<"int", !nbdl.cpp<"int">>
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
}

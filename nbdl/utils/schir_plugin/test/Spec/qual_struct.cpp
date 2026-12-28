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

(export-cpp increment get_count tally increment_tally increment_tally_twice
            observe_tally read_tally tally_count copy_tally_count)

(define-fn increment ((C : (!cpp "foo::counter&"))) -> ()
  (visit 'foo::bump (mut! C))
  (return))
(define-fn get_count ((C : (!cpp "foo::counter const&"))) -> ('int)
  (return (visit 'foo::read C)))

(define-struct tally ()
  (member: '.counter 'foo::counter (init-args:)))

; // Keep the cvref qualifiers of a struct parameter type.
; // CHECK-LABEL: func.func private @"::foo::increment_tally"
; // CHECK-SAME: (%arg0: !nbdl.qual<!nbdl.struct<@"::foo::tally", cpp>, lvalue_ref>)
; // CHECK: "nbdl.lift_store"(%arg0)
; // CHECK-SAME: -> !nbdl.store<!nbdl.struct<@"::foo::tally", cpp>>
(define-fn increment_tally ((T : (& tally))) -> ()
  (visit increment (mut! (get (lift-store T) '.counter)))
  (return))

; // Pass a reference parameter to a reference parameter.
; // CHECK-LABEL: func.func private @"::foo::increment_tally_twice"
; // CHECK-NOT: nbdl.cast_arg
; // CHECK: func.call @"::foo::increment_tally"(%arg0)
; // CHECK: func.call @"::foo::increment_tally"(%arg0)
(define-fn increment_tally_twice ((T : (& tally))) -> ()
  (visit increment_tally (mut! T))
  (visit increment_tally (mut! T))
  (return))

; // CHECK-LABEL: func.func private @"::foo::read_tally"
; // CHECK-SAME: (%arg0: !nbdl.qual<!nbdl.struct<@"::foo::tally", cpp>, const, lvalue_ref>)
(define-fn read_tally ((T : (const& tally))) -> ('int)
  (return (visit get_count (get (lift-store T) '.counter))))

; // Pass a struct to reference parameters of its qualified type.
; // CHECK-LABEL: func.func private @"::foo::tally_count"
; // CHECK: [[REF:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: (!nbdl.struct<@"::foo::tally", cpp>)
; // CHECK-SAME: -> !nbdl.qual<!nbdl.struct<@"::foo::tally", cpp>, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::increment_tally"([[REF]])
; // CHECK: [[CONST_REF:%[0-9]+]] = "nbdl.cast_arg"(%arg0)
; // CHECK-SAME: -> !nbdl.qual<!nbdl.struct<@"::foo::tally", cpp>, const, lvalue_ref>
; // CHECK-NEXT: func.call @"::foo::observe_tally"([[CONST_REF]])
(define-fn observe_tally ((T : (const& tally))) -> ()
  (return))
(define-fn tally_count ((T : tally)) -> ('int)
  (visit increment_tally (mut! T))
  (visit observe_tally T)
  (return (visit read_tally T)))

; // Copy a reference parameter to a value parameter.
; // CHECK-LABEL: func.func private @"::foo::copy_tally_count"
; // CHECK: "nbdl.visit"(%{{[0-9]+}}, %arg0)
; // CHECK-SAME: (!nbdl.func_name<@"::foo::tally_count">,
; // CHECK-SAME: !nbdl.qual<!nbdl.struct<@"::foo::tally", cpp>, lvalue_ref>)
(define-fn copy_tally_count ((T : (& tally))) -> ('int)
  (return (visit tally_count T)))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  static_assert(std::same_as<decltype(foo::increment_tally),
                             void(foo::tally&)>);
  static_assert(std::same_as<decltype(foo::read_tally),
                             int(foo::tally const&)>);

  foo::tally T{};
  foo::increment_tally(T);
  SCHIR_ASSERT(T.counter.value == 1);
  foo::increment_tally_twice(T);
  SCHIR_ASSERT(T.counter.value == 3);
  SCHIR_ASSERT(foo::read_tally(T) == 3);
  SCHIR_ASSERT(foo::tally_count(T) == 4);
  SCHIR_ASSERT(T.counter.value == 3);
  SCHIR_ASSERT(foo::copy_tally_count(T) == 4);
  SCHIR_ASSERT(T.counter.value == 3);
}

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

void set_to(int& Out, auto Value) {
  Out = Value;
}

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp auto_param
            auto_store
            auto_variant
            set_auto
            set_five)

; // Infer the type of a raw init-arg.
; // CHECK-LABEL: func.func private @"::foo::auto_param"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: (!nbdl.cpp<"int">) -> !nbdl.cpp<"int">
(define-fn auto_param ((I : 'int)) -> (!nbdl.unknown)
  (return (construct !auto I)))

; // Unwrap the single alternative of a store init-arg.
; // CHECK-LABEL: func.func private @"::foo::auto_store"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: (!nbdl.store<!nbdl.cpp<"int">>) -> !nbdl.cpp<"int">
(define-fn auto_store ((I : 'int)) -> (!nbdl.unknown)
  (return (construct !auto (lift-store I))))

; // Keep a raw variant init-arg as it is.
; // CHECK-LABEL: func.func private @"::foo::auto_variant"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn auto_variant ((B : 'int) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (construct !auto
            (extract (yield)
              (match-if B
                (visit yield I)
                (visit yield F))))))

(define-fn set_auto ((Out : (!cpp "int&")) (Value : !auto)) -> ()
  (visit 'foo::set_to (mut! Out) Value)
  (return))

; // Cast a plain value to an !auto parameter.
; // CHECK-LABEL: func.func private @"::foo::set_five"
; // CHECK: [[VALUE:%[0-9]+]] = "nbdl.construct"
; // CHECK: [[ARG:%[0-9]+]] = "nbdl.cast_arg"([[VALUE]])
; // CHECK-SAME: (!nbdl.cpp<"int">) -> !nbdl.unknown
; // CHECK-NEXT: func.call @"::foo::set_auto"(%arg0, [[ARG]])
(define-fn set_five ((Out : (!cpp "int&"))) -> ()
  (visit set_auto (mut! Out) (construct 'int 5))
  (return))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  SCHIR_ASSERT(foo::auto_param(3) == 3);
  SCHIR_ASSERT(foo::auto_store(4) == 4);

  std::variant<int, float> V = foo::auto_variant(true, 1, 2.0f);
  SCHIR_ASSERT(std::get<int>(V) == 1);
  V = foo::auto_variant(false, 1, 2.0f);
  SCHIR_ASSERT(std::get<float>(V) == 2.0f);

  int Five = 0;
  foo::set_five(Five);
  SCHIR_ASSERT(Five == 5);
}

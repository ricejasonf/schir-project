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

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp auto_param
            auto_store
            auto_variant)

; // Infer the type of a raw init-arg.
; // CHECK-LABEL: func.func @"::foo::auto_param"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: (!nbdl.cpp<"int">) -> !nbdl.cpp<"int">
(define-fn auto_param ((I : 'int)) -> (!nbdl.unknown)
  (return (construct !auto I)))

; // Unwrap the single alternative of a store init-arg.
; // CHECK-LABEL: func.func @"::foo::auto_store"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: (!nbdl.store<!nbdl.cpp<"int">>) -> !nbdl.cpp<"int">
(define-fn auto_store ((I : 'int)) -> (!nbdl.unknown)
  (return (construct !auto (lift-store I))))

; // Keep a raw variant init-arg as it is.
; // CHECK-LABEL: func.func @"::foo::auto_variant"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.cpp<"int">, !nbdl.cpp<"float">>
(define-fn auto_variant ((B : 'int) (I : 'int) (F : 'float))
    -> (!nbdl.unknown)
  (return (construct !auto
            (extract (yield)
              (match-if B
                (visit yield I)
                (visit yield F))))))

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
}

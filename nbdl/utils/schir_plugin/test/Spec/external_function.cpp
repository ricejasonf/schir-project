// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <cstdint>

namespace owner {
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) create-op result))

(export-c sub_i32)
(export-cpp sub_i32_cpp)

(define i32 (type "i32"))

(define-fn sub_i32 ((A : i32) (B : i32)) -> (i32)
  (return (result (create-op "arith.subi"
                             (loc: 0)
                             (operands: A B)
                             (attributes:)
                             (result-types: i32)))))

(define-fn sub_i32_cpp ((A : i32) (B : i32)) -> (i32)
  (return (visit sub_i32 A B)))

(finalize-module)
}
}

namespace user {
// Visit functions of another module from C++ and from lowered functions.
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) list)
        (only (schir mlir) create-op* string-attr type type-attr
              unit-attr))

; // Declare a function that is defined in another module.
(define (declare-external Name ExportAttrName T)
  (define Loc (source-loc Name))
  (make-named-fn
    (top-level-op Loc Name 'fn
      (lambda (SymName)
        (create-op*
          "func.func" Loc
          (list (list "sym_name" (string-attr SymName))
                (list "sym_visibility" (string-attr "private"))
                (list ExportAttrName (unit-attr))
                (list "function_type" (type-attr (type T))))
          '() '() (list #f))))))

(define i32 (type "i32"))
(define sub_i32
  (declare-external "::owner::sub_i32" "nbdl.export_c" "(i32, i32) -> i32"))
(define sub_i32_cpp
  (declare-external "::owner::sub_i32_cpp" "nbdl.export_cpp"
                    "(i32, i32) -> i32"))

(export-cpp visit_c visit_cpp visit_match_fn)
(export-c lowered_visit lowered_match_fn)
(export-c-internal internal_visit)

(define-match-fn swap_args (Fn A B)
  (visit Fn B A))

(define-fn visit_c ((A : i32) (B : i32)) -> (!auto)
  (return (visit sub_i32 A B)))

(define-fn visit_cpp ((A : i32) (B : i32)) -> (!auto)
  (return (visit sub_i32_cpp A B)))

(define-fn visit_match_fn ((A : i32) (B : i32)) -> (!auto)
  (with-return K)
  (visit swap_args
         (match-fn (X Y) (visit K (visit sub_i32_cpp X Y)))
         (lift-store A) (lift-store B)))

(define-fn internal_visit ((A : i32) (B : i32)) -> (!auto)
  (return (visit sub_i32 A B)))

(define-fn lowered_visit ((A : i32) (B : i32)) -> (!auto)
  (return (visit internal_visit (visit sub_i32 A B) B)))

(define-fn lowered_match_fn ((A : i32) (B : i32)) -> (!auto)
  (with-return K)
  (visit swap_args
         (match-fn (X Y) (visit K (visit sub_i32 X Y)))
         (lift-store A) (lift-store B)))

; // Declare only the C function in the lowered module.
; // CHECK-NOT: sub_i32_cpp
; // CHECK-DAG: func.func private @"::user::lowered_visit"
; // CHECK-DAG: call @"::owner::sub_i32"
; // CHECK-DAG: func.func private @"::owner::sub_i32"(i32, i32) -> i32
; // CHECK-NOT: sub_i32_cpp
(write-lower-module)
(finalize-module)
}
}

int main() {
  SCHIR_ASSERT(user::visit_c(7, 2) == 5);
  SCHIR_ASSERT(user::visit_cpp(7, 2) == 5);
  SCHIR_ASSERT(user::visit_match_fn(7, 2) == -5);
  SCHIR_ASSERT(user::lowered_visit(7, 2) == 3);
  SCHIR_ASSERT(user::lowered_match_fn(7, 2) == -5);
}

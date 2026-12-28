// RUN: clang++ -std=c++26 -I %schir_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -S -emit-llvm -o - | FileCheck %s

// Call a private definition from C++ and from another injected module.
// CHECK-DAG: declare void @defined_elsewhere()
// CHECK-DAG: define internal void @private_func()
// CHECK-DAG: define void @public_func()

#pragma schir_scheme
{
(import (schir base)
        (schir mlir)
        (schir mlir all-passes)
        (schir llvm pass))

(load-dialect "llvm")

; // Create a func.func that calls the function Callee unless it is #f.
(define (create-func Name Visibility Callee)
  (create-op "func.func"
    (loc: 0)
    (operands:)
    (attributes:
      ("sym_name" (string-attr Name))
      ("sym_visibility" (string-attr Visibility))
      ("function_type" (type-attr (%function-type #() #()))))
    (result-types:)
    (region: "body" ()
      (when Callee
        (create-op "func.call"
          (loc: 0)
          (operands:)
          (attributes: ("callee" (flat-symbolref-attr Callee)))
          (result-types:)))
      (create-op "func.return"
        (loc: 0)
        (operands:)
        (attributes:)
        (result-types:)))))

(define (declare-func Name)
  (create-op* "func.func" 0
    (list (list "sym_name" (string-attr Name))
          (list "sym_visibility" (string-attr "private"))
          (list "function_type" (type-attr (%function-type #() #()))))
    '() '() (list #f)))

(define (inject-funcs Thunk)
  (define Module (create-top-module "test_module"))
  (with-module-builder Module Thunk)
  (run-passes Module "convert-func-to-llvm")
  (inject-module Module))

(register-all-passes)
(inject-funcs
  (lambda ()
    (declare-func "defined_elsewhere")
    (create-func "private_func" "private" "defined_elsewhere")))
(inject-funcs
  (lambda ()
    (declare-func "private_func")
    (create-func "public_func" "public" "private_func")))
}

extern "C" void private_func();

void normal_cpp_func() { private_func(); }

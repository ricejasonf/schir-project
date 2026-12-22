// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

#include <nbdl/spec.hpp>

// expected-error@* 5 {{mlir pass pipeline failed}}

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
}

// Visit a C++ function of another module from a lowered function.
// expected-note@+11 {{cannot visit a function that is not exported to C or a shader: ::owner::cpp_fn}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))

(define i32 (type "i32"))
(define callee
  (declare-external "::owner::cpp_fn" "nbdl.export_cpp" "(i32) -> i32"))
(export-c-internal caller)
(define-fn caller ((A : i32)) -> (i32)
  (return (visit callee A)))
(finalize-module)
}

// Visit a C++ function of another module from a shader.
// expected-note@+12 {{cannot visit a function that is not exported to C or a shader: ::owner::cpp_fn}}
#pragma schir_scheme
{
(import (nbdl spec)
        (nbdl spec spirv)
        (only (schir mlir) type))

(define i32 (type "i32"))
(define callee
  (declare-external "::owner::cpp_fn" "nbdl.export_cpp" "(i32) -> i32"))
(export-shader caller)
(define-fn caller ((A : i32)) -> (i32)
  (return (visit callee A)))
(finalize-module)
}

// Visit a C function of another module from a shader.
// expected-note@+12 {{cannot visit a function that is not exported to a shader: ::owner::c_fn}}
#pragma schir_scheme
{
(import (nbdl spec)
        (nbdl spec spirv)
        (only (schir mlir) type))

(define i32 (type "i32"))
(define callee
  (declare-external "::owner::c_fn" "nbdl.export_c" "(i32) -> i32"))
(export-shader caller)
(define-fn caller ((A : i32)) -> (i32)
  (return (visit callee A)))
(finalize-module)
}

// Visit a C++ function from a lowered function.
// expected-note@+12 {{cannot visit a function that is not exported to C or a shader: ::cpp_fn}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))

(define i32 (type "i32"))
(export-cpp cpp_fn)
(export-c-internal caller)
(define-fn cpp_fn ((A : i32)) -> (i32)
  (return A))
(define-fn caller ((A : i32)) -> (i32)
  (return (visit cpp_fn A)))
(finalize-module)
}

// Visit a C function from a shader.
// expected-note@+13 {{cannot visit a function that is not exported to a shader: ::c_fn}}
#pragma schir_scheme
{
(import (nbdl spec)
        (nbdl spec spirv)
        (only (schir mlir) type))

(define i32 (type "i32"))
(export-c c_fn)
(export-shader caller)
(define-fn c_fn ((A : i32)) -> (i32)
  (return A))
(define-fn caller ((A : i32)) -> (i32)
  (return (visit c_fn A)))
(finalize-module)
}

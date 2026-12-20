(import (schir base)
        (schir mlir)
        (schir mangle)
        (only (schir builtins) save-prebuilt-module))

(load-dialect "func")

(define Module (create-top-module "unnamed"))
(with-module-builder Module
  (lambda ()
    (create-op "func.func"
      (loc: 0)
      (operands:)
      (attributes:
        ("sym_name" (string-attr "my_func"))
        ("sym_visibility" (string-attr "private"))
        ("function_type" (type-attr (%function-type #() #()))))
      (result-types:)
      (region: "body" ()))))
(save-prebuilt-module (mangle-module '_TEST '(prebuilt fail)) Module)

(define-library (prebuilt fail)
  (import (schir base)
          (schir mlir)
          (schir mangle)
          (only (schir builtins) load-prebuilt-module))
  (begin
    (load-dialect "func")
    (define dialect-module
      (load-prebuilt-module (mangle-module '_TEST '(prebuilt fail))))
    (define (fail-in-function x)
      (if x
        (error "failed in function" x)))
    (define-syntax fail-in-template
      (syntax-rules ()
        ((fail-in-template x)
         (begin
           (error "failed in template" x))))))
  (export dialect-module fail-in-function fail-in-template))

(write "fail from source")
(newline)

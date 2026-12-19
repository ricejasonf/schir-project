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
        ("function_type" (type-attr (%function-type #() #()))))
      (result-types:)
      (region: "body" ()
        (create-op "func.return"
          (loc: 0)
          (operands:)
          (attributes:)
          (result-types:))))))
(save-prebuilt-module (mangle-module '_TEST '(dialect mod)) Module)

(define-library (dialect mod)
  (import (schir base)
          (schir mlir)
          (schir mangle)
          (only (schir builtins) load-prebuilt-module))
  (begin
    (load-dialect "func")
    (define dialect-module
      (load-prebuilt-module (mangle-module '_TEST '(dialect mod)))))
  (export dialect-module))

(write "mod from source")
(newline)

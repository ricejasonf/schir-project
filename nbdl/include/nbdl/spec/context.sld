(import (schir base))

(define-library (nbdl spec context)
  (import (schir base)
          (nbdl spec))
  (begin
    ;; Define a stable struct with the syntax of define-struct.
    (define-syntax define-context
      (syntax-rules ()
        ((define-context Name (Formals ...) Member ...)
         (define-struct Name (Formals ...) (attrs: stable) Member ...))))

    ) ; end of... begin
  (export
    define-context
    )
)  ; end of (nbdl spec context)

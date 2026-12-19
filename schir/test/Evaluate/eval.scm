; RUN: schir-scheme --module-path=%schir_module_path %s | FileCheck %s
(import (schir base))

;; Evaluate an expression in the current environment.
; CHECK: 3
(write (eval '(+ 1 2)))
(newline)

;; Define a variable at the top level.
(eval '(define x 42))
; CHECK-NEXT: 42
(write x)
(newline)

;; Define a top level variable from a local scope.
(let ()
  (eval '(define y 43))
  ; CHECK-NEXT: 43
  (write (eval 'y))
  (newline))
; CHECK-NEXT: 43
(write y)
(newline)

;; Do not access local variables.
(let ((x 'local))
  (eval '(set! x 44))
  ; CHECK-NEXT: (local 44)
  (write (list x (eval 'x)))
  (newline))

;; Define a variable with a computed name and value.
(define (define-variable name value)
  (eval `(define ,name ,value)))
(define-variable 'z (+ x 1))
; CHECK-NEXT: 45
(write z)
(newline)

;; Inject a literal into a generated library.
(define (define-constant-library lib-name value)
  (eval
    `(define-library ,lib-name
       (import (schir base))
       (begin
         (define (get-constant) ,value))
       (export get-constant))))
(define-constant-library '(testing eval constant) (+ z 1))
(import (testing eval constant))
; CHECK-NEXT: 46
(write (get-constant))
(newline)

;; Evaluate in the environment of the program from a library.
(define-library (testing eval caller)
  (import (schir base))
  (begin
    (define x 'library)
    (define (call-eval expr) (eval expr)))
  (export call-eval))
(import (testing eval caller))
; CHECK-NEXT: 44
(write (call-eval 'x))
(newline)

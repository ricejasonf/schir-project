; RUN: schir-scheme --module-path=%schir_module_path %s | FileCheck %s
(import (schir base))

;; Create a library whose template names are hidden unless exported.
(define-syntax define-constant-library
  (syntax-rules ()
    ((define-constant-library lib-name name value)
     (define-library lib-name
       (import (schir base))
       (begin
         (define hidden value)
         (define (name) hidden))
       (export name)))))

(define hidden 'program)
(define-constant-library (testing constant) get-constant 42)
(import (testing constant))

; CHECK: 42
(write (get-constant))
(newline)

;; Do not overwrite a program variable with a library definition.
; CHECK-NEXT: program
(write hidden)
(newline)

;; Create another library with the same syntax.
(define-constant-library (testing constant 2) get-constant-2 43)
(import (testing constant 2))

; CHECK-NEXT: (42 43)
(write (list (get-constant) (get-constant-2)))
(newline)

;; Create a library from declarations given at the use site.
(define-syntax define-base-library
  (syntax-rules ()
    ((define-base-library lib-name decl ...)
     (define-library lib-name
       (import (schir base))
       decl ...))))

(define-base-library (testing decls)
  (export get-decl)
  (begin
    (define hidden 'library)
    (define (get-decl) hidden)))
(import (testing decls))

; CHECK-NEXT: (library program)
(write (list (get-decl) hidden))
(newline)

;; Create a library with every name in the template.
(define-syntax define-fixed-library
  (syntax-rules ()
    ((define-fixed-library)
     (define-library (testing fixed)
       (import (schir base))
       (begin
         (define (get-fixed) 'fixed))
       (export get-fixed)))))

(define-fixed-library)
(import (testing fixed))

; CHECK-NEXT: fixed
(write (get-fixed))
(newline)

;; Create a library that exports a syntax.
(define-syntax define-tagger-library
  (syntax-rules ()
    ((define-tagger-library lib-name keyword tag)
     (define-library lib-name
       (import (schir base))
       (begin
         (define (helper x) (list 'tag x))
         (define-syntax keyword
           (syntax-rules ()
             ((keyword x) (helper x)))))
       (export keyword)))))

(define-tagger-library (testing tagger) tag-it tagged)
(import (testing tagger))
(define (helper x) 'program)

; CHECK-NEXT: (tagged 1)
(write (tag-it 1))
(newline)

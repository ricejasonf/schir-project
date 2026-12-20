; RUN: rm -rf %t

;; Build the module when the file does not exist.
; RUN: schir-scheme -I %schir_module_path --prebuilt-module-path=%t %s \
; RUN:   | FileCheck --check-prefixes=BUILD,USE %s

;; Use the file.
; RUN: schir-scheme -I %schir_module_path --prebuilt-module-path=%t %s \
; RUN:   | FileCheck --check-prefix=USE --implicit-check-not=build %s

; BUILD: "build foo"
; USE: #op{module @_TESTL3Sfoo {{.*}}{
(import (schir base)
        (schir mlir)
        (only (schir builtins) load-prebuilt-module save-prebuilt-module))

(define (build-module Name)
  (define Module (create-top-module "foo"))
  (write "build foo")
  (newline)
  (save-prebuilt-module Name Module)
  Module)

(define (load-or-build-module Name)
  (or (load-prebuilt-module Name)
      (build-module Name)))

(write (load-or-build-module "_TESTL3Sfoo"))
(newline)

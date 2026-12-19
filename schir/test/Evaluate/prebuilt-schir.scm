; RUN: rm -rf %t && mkdir -p %t/src/prebuilt
; RUN: cp -rL %schir_module_path/schir %t/src/
; RUN: cp %S/Inputs/prebuilt/dep.sld %S/Inputs/prebuilt/lib.sld %t/src/prebuilt/

;; Write the prebuilt modules.
; RUN: schir-scheme -I %t/src --prebuild-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefixes=DEP,LIB,USE %s

;; Build a library from source with prebuilt imports.
; RUN: rm %t/bc/_SCHIRL8SprebuiltL3Slib.sld.bc
; RUN: schir-scheme -I %t/src --prebuild-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefixes=LIB,USE --implicit-check-not='dep from' %s

;; Build a missing import of a prebuilt library from source.
; RUN: rm %t/bc/_SCHIRL8SprebuiltL3Sdep.sld.bc
; RUN: schir-scheme -I %t/src --prebuild-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefixes=DEP,USE --implicit-check-not='lib from' %s
; RUN: rm %t/bc/_SCHIRL5SschirL4SbaseL4Slist.sld.bc
; RUN: schir-scheme -I %t/src --prebuild-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

;; Use the prebuilt modules when all of the sources are missing.
; RUN: rm -rf %t/src
; RUN: schir-scheme --prebuild-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

; DEP: "dep from source"
; LIB: "lib from source"
; USE: (lib (dep 1))
; USE-NEXT: (2 3)
(import (schir base)
        (schir mlir)
        (prebuilt lib))
(write (lib-list 1))
(newline)
(write (let ((Inc (lambda (X) (+ X 1)))) (map Inc '(1 2))))
(newline)

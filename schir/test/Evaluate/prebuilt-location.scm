; RUN: rm -rf %t && mkdir -p %t
; RUN: cp -r %S/Inputs/prebuilt-location %t/src

;; Report locations in a library that is built from source.
; RUN: not schir-scheme --mode=repl-check -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s 2>&1 \
; RUN:   | FileCheck --check-prefixes=SOURCE,LOC %s

;; Report the same locations when the prebuilt files are used.
; RUN: not schir-scheme --mode=repl-check -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s 2>&1 \
; RUN:   | FileCheck --check-prefix=LOC --implicit-check-not='from source' %s

;; Write file locations to the prebuilt files.
; RUN: schir-opt --mlir-print-debuginfo %t/bc/_SCHIRL8SprebuiltL4Sfail.sld.bc \
; RUN:   | FileCheck --check-prefix=FILE %s

;; Report no location in a file that is too short.
; RUN: echo "(" > %t/src/prebuilt/fail.sld
; RUN: touch -d 2000-01-01 %t/src/prebuilt/fail.sld
; RUN: not schir-scheme --mode=repl-check -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s 2>&1 \
; RUN:   | FileCheck --check-prefix=NONE \
; RUN:     --implicit-check-not='from source' --implicit-check-not=fail.sld %s

;; Report no location in a missing file.
; RUN: rm %t/src/prebuilt/fail.sld
; RUN: not schir-scheme --mode=repl-check -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s 2>&1 \
; RUN:   | FileCheck --check-prefix=NONE \
; RUN:     --implicit-check-not='from source' --implicit-check-not=fail.sld %s

; SOURCE: "fail from source"
; LOC: {{[/\\]}}prebuilt{{[/\\]}}fail.sld:33:9: error: failed in function
; LOC-NEXT: (error "failed in function" x)
; LOC: {{[/\\]}}prebuilt{{[/\\]}}fail.sld:38:12: error: failed in template
; LOC-NEXT: (error "failed in template" x)
; LOC: {{[/\\]}}prebuilt{{[/\\]}}fail.sld:{{[0-9]+}}:{{[0-9]+}}
; LOC-NEXT: (create-op "func.func"

; FILE: loc("{{.*}}fail.sld":33:10)

; NONE: error: failed in function
; NONE: error: failed in template
; NONE: <<INVALID SOURCE LOCATION>>
(import (schir base)
        (schir mlir)
        (only (schir builtins) dump-source-loc)
        (prebuilt fail))
(fail-in-function 5)
(fail-in-template 5)
(dump-source-loc (module-lookup dialect-module "my_func"))

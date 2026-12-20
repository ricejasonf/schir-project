; RUN: rm -rf %t && mkdir -p %t
; RUN: cp -r %S/Inputs/prebuilt-dialect %t/src

;; Keep the module in memory without a prebuilt path.
; RUN: schir-scheme -I %schir_module_path -I %t/src %s \
; RUN:   | FileCheck --check-prefixes=SOURCE,USE %s

;; Do not write the files when writing is disabled.
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc --no-save-prebuilt-module %s \
; RUN:   | FileCheck --check-prefixes=SOURCE,USE %s
; RUN: not ls %t/bc

;; Write the files of the library and of its dialect module.
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefixes=SOURCE,USE %s
; RUN: ls %t/bc | FileCheck --check-prefix=FILES %s

;; Use the prebuilt files.
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

;; Load a file without importing (schir mlir).
; RUN: schir-scheme -I %schir_module_path \
; RUN:   --prebuilt-module-path=%t/bc \
; RUN:   %S/Inputs/prebuilt-dialect/load-without-mlir.scm \
; RUN:   | FileCheck --check-prefix=LOAD %s

;; Return #f for a file that is older than the compiler.
; RUN: touch -d 2000-01-01 %t/bc/_TESTL7SdialectL3Smod.sld.bc
; RUN: schir-scheme -I %schir_module_path \
; RUN:   --prebuilt-module-path=%t/bc \
; RUN:   %S/Inputs/prebuilt-dialect/load-without-mlir.scm \
; RUN:   | FileCheck --check-prefix=STALE %s

;; Report an error and return #f for an unregistered dialect.
; RUN: echo 'module { module @_TESTL7SdialectL3Smod { "unknown.op"() : () -> () } }' \
; RUN:   > %t/bc/_TESTL7SdialectL3Smod.sld.bc
; RUN: schir-scheme -I %schir_module_path \
; RUN:   --prebuilt-module-path=%t/bc \
; RUN:   %S/Inputs/prebuilt-dialect/load-without-mlir.scm 2>&1 \
; RUN:   | FileCheck --check-prefix=DIALECT %s

;; Report an error and return #f for an unreadable file.
; RUN: echo "unreadable" > %t/bc/_TESTL7SdialectL3Smod.sld.bc
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s 2>&1 \
; RUN:   | FileCheck --check-prefix=UNREADABLE %s

;; Return #f for a file that does not define the module.
; RUN: echo "module {}" > %t/bc/_TESTL7SdialectL3Smod.sld.bc
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefix=NONE --implicit-check-not=source %s

;; Return #f for a missing file.
; RUN: rm %t/bc/_TESTL7SdialectL3Smod.sld.bc
; RUN: schir-scheme -I %schir_module_path -I %t/src \
; RUN:   --prebuilt-module-path=%t/bc %s \
; RUN:   | FileCheck --check-prefix=NONE --implicit-check-not=source %s

; FILES: _SCHIRL7SdialectL3Smod.sld.bc
; FILES: _TESTL7SdialectL3Smod.sld.bc

; SOURCE: "mod from source"
; USE: #op{module @_TESTL7SdialectL3Smod {{.*}}{
; USE-NEXT: func.func @my_func() {
; USE-NEXT: return
; USE: same:#t
; LOAD: #op{module @_TESTL7SdialectL3Smod attributes {schir.sources = []} {
; STALE: #f
; DIALECT: _TESTL7SdialectL3Smod.sld.bc{{.*}}: error: {{.*}}unregistered dialect
; DIALECT: #f
; UNREADABLE: _TESTL7SdialectL3Smod.sld.bc{{.*}}: error:
; UNREADABLE: #f
; NONE: #f
; NONE: same:#t
(import (schir base)
        (only (schir builtins) load-prebuilt-module)
        (dialect mod))
(write dialect-module)
(newline)
(write 'same:)
(write (eq? dialect-module (load-prebuilt-module "_TESTL7SdialectL3Smod")))
(newline)

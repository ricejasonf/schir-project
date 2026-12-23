; RUN: rm -rf %t
; RUN: not schir-scheme -I %schir_module_path --mode=repl-check \
; RUN:   --prebuilt-module-path=%t %s 2>&1 | FileCheck %s
; RUN: ls %t | FileCheck --check-prefix=FILES %s
(import (schir base)
        (schir mlir)
        (only (schir builtins) load-prebuilt-module save-prebuilt-module))

; CHECK: error: invalid mangled name for module: ""
(load-prebuilt-module "")

; CHECK: error: invalid mangled name for module: "../foo"
(load-prebuilt-module "../foo")

; CHECK: error: invalid mangled name for module: "foo/bar"
(save-prebuilt-module "foo/bar" (create-top-module "foo"))

; CHECK: error: expecting detached module: 5
(save-prebuilt-module "_TESTL3Sfoo" 5)

(define module (create-top-module "foo"))
(save-prebuilt-module "_TESTL3Sfoo" module)

; CHECK: error: expecting detached module
(save-prebuilt-module "_TESTL3Sbar" module)

; CHECK: error: module is already defined: "_TESTL3Sfoo"
(save-prebuilt-module "_TESTL3Sfoo" (create-top-module "foo"))

; CHECK: error: module is not defined: "_TESTL3Sbar"
(save-prebuilt-module "_TESTL3Sbar")

; FILES-NOT: bar
; FILES: _TESTL3Sfoo.sld.bc

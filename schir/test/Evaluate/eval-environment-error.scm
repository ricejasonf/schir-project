; RUN: not schir-scheme --module-path=%schir_module_path %s 2>&1 | FileCheck %s
(import (schir base))

; CHECK: error: invalid environment specifier
(eval '(+ 1 2) 5)

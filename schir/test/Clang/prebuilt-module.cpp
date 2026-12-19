// RUN: rm -rf %t && mkdir -p %t/src/prebuilt %t/work
// RUN: cp %S/../Evaluate/Inputs/prebuilt/*.sld %t/src/prebuilt/

// Build both libraries from source and write their prebuilt modules.
// RUN: clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s \
// RUN:   | FileCheck --check-prefixes=DEP,LIB,USE %s
// RUN: ls %t/bc | FileCheck --check-prefix=FILES %s

// Use the prebuilt modules.
// RUN: clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s \
// RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

// Find the same source path with relative paths.
// RUN: cd %t/work && clang++ -I ../src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=../bc %s \
// RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s
// RUN: clang++ -working-directory %t/work -I ../src -I %schir_module_path \
// RUN:   -fsyntax-only -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=../bc %s \
// RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

// Share the prebuilt modules with schir-scheme.
// RUN: echo '(import (schir base) (prebuilt lib)) (write (lib-list 1))' \
// RUN:   > %t/use.scm
// RUN: schir-scheme -I %t/src -I %schir_module_path \
// RUN:   --prebuild-module-path=%t/bc %t/use.scm \
// RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

// Rebuild a library when its source changes.
// RUN: touch %t/src/prebuilt/lib.sld
// RUN: clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s \
// RUN:   | FileCheck --check-prefixes=LIB,USE --implicit-check-not='dep from' %s

// Use the prebuilt modules written by schir-scheme.
// RUN: rm -rf %t/bc
// RUN: schir-scheme -I %t/src -I %schir_module_path \
// RUN:   --prebuild-module-path=%t/bc %t/use.scm \
// RUN:   | FileCheck --check-prefixes=DEP,LIB,USE %s
// RUN: clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s \
// RUN:   | FileCheck --check-prefix=USE --implicit-check-not=source %s

// Build from source without a prebuilt path.
// RUN: cd %t/work && clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so %s \
// RUN:   | FileCheck --check-prefixes=DEP,LIB,USE %s
// RUN: ls -A %t/work | count 0

// Reject invalid plugin arguments.
// RUN: not clang++ -I %t/src -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so -fplugin-arg-SchirClang-foo=bar \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path= %s 2>&1 \
// RUN:   | FileCheck --check-prefix=ERROR %s

// FILES: _SCHIRL8SprebuiltL3Sdep.sld.bc
// FILES: _SCHIRL8SprebuiltL3Slib.sld.bc

// DEP: "dep from source"
// LIB: "lib from source"
// USE: (lib (dep 1))

// ERROR: error: invalid argument for plugin SchirClang: 'foo=bar'
// ERROR: error: invalid argument for plugin SchirClang: 'prebuilt-module-path='

#pragma schir_scheme
{
(import (schir base)
        (prebuilt lib))
(write (lib-list 1))
(newline)
}

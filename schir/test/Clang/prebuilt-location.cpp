// RUN: rm -rf %t && mkdir -p %t/work
// RUN: cp -r %S/../Evaluate/Inputs/prebuilt-location %t/src

// Report a location in a library that is built from source.
// RUN: cd %t/work && not clang++ -I ../src -I %schir_module_path \
// RUN:   -fsyntax-only -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s 2>&1 \
// RUN:   | FileCheck --check-prefix=LOC %s

// Report the same location when the prebuilt files are used.
// RUN: cd %t/work && not clang++ -I ../src -I %schir_module_path \
// RUN:   -fsyntax-only -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc %s 2>&1 \
// RUN:   | FileCheck --check-prefix=LOC --implicit-check-not='from source' %s

// Report the same location with schir-scheme.
// RUN: echo '(import (schir base) (prebuilt fail)) (fail-in-function 5)' \
// RUN:   > %t/use.scm
// RUN: not schir-scheme -I %t/src -I %schir_module_path \
// RUN:   --prebuilt-module-path=%t/bc %t/use.scm 2>&1 \
// RUN:   | FileCheck --check-prefix=SCHEME --implicit-check-not='from source' %s

// LOC: fail.sld:33:10: error: (schir_scheme) failed in function
// LOC-NEXT: (error "failed in function" x)
// SCHEME: fail.sld:33:9: error: failed in function

#pragma schir_scheme
{
(import (schir base)
        (prebuilt fail))
(fail-in-function 5)
}

// RUN: rm -rf %t

// Reject the library without its prebuilt file.
// RUN: not clang++ -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t %s 2>&1 \
// RUN:   | FileCheck --check-prefix=MISSING %s

// Define the library and write its prebuilt file.
// RUN: clang++ -I %schir_module_path -fsyntax-only -DOWNER \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t %s \
// RUN:   | FileCheck --check-prefix=OWNER %s

// Import the library in another translation unit.
// RUN: clang++ -I %schir_module_path -fsyntax-only \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t %s \
// RUN:   | FileCheck --check-prefix=USE %s

// MISSING: error: {{.*}}my/store.sld
// OWNER: "body"
// OWNER: "saved"
// USE: "body"
// USE: (twice 21 21)

#ifdef OWNER
#pragma schir_scheme
{
(import (schir base)
        (schir mangle)
        (only (schir builtins) save-prebuilt-module))
// ;; Note that libraries only get prebuilt modules saved
// ;; automatically when they are loaded schir.load_module.
// ;; (via import)
(define-library (my store)
  (import (schir base))
  (export twice)
  (begin
    (write "body")
    (newline)
    (define-syntax twice
      (syntax-rules ()
        ((twice X) (list 'twice X X))))))
(import (my store))
(save-prebuilt-module (mangle-module '_SCHIR '(my store)))
(write "saved")
(newline)
}
#else
#pragma schir_scheme
{
(import (schir base)
        (my store))
(write (twice 21))
(newline)
}
#endif

// RUN: rm -rf %t && mkdir -p %t

// Build the libraries and link to their functions.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -DOWNER -c %s -o %t/owner.o
// RUN: clang++ -std=c++26 %s %t/owner.o -DUSER -o %t/user
// RUN: %t/user

// Load the modules in another translation unit.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -fsyntax-only %s | FileCheck %s

#if defined(OWNER)
#include <nbdl/spec.hpp>

#pragma schir_scheme
{
(import (nbdl spec))

(define-nbdl-library (my store)
  (import (nbdl spec))
  (export-cpp add)
  (export add)
  (begin
    (define i32 (type "i32"))
    (define-fn add ((A : i32) (B : i32)) -> (!auto)
      (return A))))

; // Put the namespace after the definitions.
(define-nbdl-library (my named-store)
  (import (nbdl spec))
  (export-cpp point get_x)
  (export-c second)
  (export point get_x (rename second renamed) twice visit-helper)
  (begin
    (define i32 (type "i32"))
    (define-struct point (X)
      (member: '.x 'int (init-args: X)))
    (define-match-fn helper (Fn A B)
      (visit Fn B A))
    (define-match-fn twice (Fn A)
      (visit helper Fn A A))
    (define-syntax visit-helper
      (syntax-rules ()
        ((visit-helper Arg ...) (visit helper Arg ...))))
    (define-fn hidden ((A : i32)) -> (i32)
      (return A))
    (define-fn get_x ((P : (& point))) -> ((!cpp "int"))
      (return (get (lift-store P) '.x)))
    (define-fn second ((A : i32) (B : i32)) -> (!auto)
      (return B)))
  (namespace foo::bar))
}

// Check that the namespaces are closed.
struct at_global_scope {};
int get_x(int X) {
  ::at_global_scope G;
  (void)G;
  foo::bar::point P(X);
  return foo::bar::get_x(P) + foo::bar::second(0, 1);
}

#elif defined(USER)
#include <cstdlib>

namespace _NBDLL2SmyL5Sstore { int add(int, int); }
int get_x(int);

int main() {
  if (_NBDLL2SmyL5Sstore::add(5, 6) != 5 || get_x(41) != 42)
    std::abort();
}

#else
#include <nbdl/spec.hpp>

#pragma schir_scheme
{
(import (nbdl spec)
        (my store)
        (my named-store)
        (only (schir base) newline write)
        (only (schir builtins) load-prebuilt-module))

; // CHECK: func.func private @"::_NBDLL2SmyL5Sstore::add"(i32, i32) -> i32 attributes {nbdl.export_cpp}
(write (named-fn-op add))
(newline)

; // CHECK: func.func private @"::foo::bar::second"(i32, i32) -> i32 attributes {nbdl.export_c}
(write (named-fn-op renamed))
(newline)

; // CHECK: nbdl.define_match_fn @"_NBDLL2SmyL5Snamedmi5Sstore::twice"
; // CHECK: "nbdl.loop"{{.*}} <{fn = @"_NBDLL2SmyL5Snamedmi5Sstore::helper"}>
(write (named-fn-op twice))
(newline)

; // CHECK: module @_NBDLL2SmyL5Snamedmi5Sstore
; // CHECK-NOT: hidden
; // CHECK: "nbdl.define_struct"() <{cpp, sym_name = "::foo::bar::point"}>
; // CHECK-NOT: hidden
; // CHECK: nbdl.define_match_fn @"_NBDLL2SmyL5Snamedmi5Sstore::helper"
; // CHECK-NOT: hidden
; // CHECK: func.func private @"::foo::bar::get_x"({{.*}} attributes {nbdl.export_cpp}
; // CHECK-NOT: hidden
(write (load-prebuilt-module "_NBDLL2SmyL5Snamedmi5Sstore"))
(newline)
}
#endif

// RUN: rm -rf %t && mkdir -p %t

// Build the libraries in one translation unit.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -DOWNER -c %s -o %t/owner.o

// Import them in another one and link to their functions.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -c %s -o %t/user.o > %t/user.out
// RUN: FileCheck %s < %t/user.out
// RUN: clang++ %t/owner.o %t/user.o -o %t/user
// RUN: %t/user

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <functional>

#if defined(OWNER)
#pragma schir_scheme
{
(import (nbdl spec))

(define-nbdl-library (my math)
  (import (nbdl spec)
          (only (schir mlir) create-op result))
  (export-cpp sub)
  (export-c sub_c)
  (export sub sub_c swap_args visit-swapped)
  (begin
    (define i32 (type "i32"))
    (define-fn sub ((A : i32) (B : i32)) -> (!auto)
      (return (visit '|std::minus<int>{}| A B)))
    (define-fn sub_c ((A : i32) (B : i32)) -> (i32)
      (return (result (create-op "arith.subi"
                                 (loc: 0)
                                 (operands: A B)
                                 (attributes:)
                                 (result-types: i32)))))
    (define-match-fn swap_args (Fn A B)
      (visit Fn B A))
    (define-match-fn hidden_swap (Fn A B)
      (visit swap_args Fn A B))
    (define-syntax visit-swapped
      (syntax-rules ()
        ((visit-swapped Arg ...) (visit hidden_swap Arg ...))))))

; // Refer to the functions of the other library.
(define-nbdl-library (my loops)
  (import (nbdl spec) (my math))
  (namespace foo::bar)
  (export-cpp is_zero)
  (export (rename sub_c renamed_sub) countdown start_countdown sub_swapped)
  (begin
    (define-fn is_zero ((A : 'int)) -> ('bool)
      (return (visit '|std::equal_to<int>{}| A '|int{0}|)))
    (define-match-fn sub_swapped (A B Fn)
      (visit swap_args (match-fn (X Y) (visit Fn (visit sub X Y))) A B))
    ; // Visit a parameter that only an importer may give this function.
    (define-match-fn countdown (Self N Fn)
      (match-if (visit is_zero N)
        (visit Fn N)
        (visit Self Self (visit '|std::minus<int>{}| N '|int{1}|) Fn)))
    (define-match-fn start_countdown (Self N Fn)
      (visit countdown Self N Fn))))
}

#else
struct int_sink {
  int* dest;

  void operator()(int X) const { *dest = X; }
};

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) newline write))

; // Import only the library that depends on the other one.
(define-nbdl-library (my first-user)
  (import (nbdl spec) (my loops))
  (namespace user::first)
  (export-cpp call_swapped count)
  (export call_swapped count)
  (begin
    (define-fn call_swapped ((A : 'int) (B : 'int)) -> (!auto)
      (with-return K)
      (visit sub_swapped (lift-store A) (lift-store B) K))
    (define-fn count ((N : 'int) (Sink : 'int_sink)) -> ()
      (visit start_countdown countdown (lift-store N) (lift-store Sink)))))
}

#pragma schir_scheme
{
; // Import the library of the same translation unit too.
(define-nbdl-library (my second-user)
  (import (except (nbdl spec) !auto)
          (rename (only (nbdl spec) !auto) (!auto auto))
          (my loops) (my math) (my first-user))
  (export-cpp call_sub call_macro call_first)
  (export-c lowered)
  (export-c-internal internal)
  (begin
    (define i32 (type "i32"))
    (define-fn call_sub ((A : i32) (B : i32)) -> (auto)
      (return (visit sub A (visit renamed_sub A B))))
    (define-fn call_macro ((A : i32) (B : i32)) -> (auto)
      (with-return K)
      (visit-swapped (match-fn (X Y) (visit K (visit sub X Y)))
                     (lift-store A) (lift-store B)))
    (define-fn call_first ((A : 'int) (B : 'int)) -> (auto)
      (return (visit call_swapped A B)))
    (define-fn internal ((A : i32) (B : i32)) -> (auto)
      (return (visit renamed_sub A B)))
    (define-fn lowered ((A : i32) (B : i32)) -> (auto)
      (with-return K)
      (visit swap_args
             (match-fn (X Y) (visit K (visit internal X Y)))
             (lift-store A) (lift-store B)))))

(import (my first-user)
        (only (schir builtins) load-prebuilt-module))

; // Continue the loop of an imported match-fn.
; // CHECK-LABEL: func.func @"::user::first::count"
; // CHECK: "nbdl.loop"{{.*}} <{fn = @"_NBDLL2SmyL5Sloops::countdown"}>
; // CHECK: "nbdl.continue"{{.*}} <{fn = @"_NBDLL2SmyL5Sloops::countdown"}>
(write (named-fn-op count))
(newline)

; // Leave out the definitions of the other libraries.
; // CHECK-LABEL: module @_NBDLL2SmyL5Sfirstmi4Suser
; // CHECK-NOT: {{(private|match_fn) @"(::)?(_NBDLL2SmyL.S(math|loops)|foo)}}
; // CHECK: func.func private @"::user::first::call_swapped"
; // CHECK-NOT: {{(private|match_fn) @"(::)?(_NBDLL2SmyL.S(math|loops)|foo)}}
; // CHECK: func.func private @"::user::first::count"
; // CHECK-NOT: {{(private|match_fn) @"(::)?(_NBDLL2SmyL.S(math|loops)|foo)}}
(write (load-prebuilt-module "_NBDLL2SmyL5Sfirstmi4Suser"))
(newline)
}

struct at_global_scope {};

int main() {
  ::at_global_scope G;
  (void)G;

  namespace second = _NBDLL2SmyL6Ssecondmi4Suser;
  SCHIR_ASSERT(user::first::call_swapped(7, 2) == -5);
  int Count = -1;
  user::first::count(3, int_sink{&Count});
  SCHIR_ASSERT(Count == 0);
  SCHIR_ASSERT(second::call_sub(7, 2) == 2);
  SCHIR_ASSERT(second::call_macro(7, 2) == -5);
  SCHIR_ASSERT(second::call_first(7, 2) == -5);
  SCHIR_ASSERT(second::lowered(7, 2) == -5);

  // Call the functions of the libraries directly.
  SCHIR_ASSERT(_NBDLL2SmyL4Smath::sub(7, 2) == 5);
  SCHIR_ASSERT(_NBDLL2SmyL4Smath::sub_c(7, 2) == 5);
  SCHIR_ASSERT(foo::bar::is_zero(0));
}
#endif

// RUN: rm -rf %t && mkdir -p %t

// Build the library in one translation unit.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -DOWNER -c %s -o %t/owner.o

// Use its structs in another one and link to their init functions.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -c %s -o %t/user.o > %t/user.out
// RUN: FileCheck %s < %t/user.out
// RUN: clang++ %t/owner.o %t/user.o -o %t/user
// RUN: %t/user

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

struct ping { };

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};

#if defined(OWNER)
#pragma schir_scheme
{
(import (nbdl spec))

(define-nbdl-library (my shapes)
  (import (nbdl spec) (nbdl spec context)
          (only (schir mlir) type))
  (namespace foo::shapes)
  (export-cpp line app point offset meters get_x hidden send_ping)
  (export (rename point pt) line meters app get_x send_ping
          pair pair_alias pair_first const-point& make-hidden)
  (begin
    (define i32 (type "i32"))

    ; // Define a struct after inference that contains a later one.
    (define-match-fn on_ping (Count Msg)
      (visit 'increment (mut! Count)))
    (define-context app (N)
      (member: '.pings 'int (init-args: N)
               (init-store: (lambda (Self Ctx)
                              (listen 'ping Self on_ping)
                              (visit 'increment (mut! (get Ctx '.inits))))))
      (member: '.inits 'int (init-args: 0))
      (member: '.origin point (init-args: 1 2)))
    (define-fn send_ping ((App : (& app)) (Msg : 'ping)) -> ()
      (notify (lift-store App) (lift-store Msg))
      (return))

    (define-struct point (X Y)
      (member: '.x 'int (init-args: X))
      (member: '.y 'int (init-args: Y)))
    (define-struct line (A B)
      (member: '.a point (init-args: A 0))
      (member: '.b point (init-args: B 0)))
    (define-struct offset (X)
      (member: '.x 'int (init-args: X)))
    (define-alias meters 'int)
    (define const-point& (const& point))
    (define-fn get_x ((P : const-point&)) -> ('int)
      (return (get (lift-store P) '.x)))

    ; // Refer to a struct that is not exported.
    (define-struct hidden (X)
      (member: '.value 'int (init-args: X)))
    (define-syntax make-hidden
      (syntax-rules ()
        ((make-hidden X) (construct hidden X))))

    ; // Define structs that C++ cannot use.
    (define-struct pair (A B)
      (member: '.first i32 (init-args: A))
      (member: '.second i32 (init-args: B)))
    (define-alias pair_alias pair)
    (define-match-fn pair_first (P Fn)
      (visit Fn (get P '.first)))))
}

#else
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) newline write))

(define-nbdl-library (my user)
  (import (nbdl spec) (my shapes)
          (only (schir mlir) type))
  (namespace user)
  (export-cpp triangle make_point line_x point_by_name offset_by_name
              same_length get_hidden forward_ping)
  (export-c lowered)
  (export-c-internal make_pair)
  (export triangle line_x point_by_name)
  (begin
    (define i32 (type "i32"))
    ; // Contain a struct of the other library.
    (define-struct triangle (X)
      (member: '.p pt (init-args: X 1))
      (member: '.l line (init-args: X 2)))
    (define-fn make_point ((X : 'int)) -> (pt)
      (return (construct pt X 7)))
    (define-fn line_x ((L : (const& line))) -> (!auto)
      (return (visit get_x (get (lift-store L) '.b))))
    ; // Name the structs by their C++ names.
    (define-fn point_by_name ((P : (!cpp "foo::shapes::point const&")))
        -> (!auto)
      (return (visit get_x P)))
    (define-fn offset_by_name ((P : 'foo::shapes::offset)) -> ('int)
      (return (get (lift-store P) '.x)))
    (define-fn same_length ((M : meters)) -> (meters)
      (match (lift-store M)
        (meters => (lambda (M) (return M)))))
    (define-fn get_hidden ((X : 'int)) -> ('int)
      (match (get (lift-store (make-hidden X)) '.value)
        (else => (lambda (V) (return V)))))
    (define-fn forward_ping ((App : (& app))) -> ()
      (visit send_ping (mut! App) (construct 'ping))
      (return))
    ; // Lower a struct of the other library.
    (define-fn make_pair ((A : i32) (B : i32)) -> (pair_alias)
      (return (construct pair_alias B A)))
    (define-fn lowered ((A : i32) (B : i32)) -> (i32)
      (with-return K)
      (visit pair_first (lift-store (construct pair B A)) K))))

; // Get the structs of a library that is not imported here.
(define-nbdl-library (my second-user)
  (import (nbdl spec) (my user))
  (export-cpp triangle_x)
  (begin
    (define-fn triangle_x ((T : (const& triangle))) -> (!auto)
      (return (visit point_by_name (get (lift-store T) '.l '.a))))))

; // Leave out the structs of the other library.
; // CHECK: module @_NBDLL2SmyL4Suser
; // CHECK-NOT: sym_name = "::foo
; // CHECK: "nbdl.define_struct"() <{cpp, sym_name = "::user::triangle"}>
; // CHECK-NOT: sym_name = "::foo
; // CHECK: func.func private @"::user::line_x"(!nbdl.qual<!nbdl.struct<@"::foo::shapes::line", cpp>, const, lvalue_ref>)
; // CHECK-NOT: sym_name = "::foo
(import (only (schir builtins) load-prebuilt-module))
(write (load-prebuilt-module "_NBDLL2SmyL4Suser"))
(newline)

; // Keep the order of the C++ definitions.
; // CHECK: module @_NBDLL2SmyL6Sshapes
; // CHECK: func.func private @"_NBDLL2SmyL6Sshapes::nbdl_struct_init_app"
; // CHECK-SAME: attributes {nbdl.export_cpp}
; // CHECK-NOT: sym_name = "::foo::shapes::app"
; // CHECK: "nbdl.define_struct"() <{cpp, sym_name = "::foo::shapes::point"}>
; // CHECK-NOT: nbdl.delayed_def
; // CHECK: "nbdl.define_struct"() <{cpp, init_fn = {{.*}}, stable, sym_name = "::foo::shapes::app"}>
; // CHECK-NOT: nbdl.delayed_def
(write (load-prebuilt-module "_NBDLL2SmyL6Sshapes"))
(newline)
}

struct at_global_scope {};

int main() {
  ::at_global_scope G;
  (void)G;

  SCHIR_ASSERT(user::make_point(3).x == 3);
  SCHIR_ASSERT(user::make_point(3).y == 7);
  SCHIR_ASSERT(user::line_x(foo::shapes::line(1, 2)) == 2);
  SCHIR_ASSERT(user::point_by_name(foo::shapes::point(4, 5)) == 4);
  SCHIR_ASSERT(user::offset_by_name(foo::shapes::offset(6)) == 6);
  SCHIR_ASSERT(user::same_length(foo::shapes::meters(8))
                 .nbdl_get_strong_alias_value() == 8);
  SCHIR_ASSERT(user::get_hidden(9) == 9);
  SCHIR_ASSERT(user::lowered(1, 2) == 2);
  namespace second = _NBDLL2SmyL6Ssecondmi4Suser;
  SCHIR_ASSERT(second::triangle_x(user::triangle(11)) == 11);

  // Run the init function and the listeners of the owner.
  foo::shapes::app App(5);
  SCHIR_ASSERT(App.inits == 1);
  SCHIR_ASSERT(App.pings == 5);
  SCHIR_ASSERT(App.origin.y == 2);
  user::forward_ping(App);
  foo::shapes::send_ping(App, ping{});
  SCHIR_ASSERT(App.pings == 7);
}
#endif

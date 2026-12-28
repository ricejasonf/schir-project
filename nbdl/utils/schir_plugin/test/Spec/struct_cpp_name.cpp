// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

// Name structs that define-struct defines by their C++ names.

#include <nbdl/ext/std/unordered_map.hpp>
#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <unordered_map>
#include <variant>

namespace {
namespace foo {

// Receive a result.
struct int_sink {
  int* dest;

  void operator()(int Value) const {
    *dest = Value;
  }
};

struct ping { };

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};

// Return an argument from C++.
auto identity(auto const& X) { return X; }

#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))

(export-cpp point
            circle
            shape
            raw_shape
            numbers
            get_x
            get_x_by_name
            set_x
            set_x_by_name
            match_by_struct
            match_by_name
            match_shape
            match_raw_shape
            get_number
            return_from_cpp
            return_constexpr
            get_x_if_valid
            app
            send_ping)

(define-struct point (X Y)
  (member: '.x 'int (init-args: X))
  (member: '.y 'int (init-args: Y)))
(define-struct circle (R)
  (member: '.r 'int (init-args: R)))
(define-alias shape "std::variant<foo::point, foo::circle>")
(define-alias raw_shape (!variant 'foo::point 'foo::circle))
(define-alias numbers "std::unordered_map<int, int>")

(define-fn get_x ((P : point)) -> ('int)
  (return (get (lift-store P) '.x)))

; // Pass a struct named by its C++ name to a parameter of its type.
; // CHECK-LABEL: func.func private @"::foo::get_x_by_name"
; // CHECK-SAME: (%arg0: !nbdl.struct<@"::foo::point", cpp>)
; // CHECK: "nbdl.visit"({{%[0-9]+}}, %arg0)
(define-fn get_x_by_name ((P : 'foo::point)) -> ('int)
  (return (visit get_x P)))

(define-fn set_x ((P : (& point)) (X : 'int)) -> ()
  (assign! (get (lift-store P) '.x) X)
  (return))

; // Keep the qualifiers of a C++ name.
; // CHECK-LABEL: func.func private @"::foo::set_x_by_name"
; // CHECK-SAME: (%arg0: !nbdl.qual<!nbdl.struct<@"::foo::point", cpp>, lvalue_ref>
(define-fn set_x_by_name ((P : (!cpp "foo::point&")) (X : 'int)) -> ()
  (visit set_x (mut! P) X)
  (return))

; // CHECK-LABEL: func.func private @"::foo::match_by_struct"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn match_by_struct ((P : 'foo::point)) -> ('int)
  (match (lift-store P)
    (point => (lambda (P) (return (get P '.y))))))

; // CHECK-LABEL: func.func private @"::foo::match_by_name"
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.return"
(define-fn match_by_name ((P : point)) -> ('int)
  (match (lift-store P)
    ('foo::point => (lambda (P) (return (get P '.y))))))

; // Infer the alternative that a named overload leaves for the last one.
; // CHECK-LABEL: func.func private @"::foo::match_shape"
; // CHECK: ^bb0(%{{.*}}: !nbdl.store<!nbdl.struct<@"::foo::point", cpp>>):
; // CHECK: ^bb0(%{{.*}}: !nbdl.store<!nbdl.struct<@"::foo::circle", cpp>>):
; // CHECK-NOT: ^bb0
; // CHECK-LABEL: func.func private @"::foo::match_raw_shape"
(define-fn match_shape ((S : "std::variant<foo::point, foo::circle>")
                        (Sink : 'foo::int_sink)) -> ()
  (match (lift-store S)
    ('foo::point => (lambda (P) (visit Sink (get P '.x))))
    (else => (lambda (C) (visit Sink (get C '.r)))))
  (return))

; // Map the alternatives of a C++ variant.
(define-fn match_raw_shape ((S : "nbdl::raw_variant<foo::point, foo::circle>")
                            (Sink : 'foo::int_sink)) -> ()
  (match (lift-store S)
    (point => (lambda (P) (visit Sink (get P '.x))))
    (circle => (lambda (C) (visit Sink (get C '.r)))))
  (return))

; // Match with a key on an alias named by its C++ name.
; // CHECK-LABEL: func.func private @"::foo::get_number"
; // CHECK-SAME: (%arg0: !nbdl.struct<@"::foo::numbers", cpp>
; // CHECK: "nbdl.match"
(define-fn get_number ((N : 'foo::numbers) (K : 'int)
                       (Sink : 'foo::int_sink)) -> ()
  (match (get (lift-store N) (lift-store K))
    ('int => (lambda (X) (visit Sink X)))
    (else => (lambda (X) (visit Sink 0))))
  (return))

; // Map the result of a C++ function.
; // CHECK-LABEL: func.func private @"::foo::return_from_cpp"
; // CHECK: -> !nbdl.struct<@"::foo::point", cpp>
; // CHECK: "nbdl.return"
(define-fn return_from_cpp ((P : point)) -> (point)
  (return (visit 'foo::identity P)))

; // Map the type of a C++ expression.
; // CHECK-LABEL: func.func private @"::foo::return_constexpr"
; // CHECK: "nbdl.constexpr"
; // CHECK-SAME: -> !nbdl.struct<@"::foo::circle", cpp>
(define-fn return_constexpr () -> (circle)
  (return '|foo::circle(7)|))

; // Map the result of a sfinae visit.
(define-fn get_x_if_valid ((P : point) (Sink : 'foo::int_sink)) -> ()
  (match-cond
    ((sfinae-visit 'foo::identity P)
     => (lambda (Q) (visit Sink (visit get_x Q))))
    (else (visit Sink 0)))
  (return))

; // Notify the listeners of a context named by its C++ name.
(define-match-fn on_ping (Count Msg)
  (visit 'foo::increment (mut! Count)))
(define-context app ()
  (member: '.pings 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
                          (listen 'foo::ping Self on_ping)))))
(define-fn send_ping ((App : (!cpp "foo::app&")) (Msg : 'foo::ping)) -> ()
  (notify (lift-store App) (lift-store Msg))
  (return))

(write-nbdl-module (finalize-module))
}

} // namespace foo
} // namespace

int main() {
  foo::point P(3, 4);
  SCHIR_ASSERT(foo::get_x_by_name(P) == 3);
  foo::set_x_by_name(P, 5);
  SCHIR_ASSERT(P.x == 5);
  SCHIR_ASSERT(foo::match_by_struct(P) == 4);
  SCHIR_ASSERT(foo::match_by_name(P) == 4);
  SCHIR_ASSERT(foo::return_from_cpp(P).y == 4);
  SCHIR_ASSERT(foo::return_constexpr().r == 7);

  int Result = 0;
  auto Sink = foo::int_sink{&Result};
  foo::match_shape(foo::circle(6), Sink);
  SCHIR_ASSERT(Result == 6);
  foo::match_raw_shape(nbdl::raw_variant<foo::point, foo::circle>(P), Sink);
  SCHIR_ASSERT(Result == 5);
  foo::get_number(foo::numbers(std::unordered_map<int, int>{{1, 8}}), 1, Sink);
  SCHIR_ASSERT(Result == 8);
  foo::get_x_if_valid(P, Sink);
  SCHIR_ASSERT(Result == 5);

  foo::app App;
  foo::send_ping(App, foo::ping{});
  SCHIR_ASSERT(App.pings == 1);
}

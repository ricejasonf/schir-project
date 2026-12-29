// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

// Check that a loop is simplified once no callee within it may
// become a match-fn or closure.

namespace {
namespace foo {
struct adder {
  int value;

  int operator()(int X) const { return value + X; }
};

struct make_adder {
  adder operator()(int X) const { return {X}; }
};

struct holder {
  adder fn;
};

struct box {
  int value;
};

struct int_sink {
  int* dest;

  void operator()(int X) const { *dest = X; }
};

struct key {};

struct empty {};

// Define a function in a module that is finalized before its use.
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp add_two)
(define-fn add_two ((X : 'int)) -> ('int)
  (return (visit '|std::plus<int>{}| X '|int{2}|)))
(finalize-module)
}

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp visit_result get_result matched_callee
            match_if_callee match_each_callee composed_callee boxed
            count_relay count_closure
            imported_callee imported_callee_closure composed_name)

(define-match-fn call_with (F X Fn)
  (visit Fn (visit F X)))

; // Visit the result of a visit on a parameter.
; // CHECK-LABEL: func.func private @"::foo::visit_result"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn visit_result (F X Fn)
  (visit call_with (visit F X) X Fn))

; // Visit a member of a parameter.
; // CHECK-LABEL: func.func private @"::foo::get_result"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn get_result (Store X Fn)
  (visit call_with (get Store '.fn) X Fn))

; // Visit an alternative of a parameter.
; // CHECK-LABEL: func.func private @"::foo::matched_callee"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn matched_callee (Store X Fn)
  (match Store
    (else => (lambda (F) (visit call_with F X Fn)))))

; // Visit the value of a condition.
; // CHECK-LABEL: func.func private @"::foo::match_if_callee"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn match_if_callee (F X Fn)
  (match-cond
    ((visit F X) => (lambda (V) (visit call_with F V Fn)))
    (else (visit Fn X))))

; // Visit each element of a parameter.
; // CHECK-LABEL: func.func private @"::foo::match_each_callee"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn match_each_callee (Range X Fn)
  (match-each Range
    (lambda (F) (visit call_with F X Fn))))

; // Visit a member of a composed store with a key that is not inferred.
; // CHECK-LABEL: func.func private @"::foo::composed_callee"
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: nbdl.define_match_fn
(define-match-fn composed_callee (Store Key F X Fn)
  (match (get (store-compose Key F Store) Key)
    (else => (lambda (G) (visit call_with G X Fn)))))

(define-match-fn yield_int (F X Fn)
  (visit Fn (construct 'int (visit F X))))

; // Visit a match-fn to initialize a member from a parameter.
; // CHECK-LABEL: "nbdl.define_struct"() <{cpp, sym_name = "::foo::boxed", sym_visibility = "private"}>
; // CHECK-NOT: "nbdl.loop"
; // CHECK-LABEL: @step(
(define-struct boxed (F X)
  (member: '.value !auto
    (init-args: (extract (yield) (visit yield_int F X yield)))))

; // Relay to a function that may visit relay.
(define-match-fn relay (N K Fn)
  (visit K N Fn))

(define-match-fn step (N Fn)
  (match-if (visit '|std::equal_to<int>{}| N '|int{0}|)
    (visit Fn N)
    (visit relay (visit '|std::minus<int>{}| N '|int{1}|) step Fn)))

; // Keep the loop of a callee that visits a parameter of the match-fn.
; // CHECK-LABEL: @start_relay(
; // CHECK: "nbdl.loop"(%arg0, %arg1, %arg2) <{fn = @relay}>
(define-match-fn start_relay (N K Fn)
  (visit relay N K Fn))

; // CHECK-LABEL: func.func private @"::foo::count_relay"
; // CHECK: "nbdl.loop"({{%[0-9]+}}) <{fn = @relay}>
; // CHECK-NOT: "nbdl.loop"
; // CHECK: "nbdl.continue"({{%[0-9]+}}) <{fn = @relay}>
(define-match-fn count_relay (N Fn)
  (visit start_relay N step Fn))

; // Pass a closure unchanged through the loop of another function.
(define-match-fn count_inner (N K Fn)
  (match-if (visit '|std::less<int>{}| N '|int{0}|)
    (visit Fn N)
    (visit count_outer (visit '|std::minus<int>{}| N '|int{1}|) K Fn)))

(define-match-fn count_outer (N K Fn)
  (match-if (visit '|std::equal_to<int>{}| N '|int{0}|)
    (visit K N)
    (visit count_inner N K Fn)))

; // CHECK-LABEL: func.func private @"::foo::count_closure"
; // CHECK-NOT: "nbdl.closure"
; // CHECK: "nbdl.loop"({{%[0-9]+}}) <{fn = @count_outer}>
; // CHECK-NOT: "nbdl.loop"
; // CHECK: "nbdl.continue"({{%[0-9]+}}) <{fn = @count_outer}>
(define-match-fn count_closure (N Fn)
  (visit count_outer N (match-fn (X) (visit Fn X)) Fn))

(define-match-fn finish (X Fn)
  (visit Fn X))

(define-match-fn count_with (F N K Fn)
  (match-if (visit '|std::equal_to<int>{}| N '|int{0}|)
    (visit K (visit F N) Fn)
    (visit count_with F (visit '|std::minus<int>{}| N '|int{1}|) K Fn)))

; // Do not carry the name of a function from another module.
; // CHECK-LABEL: func.func private @"::foo::imported_callee"
; // CHECK: "nbdl.loop"({{%[0-9]+}}) <{fn = @count_with}>
; // CHECK-NOT: "nbdl.loop"
; // CHECK: "nbdl.continue"({{%[0-9]+}}) <{fn = @count_with}>
(define-match-fn imported_callee (N Fn)
  (visit count_with add_two N finish Fn))

; // Do not carry a closure with the name of a function.
; // CHECK-LABEL: func.func private @"::foo::imported_callee_closure"
; // CHECK-NOT: "nbdl.closure"
; // CHECK: "nbdl.loop"({{%[0-9]+}}) <{fn = @count_with}>
; // CHECK: "nbdl.continue"({{%[0-9]+}}) <{fn = @count_with}>
(define-match-fn imported_callee_closure (N Fn)
  (visit count_with add_two N (match-fn (X K) (visit K X)) Fn))

(define-match-fn call_composed (Store Key F X Fn)
  (match (get (store-compose Key F Store) Key)
    (else => (lambda (G) (visit count_with G X finish Fn)))))

; // Visit a function name from a composed store.
; // CHECK-LABEL: func.func private @"::foo::composed_name"
; // CHECK: "nbdl.loop"({{%[0-9]+}}) <{fn = @count_with}>
; // CHECK-NOT: "nbdl.loop"
; // CHECK: "nbdl.continue"({{%[0-9]+}}) <{fn = @count_with}>
(define-match-fn composed_name (Store Key X Fn)
  (visit call_composed Store Key add_two X Fn))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  int Result = 0;
  foo::int_sink Sink{&Result};
  foo::adder Add{2};

  foo::visit_result(foo::make_adder{}, 3, Sink);
  SCHIR_ASSERT(Result == 6);
  foo::get_result(foo::holder{Add}, 5, Sink);
  SCHIR_ASSERT(Result == 7);
  foo::matched_callee(Add, 7, Sink);
  SCHIR_ASSERT(Result == 9);
  foo::match_if_callee(Add, 1, Sink);
  SCHIR_ASSERT(Result == 5);
  foo::adder Adders[] = {{1}, {5}};
  foo::match_each_callee(Adders, 5, Sink);
  SCHIR_ASSERT(Result == 10);
  SCHIR_ASSERT(foo::boxed(Add, 6).value == 8);
  Result = 1;
  foo::count_relay(4, Sink);
  SCHIR_ASSERT(Result == 0);
  Result = 1;
  foo::count_closure(4, Sink);
  SCHIR_ASSERT(Result == 0);
  foo::imported_callee(4, Sink);
  SCHIR_ASSERT(Result == 2);
  Result = 0;
  foo::imported_callee_closure(4, Sink);
  SCHIR_ASSERT(Result == 2);
  Result = 0;
  foo::composed_name(foo::empty{}, foo::key{}, 4, Sink);
  SCHIR_ASSERT(Result == 2);
}

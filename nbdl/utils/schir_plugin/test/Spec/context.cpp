// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t
// RUN: %t

//
// Copyright Jason Rice 2025
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <concepts>
#include <memory>
#include <string>
#include <type_traits>

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context)
          (only (schir base) cons current-source-loc list map source-loc))

  (export-cpp
    point
    my_context
    procedural_context
    set_foo
    counter_context
    make_counter_context
    remake_counter_context)

  (define-struct point ()
    (member: '.x 'int (init-args: 1))
    (member: '.y 'int (init-args: 2)))

  (define-context my_context (arg1 arg2 arg3)
    (member: '.foo 'int (init-args: 42))
    (member: '.bar 'std::string (init-args: "initial string value"))
    (member: '.baz 'int (init-args: arg1))
    (member: '.boo 'std::string (init-args: arg2))
    ; // Forward a move-only formal.
    (member: '.ptr "std::unique_ptr<int>" (init-args: arg3))
    ; // Construct a member without init args.
    (member: '.point point (init-args:)))

  ; // Declare members of a stable struct from a procedure.
  (define (counter-members . Keys)
    (map (lambda (Key) (list Key (construct 'int 0) (source-loc Key))) Keys))

  (define procedural_context
    (make-stable-struct
      (current-source-loc)
      'procedural_context
      (list !nbdl.unknown)
      (lambda (Self Value)
        ; // Bind a local name that is not a member.
        (define Key '.local_key)
        (cons (list Key (construct 'int Value) (source-loc Key))
              (counter-members '.count_a '.count_b)))))

  ; // Refer to a context by its name.
  (define-fn set_foo ((Ctx : (& my_context)) (Value : 'int)) -> ()
    (assign! (get (lift-store Ctx) '.foo) Value)
    (return))

  (define-context counter_context ()
    (member: '.count 'int (init-args: 3)))

  ; // Return a constructed context without copying or moving it.
  (define-fn make_counter_context () -> (counter_context)
    (return (construct counter_context)))

  ; // Return a context from a visit without copying or moving it.
  (define-fn remake_counter_context () -> (counter_context)
    (return (visit make_counter_context)))

  (finalize-module)
}
}  // namespace foo
}  // namespace

// Do not copy or move a context.
static_assert(!std::is_copy_constructible_v<foo::my_context>);
static_assert(!std::is_move_constructible_v<foo::my_context>);
static_assert(!std::is_copy_assignable_v<foo::my_context>);
static_assert(!std::is_move_assignable_v<foo::my_context>);
static_assert(std::is_copy_constructible_v<foo::point>);

int main() {
  std::string boo = "this is a boo";
  auto ctx = foo::my_context(5, std::move(boo), std::make_unique<int>(3));
  SCHIR_ASSERT(ctx.foo == 42);
  SCHIR_ASSERT(ctx.bar == std::string("initial string value"));
  SCHIR_ASSERT(ctx.baz == 5);
  SCHIR_ASSERT(ctx.boo == std::string("this is a boo"));
  SCHIR_ASSERT(*ctx.ptr == 3);
  SCHIR_ASSERT(ctx.point.x == 1);
  SCHIR_ASSERT(ctx.point.y == 2);

  foo::procedural_context procedural(7);
  SCHIR_ASSERT(procedural.local_key == 7);
  SCHIR_ASSERT(procedural.count_a == 0);
  SCHIR_ASSERT(procedural.count_b == 0);
  static_assert(!std::is_copy_constructible_v<foo::procedural_context>);

  static_assert(std::same_as<decltype(foo::set_foo),
                             void(foo::my_context&, int)>);
  foo::set_foo(ctx, 43);
  SCHIR_ASSERT(ctx.foo == 43);

  foo::counter_context const& counter = foo::make_counter_context();
  SCHIR_ASSERT(counter.count == 3);
  foo::counter_context const& recounter = foo::remake_counter_context();
  SCHIR_ASSERT(recounter.count == 3);
}

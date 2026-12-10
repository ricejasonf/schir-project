//
// Copyright Jason Rice 2025
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>
#include <catch.hpp>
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
    procedural_context)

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

  (finalize-module)
}
}  // namespace foo
}  // namespace

// Do not copy or move a context.
static_assert(!std::is_copy_constructible_v<foo::my_context>);
static_assert(!std::is_move_constructible_v<foo::my_context>);
static_assert(!std::is_copy_constructible_v<foo::procedural_context>);
static_assert(std::is_copy_constructible_v<foo::point>);

TEST_CASE("Construct context", "[spec][context]") {
  std::string boo = "this is a boo";
  foo::my_context ctx(5, std::move(boo), std::make_unique<int>(3));
  CHECK(ctx.foo == 42);
  CHECK(ctx.bar == std::string("initial string value"));
  CHECK(ctx.baz == 5);
  CHECK(ctx.boo == std::string("this is a boo"));
  CHECK(*ctx.ptr == 3);
  CHECK(ctx.point.x == 1);
  CHECK(ctx.point.y == 2);
}

TEST_CASE("Construct procedural context", "[spec][context]") {
  foo::procedural_context ctx(7);
  CHECK(ctx.local_key == 7);
  CHECK(ctx.count_a == 0);
  CHECK(ctx.count_b == 0);
}

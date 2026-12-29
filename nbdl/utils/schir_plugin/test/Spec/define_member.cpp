// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t
// RUN: %t

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <concepts>
#include <functional>
#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>

namespace {
namespace foo {
using int_or_text = nbdl::variant<int, std::string>;

struct ping { };

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};

struct set_t {
  template <typename T, typename U>
  void operator()(T& Dest, U const& Src) const { Dest = Src; }
};
inline constexpr set_t set{};

struct to_long_t {
  long operator()(int X) const { return X; }
};
inline constexpr to_long_t to_long{};
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context))

  (export-cpp basic read_inner chain unselected copied listening send_ping
              returned)

  ; // Get a member before its definition.
  (define-match-fn add_inner (Ctx)
    (visit 'foo::set (mut! (get Ctx '.inner)) 7)
    (define-member Ctx '.inner 'int (init-args: 5)))

  ; // Define a member in each of several nested bodies.
  (define-match-fn add_outer (Self Ctx)
    (define-member Ctx '.outer 'long (init-args: 0))
    (visit 'foo::set (mut! (get Ctx '.outer)) Self)
    (visit add_inner Ctx)
    (visit (match-fn (Ctx)
             (define-member Ctx '.in_closure 'std::string (init-args: "text")))
           Ctx)
    ; // Define the same member again.
    (visit add_inner Ctx))

  (define-struct basic ()
    (member: '.a 'int (init-args: 3) (init-store: add_outer)))

  ; // Get a member that another function defines.
  (define-fn read_inner ((S : (& basic))) -> ('int)
    (return (get (lift-store S) '.inner)))

  ; // Select the clause that defines each member with the type of the
  ; // previous member.
  (define-match-fn add_d (C Ctx)
    (match C
      ('long => (lambda (_) (define-member Ctx '.d 'int (init-args: 9))))
      (else => (lambda (_) (define-member Ctx '.wrong 'int (init-args: 0))))))

  (define-match-fn add_c (B Ctx)
    (match B
      ('int => (lambda (_)
        (define-member Ctx '.c 'int (init-args: 4))
        (visit add_d (visit 'foo::to_long (get Ctx '.c)) Ctx)))
      (else => (lambda (_) (define-member Ctx '.wrong 'int (init-args: 0))))))

  (define-context chain ()
    (member: '.a 'int (init-args: 3)
             (init-store: (lambda (Self Ctx)
                            (visit add_c (get Ctx '.b) Ctx)
                            (define-member Ctx '.b 'int (init-args: 1))
                            (visit 'foo::set (mut! (get Ctx '.d)) 11)))))

  ; // Define members in clauses that inference removes.
  (define-match-fn add_selected (V Ctx)
    (match V
      ('long => (lambda (_)
        (define-member Ctx '.wrong 'int (init-args: 0))))
      ('int => (lambda (V)
        (define-member Ctx '.right 'int (init-args: 1))
        (match V
          ('int => (lambda (_)
            (define-member Ctx '.nested 'int (init-args: 2))))
          ('long => (lambda (_)
            (define-member Ctx '.wrong 'int (init-args: 0)))))))))

  ; // Define members in clauses that are selected at run time.
  (define-context unselected ()
    (member: '.value 'foo::int_or_text (init-args: 3))
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
      (visit add_selected Self Ctx)
      (match (get Ctx '.value)
        ('int => (lambda (V)
          (define-member Ctx '.number 'int (init-args: 1))
          (visit 'foo::set (mut! (get Ctx '.number)) V)))
        ('std::string => (lambda (V)
          (define-member Ctx '.text 'std::string (init-args: "none"))
          (visit 'foo::set (mut! (get Ctx '.text)) V)))
        (else => noop))))))

  ; // Define a member in an else that covers more than one alternative.
  (define-context copied ()
    (member: '.value 'foo::int_or_text (init-args: 3))
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
      (match (get Ctx '.value)
        (else => (lambda (V)
          (define-member Ctx '.count 'int (init-args: 1))
          (visit 'foo::increment (mut! (get Ctx '.count)))
          ; // Remove a clause from every copy.
          (match V
            ('long => (lambda (_)
              (define-member Ctx '.wrong 'int (init-args: 0))))
            ('int => noop)
            ('std::string => noop)
            ('nbdl::unresolved => noop)))))))))

  ; // Use the path that define-member returns, also after a match.
  (define-match-fn add_returned (Ctx)
    (define Count (define-member Ctx '.count 'int (init-args: 1)))
    (visit 'foo::increment (mut! Count))
    (match Count
      ('int => (lambda (_)
        (define Nested (define-member Ctx '.nested 'int (init-args: 5)))
        (visit 'foo::increment (mut! Nested)))))
    (visit 'foo::increment (mut! Count)))

  ; // Define members as operands, also after an operand that is matched.
  (define-match-fn add_operands (Ctx)
    (visit 'foo::set
           (mut! (define-member Ctx '.dest 'int (init-args: 0)))
           (define-member Ctx '.src 'int (init-args: 4)))
    (visit 'foo::set
           (mut! (get Ctx '.src))
           (get (define-member Ctx '.other 'int (init-args: 6)))))

  ; // Define a member on the root of a member.
  (define-match-fn add_to_root (Self)
    (define Total (define-member (get-root Self) '.total 'int (init-args: 7)))
    (visit 'foo::increment (mut! Total)))

  ; // Define a member in a loop.
  (define-match-fn add_recursive (N Ctx)
    (define Looped (define-member Ctx '.looped 'int (init-args: 0)))
    (visit 'foo::increment (mut! Looped))
    (match-if (visit '|std::equal_to<int>{}| N '|int{0}|)
      (visit 'foo::increment (mut! Looped))
      (visit add_recursive (visit '|std::minus<int>{}| N '|int{1}|) Ctx)))

  (define-context returned ()
    (member: '.a 'int (init-args: 2)
             (init-store: (lambda (Self Ctx)
                            (visit add_returned Ctx)
                            (visit add_operands Ctx)
                            (visit add_recursive Self Ctx)
                            (visit add_to_root Self)))))

  (define-match-fn on_ping (Count Msg)
    (visit 'foo::increment (mut! Count)))

  ; // Listen on a member that a hook defines.
  (define-context listening ()
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
                            (define-member Ctx '.pings 'int (init-args: 0))
                            (listen 'foo::ping (get Ctx '.pings) on_ping)))))

  (define-fn send_ping ((App : (& listening)) (Msg : 'foo::ping)) -> ()
    (notify (lift-store App) (lift-store Msg))
    (return))

  (finalize-module)
}
}  // namespace foo
}  // namespace

template <typename T>
concept has_wrong = requires (T X) { X.wrong; };

int main() {
  foo::basic Basic;
  static_assert(std::same_as<decltype(Basic.outer), long>);
  SCHIR_ASSERT(Basic.a == 3);
  SCHIR_ASSERT(Basic.outer == 3);
  SCHIR_ASSERT(Basic.inner == 7);
  SCHIR_ASSERT(Basic.in_closure == "text");
  SCHIR_ASSERT(foo::read_inner(Basic) == 7);

  foo::chain Chain;
  static_assert(!has_wrong<foo::chain>);
  SCHIR_ASSERT(Chain.b == 1);
  SCHIR_ASSERT(Chain.c == 4);
  SCHIR_ASSERT(Chain.d == 11);

  foo::unselected Unselected;
  static_assert(!has_wrong<foo::unselected>);
  SCHIR_ASSERT(Unselected.right == 1);
  SCHIR_ASSERT(Unselected.nested == 2);
  SCHIR_ASSERT(Unselected.number == 3);
  SCHIR_ASSERT(Unselected.text == "none");

  foo::copied Copied;
  static_assert(!has_wrong<foo::copied>);
  SCHIR_ASSERT(Copied.count == 2);

  foo::returned Returned;
  SCHIR_ASSERT(Returned.count == 3);
  SCHIR_ASSERT(Returned.nested == 6);
  SCHIR_ASSERT(Returned.total == 8);
  SCHIR_ASSERT(Returned.looped == 4);
  SCHIR_ASSERT(Returned.dest == 4);
  SCHIR_ASSERT(Returned.src == 6);

  foo::listening Listening;
  foo::send_ping(Listening, foo::ping{});
  foo::send_ping(Listening, foo::ping{});
  SCHIR_ASSERT(Listening.pings == 2);
}

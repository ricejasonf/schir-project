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
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context))

  (export-cpp by_procedure by_match_fn by_else by_type shared listening
              send_ping)

  ; // Define a member in each call of a procedure.
  (define (add_count Ctx Init)
    (define Count
      (define-member Ctx (distinct-member-name) 'int (init-args: Init)))
    (visit 'foo::increment (mut! Count))
    Count)

  (define-context by_procedure ()
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
                            (define First (add_count Ctx 10))
                            (add_count Ctx 20)
                            (visit 'foo::increment (mut! First))))))

  ; // Define a member in each visit of a match-fn.
  (define-match-fn add_value (Value Ctx)
    (define Member
      (define-member Ctx (distinct-member-name) 'int (init-args: 0)))
    (visit 'foo::set (mut! Member) Value)
    (visit 'foo::increment (mut! Member)))

  (define-context by_match_fn ()
    (member: '.a 'int (init-args: 5)
             (init-store: (lambda (Self Ctx)
                            (visit add_value Self Ctx)
                            (visit add_value '|int{7}| Ctx)))))

  ; // Define a member for each alternative that an else covers.
  (define-context by_else ()
    (member: '.value 'foo::int_or_text (init-args: 3))
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
      (match (get Ctx '.value)
        (else => (lambda (_) (add_count Ctx 10))))))))

  ; // Define a member with the type of the alternative.
  (define-context by_type (Value)
    (member: '.value 'foo::int_or_text (init-args: Value))
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
      (match (get Ctx '.value)
        (else => (lambda (V)
          (define Key (distinct-member-name))
          (match V
            ('int => (lambda (V)
              (define-member Ctx Key 'int (init-args: 1))
              (visit 'foo::set (mut! (get Ctx Key)) V)))
            ('std::string => (lambda (V)
              (define-member Ctx Key 'std::string (init-args: "none"))
              (visit 'foo::set (mut! (get Ctx Key)) V)))
            (else => noop)))))))))

  ; // Define one member for all of the alternatives.
  (define-context shared ()
    (member: '.value 'foo::int_or_text (init-args: 3))
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
      (define Count (add_count Ctx 10))
      (match (get Ctx '.value)
        (else => (lambda (_) (visit 'foo::increment (mut! Count)))))))))

  ; // Listen on each member.
  (define-match-fn on_ping (Count Msg)
    (visit 'foo::increment (mut! Count)))

  (define-match-fn add_listener (Ctx)
    (define Count (add_count Ctx 30))
    (listen 'foo::ping Count on_ping))

  (define-context listening ()
    (member: '.a 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
                            (define First (add_count Ctx 10))
                            (define Second (add_count Ctx 20))
                            (listen 'foo::ping First on_ping)
                            (listen 'foo::ping Second on_ping)
                            (visit add_listener Ctx)
                            (visit add_listener Ctx)))))

  (define-fn send_ping ((App : (& listening)) (Msg : 'foo::ping)) -> ()
    (notify (lift-store App) (lift-store Msg))
    (return))

  (finalize-module)
}
}  // namespace foo
}  // namespace

// Count the members of type T that are equal to Value.
template <typename T, typename S>
int count_members(S const& Object, T const& Value) {
  auto const& [...Xs] = Object;
  auto Equals = [&]<typename U>(U const& X) -> int {
    if constexpr (std::same_as<T, U>)
      return X == Value;
    else
      return 0;
  };
  return (0 + ... + Equals(Xs));
}

// Get the number of members.
template <typename S>
int size(S const& Object) {
  auto const& [...Xs] = Object;
  return sizeof...(Xs);
}

int main() {
  foo::by_procedure ByProcedure;
  SCHIR_ASSERT(size(ByProcedure) == 3);
  SCHIR_ASSERT(count_members(ByProcedure, 12) == 1);
  SCHIR_ASSERT(count_members(ByProcedure, 21) == 1);

  foo::by_match_fn ByMatchFn;
  SCHIR_ASSERT(size(ByMatchFn) == 3);
  SCHIR_ASSERT(count_members(ByMatchFn, 6) == 1);
  SCHIR_ASSERT(count_members(ByMatchFn, 8) == 1);

  // Expect a member for nbdl::unresolved too.
  foo::by_else ByElse;
  SCHIR_ASSERT(size(ByElse) == 5);
  SCHIR_ASSERT(count_members(ByElse, 11) == 1);
  SCHIR_ASSERT(count_members(ByElse, 10) == 2);

  foo::by_type ByInt(3);
  SCHIR_ASSERT(size(ByInt) == 4);
  SCHIR_ASSERT(count_members(ByInt, 3) == 1);
  SCHIR_ASSERT(count_members(ByInt, std::string("none")) == 1);
  foo::by_type ByText(std::string("text"));
  SCHIR_ASSERT(count_members(ByText, 1) == 1);
  SCHIR_ASSERT(count_members(ByText, std::string("text")) == 1);

  foo::shared Shared;
  SCHIR_ASSERT(size(Shared) == 3);
  SCHIR_ASSERT(count_members(Shared, 12) == 1);

  foo::listening Listening;
  SCHIR_ASSERT(size(Listening) == 5);
  foo::send_ping(Listening, foo::ping{});
  foo::send_ping(Listening, foo::ping{});
  SCHIR_ASSERT(count_members(Listening, 13) == 1);
  SCHIR_ASSERT(count_members(Listening, 23) == 1);
  SCHIR_ASSERT(count_members(Listening, 33) == 2);
}

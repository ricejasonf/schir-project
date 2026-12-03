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

#include <nbdl/ext/std/unordered_map.hpp>
#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>
#include <unordered_map>

namespace {
namespace foo {
using names_map = std::unordered_map<int, std::string>;

inline constexpr struct message_key_t { } message_key;
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec))

  (export-cpp
    inner
    outer
    message
    set_count_from_member
    set_count_from_match
    set_count_from_message
    set_name_from_message
    set_count_from_composite
    set_count_in_loop)

  (define foo::message_key 'foo::message_key)

  (define-struct inner ()
    (member: '.value 'int (init-args: 3)))

  (define-struct outer ()
    (member: '.inner inner (init-args:))
    (member: '.names 'foo::names_map (init-args:))
    (member: '.count 'int (init-args: 0)))

  (define-struct message (Id Value)
    (member: '.id 'int (init-args: Id))
    (member: '.value 'int (init-args: Value)))

  ; // Get the root of a nested member.
  (define-match-fn set_count_from_member (Outer)
    (assign! (get (get-root (get Outer '.inner '.value)) '.count)
             (get Outer '.inner '.value)))

  ; // Get the root of an element matched with a key and of a unit match.
  (define-match-fn set_count_from_match (Outer Key)
    (match (get Outer '.names)
      (else => (lambda (Names)
        (match (get Names Key)
          ('std::string => (lambda (Name)
            (assign! (get (get-root Name) '.count) 1)))
          (else => (lambda (Miss)
            (assign! (get (get-root Miss) '.count) 2))))))))

  ; // Get the root of each operand of a store-compose through its keys.
  (define-match-fn set_count_from_message (Outer Msg)
    (visit
      (lambda (Root)
        (assign! (get (get-root (get Root '.inner '.value)) '.count)
                 (get (get-root (get Root foo::message_key '.value))
                      '.value)))
      (store-compose foo::message_key Msg Outer)))

  ; // Get the root of the message member as the message.
  (define-match-fn set_name_from_message (Outer Msg)
    (visit
      (lambda (Root)
        (match (get Root '.names (get Root foo::message_key '.id))
          ('std::string => (lambda (Name)
            (assign! Name "found")
            (assign! (get Root '.count)
                     (get (get-root (get Root foo::message_key))
                          '.value))))
          (else => noop)))
      (store-compose foo::message_key Msg Outer)))

  ; // Get the root of a store-compose as the root of its rhs.
  (define-match-fn set_count_from_composite (Outer Msg)
    (visit
      (lambda (Root)
        (assign! (get (get-root Root) '.count)
                 (get Root foo::message_key '.value)))
      (store-compose foo::message_key Msg (get Outer '.inner))))

  ; // Get the root and the parent of a store that every recursive visit
  ; // passes unchanged.
  (define-match-fn count_down_to_root (Outer)
    (match-if (visit '|std::equal_to<int>{}| (get Outer '.count) '|int{0}|)
      (assign! (get (get-root (get Outer '.inner '.value)) '.count)
               (get (get-parent (get Outer '.inner '.value)) '.value))
      (visit (lambda ()
               (assign! (get Outer '.count)
                        (visit '|std::minus<int>{}| (get Outer '.count)
                               '|int{1}|))
               (visit count_down_to_root Outer)))))
  (define-match-fn set_count_in_loop (Outer)
    (visit count_down_to_root Outer))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::outer o;
  foo::set_count_from_member(o);
  SCHIR_ASSERT(o.count == 3);

  o.names = {{1, "one"}};
  foo::set_count_from_match(o, 1);
  SCHIR_ASSERT(o.count == 1);
  foo::set_count_from_match(o, 2);
  SCHIR_ASSERT(o.count == 2);

  foo::set_count_from_message(o, foo::message(1, 42));
  SCHIR_ASSERT(o.count == 42);

  foo::set_name_from_message(o, foo::message(1, 7));
  SCHIR_ASSERT(o.names[1] == "found");
  SCHIR_ASSERT(o.count == 7);

  foo::set_count_from_composite(o, foo::message(1, 9));
  SCHIR_ASSERT(o.count == 9);

  o.count = 4;
  o.inner.value = 5;
  foo::set_count_in_loop(o);
  SCHIR_ASSERT(o.count == 5);
}

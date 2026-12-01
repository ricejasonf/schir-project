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
#include <utility>
#include <variant>

namespace {
namespace foo {
using rooms_map = std::unordered_map<int, std::string>;

// Key a message composed onto the context.
inline constexpr struct message_key_t { } message_key;
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context))

  (export-cpp
    reset_count
    select_room
    path_data
    rename_room
    topic
    set_topic
    message
    chat_app
    send_message)

  (define foo::message_key 'foo::message_key)

  ; // Define a command with no members.
  (define-struct reset_count ())

  ; // Define a command with one member.
  (define-struct select_room (Id)
    (member: '.room_id 'int (init-args: Id)))

  ; // Define a message with path data and a payload.
  (define-struct path_data (Id)
    (member: '.room_id 'int (init-args: Id)))

  (define-struct rename_room (Id Name)
    (member: '.path_data path_data (init-args: Id))
    (member: '.payload 'std::string (init-args: Name)))

  ; // Define a message with a struct payload.
  (define-struct topic (Text Pinned)
    (member: '.text 'std::string (init-args: Text))
    (member: '.pinned 'bool (init-args: Pinned)))

  (define-struct set_topic (Text Pinned)
    (member: '.payload topic (init-args: Text Pinned)))

  (define-alias message
    (!variant 'std::monostate reset_count select_room rename_room set_topic))

  (define-context chat_app ()
    (define-member '.count 'int 5)
    (define-member '.selected 'int 0)
    (define-member '.rooms 'foo::rooms_map)
    (define-member '.topic topic "" 'false))

  ; // Dispatch a message that is not a variant.
  (define (dispatch Ctx Msg)
    (match Msg
      (reset_count => (lambda (M)
        (assign! (get Ctx '.count) 0)))
      (select_room => (lambda (M)
        (assign! (get Ctx '.selected) (get M '.room_id))))
      (rename_room => (lambda (M)
        ; // Compose the message onto a reference to the context.
        (visit
          (lambda (Root)
            (match (get Root '.rooms
                        (get Root foo::message_key '.path_data '.room_id))
              ('std::string => (lambda (Name)
                (assign! Name (get Root foo::message_key '.payload))))
              (else => noop)))
          (store-compose foo::message_key M
                         (lift-store (visit 'std::ref (mut! Ctx)))))))
      (set_topic => (lambda (M)
        (assign! (get Ctx '.topic) (get M '.payload))))
      (else => noop)))

  ; // Unwrap the message variant before dispatch.
  (define-match-fn send_message (Ctx Msg)
    (match Msg
      (message => (lambda (V)
        (dispatch Ctx (get V 'nbdl::variant_value))))
      (else => (lambda (M) (dispatch Ctx M)))))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::chat_app ctx;
  ctx.rooms = {{1, "lobby"}, {2, "games"}};

  // Send each message type directly.
  foo::send_message(ctx, foo::reset_count{});
  SCHIR_ASSERT(ctx.count == 0);

  foo::send_message(ctx, foo::select_room(2));
  SCHIR_ASSERT(ctx.selected == 2);

  foo::send_message(ctx, foo::rename_room(1, std::string("hall")));
  SCHIR_ASSERT(ctx.rooms[1] == "hall");
  SCHIR_ASSERT(ctx.rooms[2] == "games");

  // Miss a room that does not exist.
  foo::send_message(ctx, foo::rename_room(3, std::string("nowhere")));
  SCHIR_ASSERT(ctx.rooms.size() == 2);

  foo::send_message(ctx, foo::set_topic(std::string("news"), true));
  SCHIR_ASSERT(ctx.topic.text == "news");
  SCHIR_ASSERT(ctx.topic.pinned);

  // Send each message type through the variant.
  ctx.count = 5;
  foo::send_message(ctx, foo::message(foo::reset_count{}));
  SCHIR_ASSERT(ctx.count == 0);

  foo::send_message(ctx, foo::message(foo::select_room(1)));
  SCHIR_ASSERT(ctx.selected == 1);

  foo::send_message(ctx,
      foo::message(foo::rename_room(2, std::string("arcade"))));
  SCHIR_ASSERT(ctx.rooms[2] == "arcade");

  foo::send_message(ctx,
      foo::message(foo::set_topic(std::string("help"), false)));
  SCHIR_ASSERT(ctx.topic.text == "help");
  SCHIR_ASSERT(!ctx.topic.pinned);

  // Miss the inactive alternative.
  ctx.count = 5;
  foo::send_message(ctx, foo::message());
  SCHIR_ASSERT(ctx.count == 5);
  SCHIR_ASSERT(ctx.selected == 1);
}

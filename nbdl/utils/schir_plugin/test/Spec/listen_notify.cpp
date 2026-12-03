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
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
namespace foo {
using names_map = std::unordered_map<int, std::string>;
using int_or_text = nbdl::variant<int, std::string>;
using call_log = std::vector<std::string>;

struct app {
  int_or_text mode;
  names_map rooms;
  int selected = 0;
  call_log log;
};

struct select_room {
  int room_id;
};

struct rename_room { };

struct reset { };

struct unheard { };

// Append an entry to a log.
struct record_t {
  void operator()(call_log& Log, std::string_view Entry) const {
    Log.emplace_back(Entry);
  }

  void operator()(call_log& Log, int Entry) const {
    Log.push_back(std::to_string(Entry));
  }
};
inline constexpr record_t record{};
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec))

  (export-cpp register_listeners send_message)

  (declare-match-fn send_message)

  ; // Record the name of the selected room or that it has none.
  (define-match-fn on_rename (Name Msg)
    (match Name
      ('std::string => (lambda (Found)
        (visit 'foo::record (mut! (get (get-root Name) '.log)) Found)))
      (else => (lambda (Missing)
        (visit 'foo::record (mut! (get (get-root Name) '.log)) "missing")))))

  ; // Record the int of the mode.
  (define-match-fn on_select (Mode Msg)
    (visit 'foo::record (mut! (get (get-root Mode) '.log)) Mode))

  ; // Send a second message.
  (define-match-fn on_reset (Root Msg)
    (visit 'foo::record (mut! (get Root '.log)) "reset")
    (visit send_message (mut! (get-root Root)) (construct 'foo::select_room 0)))

  ; // Register a listener on a node under a nested path key, one on the
  ; // root, and one under a match of an alternative.
  (define-match-fn add_listeners (Root)
    (listen 'foo::rename_room (get Root '.rooms (get Root '.selected))
            on_rename)
    (listen 'foo::reset Root on_reset)
    (match (get Root '.mode)
      ('int => (lambda (Mode) (listen 'foo::select_room Mode on_select)))
      (else => noop)))

  (define-fn register_listeners ((App : (!cpp "foo::app&"))) -> ()
    (visit add_listeners (lift-store App))
    (return))

  (define-match-fn send_message (App Msg)
    (match Msg
      ('foo::select_room => (lambda (M)
        (assign! (get App '.selected) (get M '.room_id))
        (notify App M)))
      ('foo::rename_room => (lambda (M) (notify App M)))
      ('foo::reset => (lambda (M) (notify App M)))
      ; // Notify a message type with no listeners.
      ('foo::unheard => (lambda (M) (notify App M)))
      (else => noop)))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::app App;
  App.mode = 1;
  App.rooms = {{1, "one"}, {2, "two"}};
  foo::register_listeners(App);

  // Call a listener under the active alternative.
  foo::send_message(App, foo::select_room{2});
  SCHIR_ASSERT(App.selected == 2);
  SCHIR_ASSERT((App.log == foo::call_log{"1"}));

  // Follow the current selection.
  App.log.clear();
  foo::send_message(App, foo::rename_room{});
  SCHIR_ASSERT((App.log == foo::call_log{"two"}));
  foo::send_message(App, foo::select_room{3});
  App.log.clear();
  foo::send_message(App, foo::rename_room{});
  SCHIR_ASSERT((App.log == foo::call_log{"missing"}));

  // Skip a listener under an inactive alternative.
  App.mode = std::string("text");
  App.log.clear();
  foo::send_message(App, foo::select_room{1});
  SCHIR_ASSERT(App.selected == 1);
  SCHIR_ASSERT(App.log.empty());

  // Send a message from a listener.
  App.mode = 7;
  App.log.clear();
  foo::send_message(App, foo::reset{});
  SCHIR_ASSERT(App.selected == 0);
  SCHIR_ASSERT((App.log == foo::call_log{"reset", "7"}));

  // Notify a message type with no listeners.
  App.log.clear();
  foo::send_message(App, foo::unheard{});
  SCHIR_ASSERT(App.log.empty());
}

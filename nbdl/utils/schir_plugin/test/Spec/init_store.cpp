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

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace foo {
using call_log = std::vector<std::string>;

struct ping { };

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

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context))

  (export-cpp ordered chat_app send_ping)

  ; // Record the member and the last member, which every hook sees
  ; // constructed.
  (define-match-fn record_a (Self Ctx)
    (visit 'foo::record (mut! (get Ctx '.log)) Self)
    (visit 'foo::record (mut! (get Ctx '.log)) (get Ctx '.last)))

  ; // Run hooks in member order in a struct that is not stable.
  (define-struct ordered ()
    (member: '.log 'foo::call_log (init-args:))
    (member: '.a 'int (init-args: 1) (init-store: record_a))
    (member: '.b 'int (init-args: 2)
             (init-store: (lambda (Self Ctx)
                            (visit 'foo::record (mut! (get Ctx '.log))
                                   Self))))
    (member: '.last 'int (init-args: 3)))

  (define-match-fn on_ping (Count Msg)
    (visit 'foo::increment (mut! Count)))

  ; // Register a listener from a hook.
  (define-context chat_app ()
    (member: '.pings 'int (init-args: 0)
             (init-store: (lambda (Self Ctx)
                            (listen 'foo::ping Self on_ping))))
    (member: '.log 'foo::call_log (init-args:)))

  (define-fn send_ping ((App : (& chat_app)) (Msg : 'foo::ping)) -> ()
    (notify (lift-store App) (lift-store Msg))
    (return))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::ordered Ordered;
  SCHIR_ASSERT((Ordered.log == foo::call_log{"1", "3", "2"}));

  // Do not run the hooks for a copy.
  foo::ordered Copy = Ordered;
  SCHIR_ASSERT((Copy.log == foo::call_log{"1", "3", "2"}));

  foo::chat_app App;
  SCHIR_ASSERT(App.pings == 0);
  foo::send_ping(App, foo::ping{});
  foo::send_ping(App, foo::ping{});
  SCHIR_ASSERT(App.pings == 2);
}

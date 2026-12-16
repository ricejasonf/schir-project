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

namespace {
namespace foo {
struct tick { };

struct bounce { };

struct score {
  int points;
};

// Keep a type-erased reference to a parent and send it a score.
struct parent_ref {
  void* parent;
  void (*send_score)(void*, int);

  template <typename Parent>
    requires(!std::same_as<Parent, parent_ref>)
  explicit parent_ref(Parent& P)
    : parent(&P),
      send_score([](void* Ptr, int Points) {
        send_message(*static_cast<Parent*>(Ptr), score{Points});
      }) { }
};

// Send a score to the type-erased parent.
struct report_t {
  void operator()(parent_ref const& Ref, int Points) const {
    Ref.send_score(Ref.parent, Points);
  }
};
inline constexpr report_t report{};

// TODO Remove `resend` once we have forward declarations or
//      hoisted declarations.
// Send a bounce to a sub-context.
struct resend_t {
  template <typename Sim>
  void operator()(Sim& S) const { send_sim(S, bounce{}); }
};
inline constexpr resend_t resend{};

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

  (export-cpp sim game send_sim send_message)

  ; // Count a tick of the sub-context and send it a bounce.
  (define-match-fn on_sim_tick (Ticks Msg)
    (define Ctx (get-root Ticks))
    (visit 'foo::increment (mut! Ticks))
    (visit 'foo::resend (mut! Ctx)))

  ; // Count a bounce and report the count to the parent.
  (define-match-fn on_bounce (Bounces Msg)
    (define Ctx (get-root Bounces))
    (visit 'foo::increment (mut! Bounces))
    (visit 'foo::report (get Ctx '.parent) Bounces))

  ; // Define a sub-context with its own listeners and a type-erased
  ; // reference to its parent.
  (define-context sim ((Parent : 'foo::parent_ref))
    (member: '.ticks 'int (init-args: 0)
             (init-store: (lambda (Ticks Ctx)
                            (listen 'foo::tick Ticks on_sim_tick))))
    (member: '.bounces 'int (init-args: 0)
             (init-store: (lambda (Bounces Ctx)
                            (listen 'foo::bounce Bounces on_bounce))))
    (member: '.parent 'foo::parent_ref (init-args: Parent)))

  ; // Notify the listeners of the sub-context.
  (define-fn send_sim ((Sim : (& sim)) (Msg : !auto)) -> ()
    (visit
      (lambda (Root)
        (match (lift-store Msg)
          ; // TODO Make this a single generic case.
          ('foo::tick => (lambda (M) (notify Root M)))
          ('foo::bounce => (lambda (M) (notify Root M)))
          (else => noop)))
      (lift-store Sim))
    (return))

  (define-match-fn on_game_tick (Ticks Msg)
    (visit 'foo::increment (mut! Ticks)))

  ; // Nest the sub-context in a parent that listens for the same message
  ; // type.
  (define-context game ()
    (self: App)
    (member: '.ticks 'int (init-args: 0)
             (init-store: (lambda (Ticks Ctx)
                            (listen 'foo::tick Ticks on_game_tick))))
    (member: '.score 'int (init-args: 0))
    (member: '.sim sim
             (init-args: (construct 'foo::parent_ref (& App)))))

  ; // Notify the parent's listeners of a tick and forward it to the
  ; // sub-context, and keep a score.
  (define-fn send_message ((App : (& game)) (Msg : !auto)) -> ()
    (visit
      (lambda (Root)
        (match (lift-store Msg)
          ('foo::tick => (lambda (M)
            (notify Root M)
            (visit send_sim (mut! (get Root '.sim)) M)))
          ('foo::score => (lambda (M)
            (assign! (get Root '.score) (get M '.points))))
          (else => noop)))
      (lift-store App))
    (return))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::game Game;

  // Forward a tick, which reaches each context's listeners once.
  foo::send_message(Game, foo::tick{});
  SCHIR_ASSERT(Game.ticks == 1);
  SCHIR_ASSERT(Game.sim.ticks == 1);
  SCHIR_ASSERT(Game.sim.bounces == 1);
  SCHIR_ASSERT(Game.score == 1);

  // Send a tick to the sub-context, which skips the parent's listeners.
  foo::send_sim(Game.sim, foo::tick{});
  SCHIR_ASSERT(Game.ticks == 1);
  SCHIR_ASSERT(Game.sim.ticks == 2);
  SCHIR_ASSERT(Game.sim.bounces == 2);
  SCHIR_ASSERT(Game.score == 2);
}

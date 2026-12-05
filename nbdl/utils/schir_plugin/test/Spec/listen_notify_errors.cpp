// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_MATCH_IF -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_OFF_PATH -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_OTHER_ROOT_KEY -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_UNKNOWN_ROOT -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_HANDLER -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_UNKNOWN_MESSAGE -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_UNKNOWN_NOTIFY_ROOT -fsyntax-only -Xclang -verify %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/ext/std/unordered_map.hpp>
#include <nbdl/spec.hpp>
#include <string>
#include <unordered_map>

namespace {
namespace foo {
using names_map = std::unordered_map<int, std::string>;
using int_or_text = nbdl::variant<int, std::string>;

struct app {
  int_or_text mode;
  names_map rooms;
  int selected = 0;
};

struct ping { };

inline constexpr auto ignore = [](auto const&...) { };
} // namespace foo
} // namespace

// Errors from the inference passes are raised by finalize-module
// with notes at the locations of the operations.
// expected-error@* {{nbdl inference passes failed}}

#ifdef TEST_MATCH_IF
// expected-note@+15 {{listen must be under only scopes and matches of nodes on the path of its listener}}
// expected-note@+13 {{the enclosing operation is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp app register_listeners)
(define-struct app ()
  (member: '.mode 'foo::int_or_text (init-args:))
  (member: '.rooms 'foo::names_map (init-args:))
  (member: '.selected 'int (init-args: 0)))
(define-match-fn on_ping (Listener Msg)
  (noop Listener))
; // Listen under a condition that is not on the listener path.
(define-match-fn add_listeners (Root)
  (match-if (visit '|std::equal_to<int>{}| (get Root '.selected) '|int{0}|)
    (listen 'foo::ping Root on_ping)
    (noop Root)))
(define-fn register_listeners ((App : (& app))) -> ()
  (visit add_listeners (lift-store App))
  (return))
(finalize-module)
}
#endif

#ifdef TEST_OFF_PATH
// expected-note@+15 {{listen must be under only scopes and matches of nodes on the path of its listener}}
// expected-note@+13 {{the enclosing operation is here}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp app register_listeners)
(define-struct app ()
  (member: '.mode 'foo::int_or_text (init-args:))
  (member: '.rooms 'foo::names_map (init-args:))
  (member: '.selected 'int (init-args: 0)))
(define-match-fn on_ping (Listener Msg)
  (noop Listener))
; // Listen under a match of a node that is not an ancestor of the listener.
(define-match-fn add_listeners (Root)
  (match (get Root '.mode)
    ('int => (lambda (Mode) (listen 'foo::ping (get Root '.selected) on_ping)))
    (else => noop)))
(define-fn register_listeners ((App : (& app))) -> ()
  (visit add_listeners (lift-store App))
  (return))
(finalize-module)
}
#endif

#ifdef TEST_OTHER_ROOT_KEY
// expected-note@+13 {{expecting a member name, a tag, or a store from the same root as a path key}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp app register_listeners)
(define-struct app ()
  (member: '.mode 'foo::int_or_text (init-args:))
  (member: '.rooms 'foo::names_map (init-args:))
  (member: '.selected 'int (init-args: 0)))
(define-match-fn on_ping (Listener Msg)
  (noop Listener))
; // Listen on a node selected by a key from another root.
(define-match-fn add_listeners (Root Id)
  (listen 'foo::ping (get Root '.rooms Id) on_ping))
(define-fn register_listeners ((App : (& app)) (Id : 'int)) -> ()
  (visit add_listeners (lift-store App) (lift-store Id))
  (return))
(finalize-module)
}
#endif

#ifdef TEST_UNKNOWN_ROOT
// expected-note@+9 {{the root of a listener must be a struct of a single known type}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp register_listeners)
(define-match-fn on_ping (Listener Msg)
  (noop Listener))
; // Listen on a parameter of a generic function.
(define-match-fn register_listeners (Root)
  (listen 'foo::ping Root on_ping))
(finalize-module)
}
#endif

#ifdef TEST_HANDLER
// expected-note@+11 {{expecting a function name as the handler of listen}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp app register_listeners)
(define-struct app ()
  (member: '.mode 'foo::int_or_text (init-args:))
  (member: '.rooms 'foo::names_map (init-args:))
  (member: '.selected 'int (init-args: 0)))
; // Listen with a C++ function as the handler.
(define-match-fn add_listeners (Root)
  (listen 'foo::ping Root 'foo::ignore))
(define-fn register_listeners ((App : (& app))) -> ()
  (visit add_listeners (lift-store App))
  (return))
(finalize-module)
}
#endif

#ifdef TEST_UNKNOWN_MESSAGE
// expected-note@+11 {{expecting a message of a single known type to notify}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp app send_message)
(define-struct app ()
  (member: '.mode 'foo::int_or_text (init-args:))
  (member: '.rooms 'foo::names_map (init-args:))
  (member: '.selected 'int (init-args: 0)))
; // Notify a message of a type that is not inferred.
(define-fn send_message ((App : (& app)) (Msg : !auto)) -> ()
  (notify (lift-store App) (lift-store Msg))
  (return))
(finalize-module)
}
#endif

#ifdef TEST_UNKNOWN_NOTIFY_ROOT
// expected-note@+11 {{the root of a notify must be a struct of a single known type}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp send_message)
; // Notify on a root whose type is not known, even under a match of the
; // root on its type.
(define-match-fn send_message (App Msg)
  (match App
    ('foo::app => (lambda (A)
      (match Msg
        ('foo::ping => (lambda (M) (notify A M)))
        (else => noop))))))
(finalize-module)
}
#endif

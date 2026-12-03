// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fsyntax-only %s | FileCheck %s

#include <nbdl/spec.hpp>

namespace {
namespace foo {

struct app {
  int count;
};

struct ping { };

struct unheard { };

} // namespace foo
} // namespace

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp register_listeners send_message)

(define-match-fn on_ping (Listener Msg)
  (noop Listener))

(define-match-fn add_listeners (Root)
  (listen 'foo::ping (get Root '.count) on_ping))

; // Replace the listen with a noop of the listener.
; // CHECK-LABEL: func.func @"::register_listeners"(
; // CHECK-NOT: "nbdl.listen"
; // CHECK: [[COUNT:%[0-9]+]] = "nbdl.get"
; // CHECK-NEXT: "nbdl.noop"([[COUNT]])
(define-fn register_listeners ((App : (!cpp "foo::app&"))) -> ()
  (visit add_listeners (lift-store App))
  (return))

; // Call the notify handler of a message type with the root and the
; // message, and erase the call on a handler with no listeners.
; // CHECK-LABEL: func.func @"::send_message"(
; // CHECK: [[ROOT:%[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK: ^bb0([[PING:%arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"foo::ping">>):
; // CHECK-NEXT: [[ROOT_ARG:%[0-9]+]] = "nbdl.unwrap"([[ROOT]])
; // CHECK-NEXT: [[PING_ARG:%[0-9]+]] = "nbdl.unwrap"([[PING]])
; // CHECK-NEXT: func.call @[[HANDLER:nbdl_notify_handler_[0-9]+]]([[ROOT_ARG]], [[PING_ARG]])
; // CHECK-SAME: : (!nbdl.unknown, !nbdl.cpp<"foo::ping">) -> ()
; // CHECK: ^bb0(%arg{{[0-9]+}}: !nbdl.store<!nbdl.cpp<"foo::unheard">>):
; // CHECK-NEXT: "nbdl.unit"
; // CHECK-NEXT: "nbdl.discard"
(define-match-fn send_message (App Msg)
  (match Msg
    ('foo::ping => (lambda (M) (notify App M)))
    ('foo::unheard => (lambda (M) (notify App M)))
    (else => noop)))

; // Match the listener path from the root if it is of the type of the root
; // of the listener, and visit the listener with the node and the message.
; // CHECK: func.func @[[HANDLER]](%arg0: !nbdl.unknown,
; // CHECK-SAME: %arg1: !nbdl.cpp<"foo::ping">)
; // CHECK-SAME: attributes {nbdl.notify_handler = !nbdl.cpp<"foo::ping">}
; // CHECK-NEXT: "nbdl.scope"
; // CHECK-NEXT: [[HROOT:%[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK-NEXT: "nbdl.match"([[HROOT]])
; // CHECK-NEXT: ^bb0([[APP:%arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"foo::app">>):
; // CHECK-NEXT: [[RAW:%[0-9]+]] = "nbdl.unwrap"([[APP]])
; // CHECK-NEXT: [[TYPED:%[0-9]+]] = "nbdl.lift_store"([[RAW]])
; // CHECK-NOT: "nbdl.tag"
; // CHECK: [[NODE:%[0-9]+]] = "nbdl.get"([[TYPED]],
; // CHECK: "nbdl.noop"([[NODE]])
; // CHECK: ^bb0([[OTHER:%arg[0-9]+]]: !nbdl.store):
; // CHECK-NEXT: "nbdl.noop"([[OTHER]])
; // CHECK-NOT: func.func @nbdl_notify_handler
(write-nbdl-module (finalize-module))

} // schir_scheme

// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fsyntax-only %s | FileCheck %s

#include <nbdl/spec.hpp>

namespace {
namespace foo {

struct ping { };

struct unheard { };

} // namespace foo
} // namespace

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp app other_app register_listeners send_message send_other)

(define-struct app ()
  (member: '.count 'int (init-args:)))

(define-struct other_app ()
  (member: '.count 'int (init-args:)))

(define-match-fn on_ping (Listener Msg)
  (noop Listener))

(define-match-fn add_listeners (Root)
  (listen 'foo::ping (get Root '.count) on_ping))

; // Replace each listen with a noop of the listener.
; // CHECK-LABEL: func.func private @"::register_listeners"(
; // CHECK-NOT: "nbdl.listen"
; // CHECK: [[COUNT:%[0-9]+]] = "nbdl.get"
; // CHECK-NEXT: "nbdl.noop"([[COUNT]])
(define-fn register_listeners ((App : (& app))
                               (Other : (& other_app))) -> ()
  (visit add_listeners (lift-store App))
  (visit add_listeners (lift-store Other))
  (return))

; // Call the notify handler of the root type and the message type with
; // the root and the message, and erase the call on a handler with no
; // listeners.
; // CHECK-LABEL: func.func private @"::send_message"(
; // CHECK: ^bb0([[PING:%arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"foo::ping">>):
; // CHECK-NEXT: [[ROOT:%[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK-NEXT: [[ROOT_VAL:%[0-9]+]] = "nbdl.unwrap"([[ROOT]])
; // CHECK-NEXT: [[ROOT_ARG:%[0-9]+]] = "nbdl.cast_arg"([[ROOT_VAL]])
; // CHECK-NEXT: [[PING_ARG:%[0-9]+]] = "nbdl.unwrap"([[PING]])
; // CHECK-NEXT: func.call @[[HANDLER:_NBDLA[0-9]+S[0-9]+]]([[ROOT_ARG]], [[PING_ARG]])
; // CHECK-SAME: : (!nbdl.qual<!nbdl.struct<@"::app", cpp>, lvalue_ref>, !nbdl.cpp<"foo::ping">) -> ()
; // CHECK: ^bb0(%arg{{[0-9]+}}: !nbdl.store<!nbdl.cpp<"foo::unheard">>):
; // CHECK-NOT: func.call
; // CHECK: "nbdl.unit"
; // CHECK-NEXT: "nbdl.discard"
(define-fn send_message ((App : (& app)) (Msg : !auto)) -> ()
  (match (lift-store Msg)
    ('foo::ping => (lambda (M) (notify (lift-store App) M)))
    ('foo::unheard => (lambda (M) (notify (lift-store App) M)))
    (else => noop))
  (return))

; // Call another handler for the same message type on another root type.
; // CHECK-LABEL: func.func private @"::send_other"(
; // CHECK: func.call @[[OTHER_HANDLER:_NBDLA[0-9]+S[0-9]+]](
; // CHECK-SAME: : (!nbdl.qual<!nbdl.struct<@"::other_app", cpp>, lvalue_ref>, !nbdl.cpp<"foo::ping">) -> ()
(define-fn send_other ((Other : (& other_app)) (Msg : 'foo::ping))
  -> ()
  (notify (lift-store Other) (lift-store Msg))
  (return))

; // Match the listener path from the root, and visit the listener with
; // the node and the message.
; // CHECK: func.func private @[[OTHER_HANDLER]](%arg0: !nbdl.qual<!nbdl.struct<@"::other_app", cpp>, lvalue_ref>,
; // CHECK-SAME: %arg1: !nbdl.cpp<"foo::ping">)
; // CHECK-SAME: attributes {nbdl.notify_handler}
; // CHECK: func.func private @[[HANDLER]](%arg0: !nbdl.qual<!nbdl.struct<@"::app", cpp>, lvalue_ref>,
; // CHECK-SAME: %arg1: !nbdl.cpp<"foo::ping">)
; // CHECK-SAME: attributes {nbdl.notify_handler}
; // CHECK-NEXT: "nbdl.scope"
; // CHECK-NEXT: [[HROOT:%[0-9]+]] = "nbdl.lift_store"(%arg0)
; // CHECK-NOT: "nbdl.tag"
; // CHECK: [[NODE:%[0-9]+]] = "nbdl.get"([[HROOT]],
; // CHECK-NEXT: "nbdl.noop"([[NODE]])
; // CHECK-NOT: attributes {nbdl.notify_handler}
(write-nbdl-module (finalize-module))

} // schir_scheme

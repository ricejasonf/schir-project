// RUN: rm -rf %t && mkdir -p %t
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   %s -o %t/main > %t/main.out
// RUN: FileCheck %s < %t/main.out
// RUN: %t/main

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <vector>

namespace foo {
struct ping { };
struct pong { };

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};
}  // namespace foo

struct clear_t {
  template <typename T>
  void operator()(T& X) const { X.clear(); }
};
inline constexpr clear_t clear{};

#pragma schir_scheme
{
(import (nbdl spec))

; // Name a struct of a library by its C++ name in the type of a message.
(define-nbdl-library (my list)
  (import (nbdl spec))
  (export-cpp node app send)
  (export app send)
  (begin
    (define !nodes 'std::vector<_NBDLL2SmyL4Slist::node>)
    (define-struct node ()
      (member: '.value 'int (init-args: 0)))
    (define-struct app ()
      (member: '.nodes !nodes (init-args: 3)))
    (define-match-fn on_nodes (Nodes Msg)
      (visit 'clear (mut! Nodes)))
    (define-fn send ((App : (& app))) -> ()
      (listen !nodes (get (lift-store App) '.nodes) on_nodes)
      (notify (lift-store App) (lift-store (construct !nodes)))
      (return))))

(define-nbdl-library (my named-list)
  (import (nbdl spec))
  (namespace bar)
  (export-cpp app send)
  (export app send)
  (begin
    (define-struct app ()
      (member: '.values 'std::vector<int> (init-args: 3)))
    (define-match-fn on_ping (Values Msg)
      (visit 'clear (mut! Values)))
    (define-fn send ((App : (& app))) -> ()
      (listen 'foo::ping (get (lift-store App) '.values) on_ping)
      (notify (lift-store App) (lift-store (construct 'foo::ping)))
      (return))))
}

// Find the anonymous names of each library.
using list_handler = decltype(_NBDLL2SmyL4Slist::_NBDLL2SmyL4SlistA1S0);
using named_list_handler = decltype(bar::_NBDLL2SmyL5Snamedmi4SlistA1S1);

namespace foo {
#pragma schir_scheme
{
(import (nbdl spec))

; // CHECK: module @_NBDL {
; // CHECK-LABEL: func.func private @"::foo::send"(
; // CHECK: call @_NBDLA{{[0-9]+S[0-9]+}}({{.*}}, !nbdl.cpp<"foo::ping">)
; // CHECK: call @_NBDLA{{[0-9]+S[0-9]+}}({{.*}}, !nbdl.cpp<"foo::pong">)
(export-cpp app send)

(define-match-fn on_message (Count Msg)
  (visit 'foo::increment (mut! Count)))

(define-struct app ()
  (member: '.pings 'int (init-args: 0))
  (member: '.pongs 'int (init-args: 0)))

(define-fn send ((App : (& app)) (Msg : !auto)) -> ()
  (listen 'foo::ping (get (lift-store App) '.pings) on_message)
  (listen 'foo::pong (get (lift-store App) '.pongs) on_message)
  (match (lift-store Msg)
    ('foo::ping => (lambda (M) (notify (lift-store App) M)))
    ('foo::pong => (lambda (M) (notify (lift-store App) M)))
    (else => noop))
  (return))

(write-nbdl-module (finalize-module))
}
}  // namespace foo

int main() {
  foo::app App;
  foo::send(App, foo::ping{});
  foo::send(App, foo::pong{});
  foo::send(App, foo::ping{});
  SCHIR_ASSERT(App.pings == 2);
  SCHIR_ASSERT(App.pongs == 1);

  _NBDLL2SmyL4Slist::app List;
  _NBDLL2SmyL4Slist::send(List);
  SCHIR_ASSERT(List.nodes.empty());

  bar::app NamedList;
  bar::send(NamedList);
  SCHIR_ASSERT(NamedList.values.empty());
}

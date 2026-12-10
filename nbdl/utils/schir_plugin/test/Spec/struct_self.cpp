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

namespace {
namespace foo {
struct plain;
struct chat_app;
struct ref_app;
struct const_ref_app;

// Keep a reference to an app.
template <typename App>
struct holder {
  App& app;
  explicit holder(App& App_) : app(App_) { }
};

// Record the address of the struct in a member.
struct attach_t {
  void operator()(plain const*& Ptr, plain& Self) const { Ptr = &Self; }
  void operator()(chat_app const*& Ptr, chat_app& Self) const {
    Ptr = &Self;
  }
};
inline constexpr attach_t attach{};
}  // namespace foo
}  // namespace

namespace {
namespace foo {
#pragma schir_scheme
{
  (import (nbdl spec) (nbdl spec context))

  (export-cpp plain chat_app ref_app const_ref_app)

  ; // Use self: in a hook of a struct that is not stable.
  (define-struct plain ((X : 'int))
    (self: Self)
    (member: '.x 'int (init-args: X))
    (member: '.ptr "foo::plain const*" (init-args: 0)
             (init-store: (lambda (Ptr Ctx)
                            (visit 'foo::attach (mut! Ptr) (mut! Self))))))

  ; // Use self: in a hook of a context.
  (define-context chat_app ()
    (self: App)
    (member: '.ptr "foo::chat_app const*" (init-args: 0)
             (init-store: (lambda (Ptr Ctx)
                            (visit 'foo::attach (mut! Ptr) (mut! App))))))

  ; // Capture a reference to the self: binding in init args.
  (define-context ref_app ()
    (self: App)
    (member: '.holder "foo::holder<foo::ref_app>" (init-args: (& App))))

  ; // Capture a const reference to the self: binding in init args.
  (define-context const_ref_app ()
    (self: App)
    (member: '.holder "foo::holder<foo::const_ref_app const>"
             (init-args: (const& App))))

  (finalize-module)
}
}  // namespace foo
}  // namespace

int main() {
  foo::plain Plain(42);
  SCHIR_ASSERT(Plain.x == 42);
  SCHIR_ASSERT(Plain.ptr == &Plain);

  foo::chat_app App;
  SCHIR_ASSERT(App.ptr == &App);

  foo::ref_app RefApp;
  SCHIR_ASSERT(&RefApp.holder.app == &RefApp);

  foo::const_ref_app ConstRefApp;
  SCHIR_ASSERT(&ConstRefApp.holder.app == &ConstRefApp);
}

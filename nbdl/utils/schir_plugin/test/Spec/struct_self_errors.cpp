// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

namespace foo {
struct plain_self;
struct stable_self;

// Keep a reference to an app.
template <typename App>
struct holder {
  explicit holder(App&) { }
};
}  // namespace foo

namespace foo {
// Use the self: binding in the init args of a struct that is not stable.
// expected-error@+6 {{operation failed verification}}
// expected-note@+7 {{only a stable struct may use its self argument}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp plain_self)
(define-struct plain_self ()
  (self: Self)
  (member: '.x "foo::holder<foo::plain_self>" (init-args: Self)))
}

// Copy the self: binding in the init args of a stable struct.
// expected-error@+6 {{operation failed verification}}
// expected-note@+7 {{cannot copy a stable struct}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp stable_self)
(define-context stable_self ()
  (self: App)
  (member: '.x "foo::holder<foo::stable_self>" (init-args: App)))
}
}  // namespace foo

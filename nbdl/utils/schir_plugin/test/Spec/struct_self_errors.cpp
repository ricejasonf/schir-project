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
// Declare the structs in the anonymous namespace that define-struct uses.
namespace {
class plain_self;
class stable_self;
class own_arg;
class own_ref;
class own_type;
class own_hook;
class own_self;
}  // namespace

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
(finalize-module)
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
(finalize-module)
}

// Use the name of a struct as a value in its own init args.
// expected-error@+7 {{cannot use a struct in its own definition: own_arg}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp own_arg)
(define-context own_arg ()
  (member: '.x "foo::holder<foo::own_arg>" (init-args: own_arg)))
(finalize-module)
}

// Cast the name of a struct to a reference in its own init args.
// expected-error@+7 {{cannot use a struct in its own definition: own_ref}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp own_ref)
(define-context own_ref ()
  (member: '.x "foo::holder<foo::own_ref>" (init-args: (& own_ref))))
(finalize-module)
}

// Use the name of a struct as a type in its own init args.
// expected-error@+8 {{cannot use a struct in its own definition: own_type}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp own_type)
(define-struct own_type ()
  (member: '.x 'int
           (init-args: (construct own_type))))
(finalize-module)
}

// Use the name of a struct in a hook of its own member.
// expected-error@+8 {{cannot use a struct in its own definition: own_hook}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp own_hook)
(define-struct own_hook ()
  (member: '.x 'int (init-args: 0)
           (init-store: (lambda (X Ctx) (visit 'foo::take own_hook)))))
(finalize-module)
}

// Use a self: binding named like the struct itself.
// expected-error@+8 {{cannot use a struct in its own definition: own_self}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp own_self)
(define-context own_self ()
  (self: own_self)
  (member: '.x "foo::holder<foo::own_self>" (init-args: (& own_self))))
(finalize-module)
}
}  // namespace foo

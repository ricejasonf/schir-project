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
struct record_t {
  void operator()(int&, int) const { }
};
inline constexpr record_t record{};
}  // namespace foo

namespace foo {
// Give a member more than one hook.
// expected-error@+8 {{expecting at most one init-store: .x}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-match-fn ignore (Self Ctx) (noop Self))
(export-cpp twice_hook)
(define-struct twice_hook ()
  (member: '.x 'int (init-args: 1) (init-store: ignore) (init-store: ignore)))
(finalize-module)
}

// Lower a struct with a hook.
// expected-error@* {{mlir pass pipeline failed}}
// expected-note@+13 {{struct that uses its self argument is not lowerable: @hook_s}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) type))
(define i32 (type "i32"))
(define-match-fn ignore (Self Ctx) (noop Self))
(export-c-internal hook_param construct_hook)
(define-struct hook_s ((X : i32))
  (member: '.x i32 (init-args: X) (init-store: ignore)))
(define-fn hook_param ((S : hook_s)) -> ()
  (return))
(define-fn construct_hook ((X : i32)) -> ()
  (visit hook_param (construct hook_s X))
  (return))
(finalize-module)
}

// Use an init param in a hook (last, since the failed function stays in
// the module).
// expected-error@+9 {{unable to resolve value}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp param_hook)
(define-struct param_hook (X)
  (member: '.x 'int (init-args: X)
           (init-store: (lambda (Self Ctx)
                          (visit 'foo::record (mut! Self) X)))))
(finalize-module)
}
}  // namespace foo

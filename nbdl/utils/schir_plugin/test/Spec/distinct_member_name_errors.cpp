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
inline constexpr auto sink = [](auto&&) { };

// expected-note@* 2 {{error raised here}}

// Make a name at the top level.
// expected-error@+4 {{distinct-member-name must be in the body of a definition}}
#pragma schir_scheme
{
(import (nbdl spec))
(define Name (distinct-member-name))
}

// Give a name to a visit as an argument.
// expected-error@+6 {{unexpected member name: .nbdl_tag_0}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-match-fn use_name (X) (noop X))
(define-match-fn name_as_argument (X)
  (visit use_name (distinct-member-name)))
(finalize-module)
}

// Use a name that no member has.
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+8 {{struct ::foo::missing_member has no member: nbdl_tag_0}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp missing_member)
(define-struct missing_member ()
  (member: '.a 'int (init-args: 1)
    (init-store: (lambda (Self Ctx)
      (visit 'foo::sink (get Ctx (distinct-member-name)))))))
(finalize-module)
}
} // namespace foo

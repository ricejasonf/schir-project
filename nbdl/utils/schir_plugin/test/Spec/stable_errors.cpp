// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context stable_ctx ()
  (member: '.x 'int (init-args: 1)))
}

// Reject a stable member in a struct that is not stable.
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{a struct with a stable member must be stable: ctx}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-struct unstable_outer ()
  (member: '.ctx stable_ctx (init-args:)))
}

// Accept a stable member in a stable struct.
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context stable_outer ()
  (member: '.ctx stable_ctx (init-args:)))
}

// Reject an alias of a stable struct.
// expected-error@+5 {{operation failed verification}}
// expected-note@+4 {{aliased type is a stable struct: '!nbdl.struct<@stable_ctx, stable>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias stable_alias stable_ctx)
}

// Reject a stable struct as a variant holder alternative.
// expected-error@* {{invalid variant type}}
// expected-note@*:* {{!nbdl.variant_holder cannot have a stable struct as an alternative: '!nbdl.struct<@stable_ctx, stable>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(!variant-holder stable_ctx 'int)
}

// Report the error of each definition above.
#pragma schir_scheme
{
(import (nbdl spec))
(finalize-module)
}

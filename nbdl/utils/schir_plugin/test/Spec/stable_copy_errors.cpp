// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -ferror-limit=0 -Xclang -verify %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

// Accept a stable struct passed to reference parameters, and a constructed
// stable struct returned or passed to a value parameter.
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp ref_ctx observe_ctx mutate_ctx pass_ctx make_ctx take_ctx
            pass_fresh_ctx)
(define-context ref_ctx ()
  (member: '.x 'int (init-args: 1)))
(define-fn observe_ctx ((C : (const& ref_ctx))) -> ()
  (return))
(define-fn mutate_ctx ((C : (& ref_ctx))) -> ()
  (return))
(define-fn pass_ctx ((C : (& ref_ctx))) -> ()
  (visit observe_ctx C)
  (visit mutate_ctx (mut! C))
  (return))
(define-fn make_ctx () -> (ref_ctx)
  (return (construct ref_ctx)))
(define-fn take_ctx ((C : ref_ctx)) -> ()
  (return))
(define-fn pass_fresh_ctx () -> ()
  (visit take_ctx (construct ref_ctx))
  (return))
(finalize-module)
}

// Reject a copy of a stable struct to a value parameter.
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+14 {{Invalid visit mapping for argument 0}}
// expected-note@+16 {{Invalid visit mapping for argument 0}}
// expected-note@+21 {{Invalid visit mapping for argument 0}}
// expected-note@+24 {{Invalid visit mapping for argument 0}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context) (only (schir mlir) type))
(define-context cast_ctx ()
  (member: '.x 'int (init-args: 1)))
(define-fn copy_ctx
    ((C : (type "!nbdl.qual<!nbdl.struct<@cast_ctx, stable>, const>")))
    -> ()
  (return))
(define-fn copy_ref ((C : (& cast_ctx))) -> ()
  (visit copy_ctx C)
  (return))
(define-fn copy_value ((C : cast_ctx)) -> ()
  (visit copy_ctx (mut! C))
  (return))
(define-fn take_ctx ((C : cast_ctx)) -> ()
  (return))
; // Pass a store of a stable struct to a value parameter.
(define-fn copy_store ((C : (& cast_ctx))) -> ()
  (visit take_ctx (lift-store C))
  (return))
; // Pass a reference to a stable struct to a value parameter.
(define-fn copy_param ((C : (& cast_ctx))) -> ()
  (visit take_ctx C)
  (return))
(finalize-module)
}

#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context assign_ctx ()
  (member: '.x 'int (init-args: 1)))
(define-context assign_outer ()
  (member: '.ctx assign_ctx (init-args:))
  (member: '.n 'int (init-args: 0)))
}

// Reject an assign to or from a stable struct.
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+7 {{'nbdl.assign' op cannot assign a stable struct: '!nbdl.store<!nbdl.struct<@assign_ctx, stable>>'}}
// expected-note@+10 {{'nbdl.assign' op cannot assign a stable struct: '!nbdl.store<!nbdl.struct<@assign_ctx, stable>>'}}
#pragma schir_scheme
{
(import (nbdl spec))
; // Assign to a stable struct.
(define-fn assign_dest ((Outer : (& assign_outer))) -> ()
  (assign! (get (lift-store Outer) '.ctx) (get (lift-store Outer) '.n))
  (return))
; // Assign from a stable struct.
(define-fn assign_src ((Outer : (& assign_outer))) -> ()
  (assign! (get (lift-store Outer) '.n) (get (lift-store Outer) '.ctx))
  (return))
(finalize-module)
}

#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(define-context stable_ctx ()
  (member: '.x 'int (init-args: 1)))
}

// Reject a stable struct as a construct argument.
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{'nbdl.construct' op cannot copy a stable struct: '!nbdl.store<!nbdl.struct<@stable_ctx, stable>>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn construct_ctx ((C : (& stable_ctx))) -> ()
  (return (construct !auto (lift-store C))))
}

// Reject a return of a stable struct that is not a pure capture (prvalue).
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{'nbdl.return' op cannot copy a stable struct: '!nbdl.struct<@stable_ctx, stable>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn return_ctx ((C : stable_ctx)) -> (stable_ctx)
  (return C))
}

// Reject a return of a reference to a stable struct by value.
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{'nbdl.return' op cannot copy a stable struct: '!nbdl.qual<!nbdl.struct<@stable_ctx, stable>, lvalue_ref>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn return_ref ((C : (& stable_ctx))) -> (!auto)
  (return C))
}

// Reject a return of a reference to a stable struct as its declared value type.
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{'nbdl.return' op cannot copy a stable struct: '!nbdl.qual<!nbdl.struct<@stable_ctx, stable>, lvalue_ref>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn return_ref_typed ((C : (& stable_ctx))) -> (stable_ctx)
  (return C))
}

// Report the error of each definition above.
#pragma schir_scheme
{
(import (nbdl spec))
(finalize-module)
}

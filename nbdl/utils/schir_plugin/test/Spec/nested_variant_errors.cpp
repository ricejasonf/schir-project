// RUN: not clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only %s 2>&1 | FileCheck %s

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>

// Reject a store with a raw variant as an alternative.
// CHECK: error: !nbdl.store cannot have a !nbdl.raw_variant as an alternative: '!nbdl.raw_variant<i32, f32>'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.store<!nbdl.raw_variant<i32, f32>>")
}

// Reject a raw variant with a raw variant as an alternative.
// CHECK: error: !nbdl.raw_variant cannot have a !nbdl.raw_variant as an alternative: '!nbdl.raw_variant<i32, f32>'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<!nbdl.raw_variant<i32, f32>, i64>")
}

// Reject a raw variant with a duplicate type.
// CHECK: error: !nbdl.raw_variant has a duplicate type: 'i32'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<i32, i32>")
}

// Reject a store with a ::nbdl::raw_variant as an alternative.
// CHECK: error: !nbdl.store cannot have a ::nbdl::raw_variant as an alternative: '!nbdl.cpp<"nbdl::raw_variant<int, float>">'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.store<!nbdl.cpp<\"nbdl::raw_variant<int, float>\">>")
}

// Reject a raw variant with a ::nbdl::raw_variant as an alternative.
// CHECK: error: !nbdl.raw_variant cannot have a ::nbdl::raw_variant as an alternative: '!nbdl.cpp<"nbdl::raw_variant<int, float>">'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<!nbdl.cpp<\"nbdl::raw_variant<int, float>\">, i64>")
}

// Reject a raw variant with a single type.
// CHECK: error: !nbdl.raw_variant needs at least two types
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<i32>")
}

// Reject a raw variant with no types.
// CHECK: error: expected non-function type
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<>")
}

// Reject a raw variant with a stable struct as an alternative.
// CHECK: error: !nbdl.raw_variant cannot have a stable struct as an alternative: '!nbdl.struct<@stable_struct, stable>'
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:2: error: (schir_scheme) mlir type parse failed
#pragma schir_scheme
{
(import (nbdl spec) (only (schir mlir) type))
(type "!nbdl.raw_variant<!nbdl.struct<@stable_struct, stable>, i32>")
}

using single_raw_variant_t = nbdl::raw_variant<int>;
using duplicate_raw_variant_t = nbdl::raw_variant<int, int>;

// Reject lifting a ::nbdl::raw_variant with a single alternative.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+5]]:22: note: (schir_scheme) clang variant probe failed: a ::nbdl::raw_variant needs at least two distinct alternatives
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn single_raw_variant ((V : 'single_raw_variant_t)) -> ()
  (match (lift-store V)
    (else => (lambda (X) (return))))
  (return))
(finalize-module)
}

// Reject lifting a ::nbdl::raw_variant whose alternatives are one type.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+5]]:22: note: (schir_scheme) clang variant probe failed: a ::nbdl::raw_variant needs at least two distinct alternatives
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn duplicate_raw_variant ((V : 'duplicate_raw_variant_t)) -> ()
  (match (lift-store V)
    (else => (lambda (X) (return))))
  (return))
(finalize-module)
}

using int_alias_t = int;
using raw_variant_t = nbdl::raw_variant<int, float>;

// Reject a raw variant with two names of the same C++ type.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:15: note: (schir_scheme) !nbdl.raw_variant has a duplicate type: '!nbdl.cpp<"int">'
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias duplicate_name_variant (!variant 'int 'int_alias_t))
(finalize-module)
}

// Reject a variant holder with two names of the same C++ type.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:15: note: (schir_scheme) !nbdl.variant_holder has a duplicate type: '!nbdl.cpp<"int">'
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias duplicate_name_holder (!variant-holder 'int 'int_alias_t))
(finalize-module)
}

// Reject a raw variant with a name of a ::nbdl::raw_variant as an alternative.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:15: note: (schir_scheme) !nbdl.raw_variant cannot have a ::nbdl::raw_variant as an alternative: '!nbdl.cpp<"nbdl::raw_variant<int, float>">'
#pragma schir_scheme
{
(import (nbdl spec))
(define-alias nested_name_variant (!variant 'raw_variant_t 'double))
(finalize-module)
}

// Reject a raw variant with two names of the same C++ type as a parameter.
// CHECK: error: (schir_scheme) nbdl inference passes failed
// CHECK: nested_variant_errors.cpp:[[@LINE+4]]:12: note: (schir_scheme) !nbdl.raw_variant has a duplicate type: '!nbdl.cpp<"int">'
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn duplicate_name_param ((V : (!variant 'int 'int_alias_t))) -> ()
  (match (lift-store V)
    (else => (lambda (X) (return))))
  (return))
(finalize-module)
}

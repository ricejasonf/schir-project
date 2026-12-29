// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t > %t.out
// RUN: FileCheck %s < %t.out
// RUN: %t

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>
#include <type_traits>

namespace {
namespace foo {

// Record the last alternative received.
struct recorder {
  int* number;
  std::string* text;

  void operator()(int N) const {
    *number = N;
    text->clear();
  }
  void operator()(std::string const& S) const {
    *number = 0;
    *text = S;
  }
};

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp circle
            label
            shape
            shape_holder
            match_shape
            match_shape_holder
            set_shape
            match_shape_fn
            make_shape)

(define-struct circle (Radius)
  (member: '.radius 'int (init-args: Radius)))

(define-struct label (Text)
  (member: '.text 'std::string (init-args: Text)))

; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: <{aliased_type = !nbdl.raw_variant<!nbdl.struct<@"::foo::circle", cpp>, !nbdl.struct<@"::foo::label", cpp>>
; // CHECK-SAME: cpp, sym_name = "::foo::shape", sym_visibility = "private"}>
(define-alias shape (!variant circle label))

; // CHECK: "nbdl.define_alias"()
; // CHECK-SAME: <{aliased_type = !nbdl.variant_holder<!nbdl.struct<@"::foo::circle", cpp>, !nbdl.struct<@"::foo::label", cpp>>
; // CHECK-SAME: cpp, sym_name = "::foo::shape_holder", sym_visibility = "private"}>
(define-alias shape_holder (!variant-holder circle label))

; // Match a variant or an instance of one of its alternatives.
(define-match-fn match_shape (Shape Fn)
  (match Shape
    (circle => (lambda (C) (visit Fn (get C '.radius))))
    (label => (lambda (L) (visit Fn (get L '.text))))))

; // Match a variant holder or an instance of one of its alternatives.
(define-match-fn match_shape_holder (Holder Fn)
  (match Holder
    (shape_holder => (lambda (H)
      (visit match_shape (get H 'nbdl::variant_value) Fn)))
    (else => (lambda (S)
      (visit match_shape S Fn)))))

; // Assign the alternative of a variant or an instance of one to a holder.
(define-match-fn set_shape (Holder Shape)
  (match Shape
    (else => (lambda (S) (assign! Holder S)))))

; // Lift a variant parameter to a store of its alternatives.
; // CHECK-LABEL: func.func private @"::foo::match_shape_fn"
; // CHECK: "nbdl.lift_store"(%arg0)
; // CHECK-SAME: -> !nbdl.store<!nbdl.struct<@"::foo::circle", cpp>, !nbdl.struct<@"::foo::label", cpp>>
(define-fn match_shape_fn ((Shape : (!variant circle label))
                           (Fn : 'foo::recorder)) -> ()
  (visit match_shape (lift-store Shape) Fn)
  (return))

; // Return a variant that is constructed from an alternative.
; // CHECK-LABEL: func.func private @"::foo::make_shape"
; // CHECK-SAME: -> !nbdl.raw_variant<!nbdl.struct<@"::foo::circle", cpp>, !nbdl.struct<@"::foo::label", cpp>>
(define-fn make_shape ((Radius : 'int)) -> ((!variant circle label))
  (return (construct (!variant circle label) (construct circle Radius))))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

static_assert(std::is_same_v<foo::shape::value_type,
                             nbdl::raw_variant<foo::circle, foo::label>>);
static_assert(std::is_same_v<foo::shape_holder::value_type,
                             nbdl::variant_holder<foo::circle, foo::label>>);

int main() {
  int Number = 0;
  std::string Text;
  foo::recorder Record{&Number, &Text};

  // Match each alternative of a variant.
  foo::match_shape(foo::shape(foo::circle(1)), Record);
  SCHIR_ASSERT(Number == 1);
  foo::match_shape(foo::shape(foo::label(std::string("one"))), Record);
  SCHIR_ASSERT(Text == "one");

  // Match an instance of each alternative.
  foo::match_shape(foo::circle(2), Record);
  SCHIR_ASSERT(Number == 2);
  foo::match_shape(foo::label(std::string("two")), Record);
  SCHIR_ASSERT(Text == "two");

  // Match each alternative of a variant that is a typed parameter.
  foo::match_shape_fn(foo::make_shape(3), Record);
  SCHIR_ASSERT(Number == 3);
  foo::match_shape_fn(foo::label(std::string("three")), Record);
  SCHIR_ASSERT(Text == "three");

  // Match the alternative of a holder or an instance of an alternative.
  foo::shape_holder Holder(foo::circle(4));
  foo::match_shape_holder(Holder, Record);
  SCHIR_ASSERT(Number == 4);
  foo::match_shape_holder(foo::label(std::string("four")), Record);
  SCHIR_ASSERT(Text == "four");

  // Change the alternative of the holder with an instance of another.
  foo::set_shape(Holder, foo::label(std::string("five")));
  foo::match_shape_holder(Holder, Record);
  SCHIR_ASSERT(Text == "five");
  foo::set_shape(Holder, foo::circle(6));
  foo::match_shape_holder(Holder, Record);
  SCHIR_ASSERT(Number == 6);

  // Overwrite the alternative of the holder with the one a variant holds.
  foo::set_shape(Holder, foo::shape(foo::label(std::string("seven"))));
  foo::match_shape_holder(Holder, Record);
  SCHIR_ASSERT(Text == "seven");
}

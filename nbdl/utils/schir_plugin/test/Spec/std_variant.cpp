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
#include <variant>
#include <vector>

namespace {
namespace foo {

using int_variant_t = std::variant<int>;
using nested_int_t = std::variant<int, std::variant<int>>;

// Hold a std::variant with a single alternative as a member.
struct int_holder {
  int_variant_t v;
};

// Add each value received to the total.
struct int_sum {
  int* total;

  void operator()(int N) const { *total += N; }
};

inline int twice(int N) { return N * 2; }
inline int variant_value(int_variant_t const& V) { return std::get<0>(V); }

#pragma schir_scheme
{
(import (nbdl spec))

(export-cpp match_lifted
            match_nested
            pass_lifted
            match_member
            sum_elements
            auto_lifted)

; // Keep a std::variant as the single alternative of its lifted store.
; // CHECK-LABEL: func.func private @"::foo::match_lifted"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"std::variant<int>">>
(define-fn match_lifted ((Sink : 'foo::int_sum) (V : 'foo::int_variant_t))
    -> ()
  (match (lift-store V)
    ('int => (lambda (X) (visit Sink (visit 'twice X)))))
  (return))

; // Keep a nested std::variant whose leaves are one type.
; // CHECK-LABEL: func.func private @"::foo::match_nested"
; // CHECK: "nbdl.lift_store"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"std::variant<int,
; // CHECK-SAME: std::variant<int>{{ ?}}>">>
(define-fn match_nested ((Sink : 'foo::int_sum) (V : 'foo::nested_int_t))
    -> ()
  (match (lift-store V)
    (else => (lambda (X) (visit Sink (visit 'twice X)))))
  (return))

; // Pass the std::variant itself when its store is unwrapped.
(define-fn pass_lifted ((V : 'foo::int_variant_t)) -> (!nbdl.unknown)
  (return (visit 'variant_value (lift-store V))))

; // Get a std::variant member as a store of the variant.
; // CHECK-LABEL: func.func private @"::foo::match_member"
; // CHECK: "nbdl.get"
; // CHECK-SAME: -> !nbdl.store<!nbdl.cpp<"std::variant<int>">>
(define-fn match_member ((Sink : 'foo::int_sum) (H : 'foo::int_holder))
    -> ()
  (match (get (lift-store H) '.v)
    (else => (lambda (X) (visit Sink (visit 'twice X)))))
  (return))

; // Match each std::variant element of a range.
(define-fn sum_elements ((Sink : 'foo::int_sum)
                         (Range : 'std::vector<foo::int_variant_t>)) -> ()
  (match-each (lift-store Range)
    (lambda (E)
      (match E
        (else => (lambda (X) (visit Sink X))))))
  (return))

; // Infer the std::variant itself from its lifted store.
; // CHECK-LABEL: func.func private @"::foo::auto_lifted"
; // CHECK: "nbdl.construct"
; // CHECK-SAME: -> !nbdl.cpp<"std::variant<int>">
(define-fn auto_lifted ((V : 'foo::int_variant_t)) -> (!nbdl.unknown)
  (return (construct !auto (lift-store V))))

(write-nbdl-module (finalize-module))
}
}  // namespace foo
}  // namespace

int main() {
  int Total = 0;
  foo::match_lifted(foo::int_sum{&Total}, foo::int_variant_t(3));
  SCHIR_ASSERT(Total == 6);

  Total = 0;
  foo::match_nested(foo::int_sum{&Total},
                    foo::nested_int_t(std::variant<int>(4)));
  SCHIR_ASSERT(Total == 8);
  Total = 0;
  foo::match_nested(foo::int_sum{&Total}, foo::nested_int_t(5));
  SCHIR_ASSERT(Total == 10);

  SCHIR_ASSERT(foo::pass_lifted(foo::int_variant_t(7)) == 7);

  Total = 0;
  foo::match_member(foo::int_sum{&Total},
                    foo::int_holder{foo::int_variant_t(9)});
  SCHIR_ASSERT(Total == 18);

  Total = 0;
  foo::sum_elements(foo::int_sum{&Total},
                    std::vector<foo::int_variant_t>{1, 2, 3});
  SCHIR_ASSERT(Total == 6);

  foo::int_variant_t Auto = foo::auto_lifted(foo::int_variant_t(11));
  SCHIR_ASSERT(std::get<int>(Auto) == 11);
}

// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fsyntax-only %s | FileCheck %s

#include <functional>
#include <nbdl/spec.hpp>

namespace {
namespace foo {
using int_or_float = nbdl::variant<int, float>;

struct inner {
  int_or_float value;
};

using inner_or_float = nbdl::variant<inner, float>;

struct path_source {
  inner_or_float value;
};

struct increment_t {
  template <typename T>
  void operator()(T&) const { }
};
inline constexpr increment_t increment{};
inline constexpr auto sink = [](auto&&) { };
} // namespace foo
} // namespace

// Check the names that each init function uses and that its struct gets as
// many members.

namespace {
namespace foo {
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))

(export-cpp by_procedure by_match_fn by_closure by_loop by_else
            by_visit_in_else by_path_else by_statements)

(define (add_member Ctx Name)
  (visit 'foo::increment
         (mut! (define-member Ctx Name 'int (init-args: 0)))))

; // Make a name for each call of a procedure.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_procedure
; // CHECK-NOT: nbdl.distinct_name
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_0">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_1">
; // CHECK-LABEL: sym_name = "::foo::by_procedure"
; // CHECK-COUNT-2: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_{{[01]}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define (add_by_procedure Ctx)
  (add_member Ctx (distinct-member-name)))

(define-context by_procedure ()
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
                          (add_by_procedure Ctx)
                          (add_by_procedure Ctx)))))

; // Make a name for each visit of a match-fn, also through another match-fn,
; // and keep the declaration in each match-fn.
; // CHECK-LABEL: nbdl.define_match_fn @add_one
; // CHECK: "nbdl.distinct_name"() <{type = !nbdl.member_name<"nbdl_tag_2">}>
; // CHECK-LABEL: nbdl.define_match_fn @add_two
; // CHECK-COUNT-2: "nbdl.distinct_name"() <{type = !nbdl.member_name<"nbdl_tag_2_{{[01]}}">}>
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_match_fn
; // CHECK-NOT: nbdl.distinct_name
; // CHECK-COUNT-4: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_2_{{[0-3]}}">
; // CHECK-NOT: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag
; // CHECK-LABEL: sym_name = "::foo::by_match_fn"
; // CHECK-COUNT-4: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_2_{{[0-3]}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-match-fn add_one (Ctx)
  (define Name (distinct-member-name))
  (add_member Ctx Name))

(define-match-fn add_two (Ctx)
  (visit add_one Ctx)
  (visit add_one Ctx))

(define-context by_match_fn ()
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
                          (visit add_two Ctx)
                          (visit add_two Ctx)))))

; // Make a name for each visit of a closure and share the name that its
; // enclosing match-fn makes.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_closure
; // CHECK-NOT: nbdl.distinct_name
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"[[SHARED:nbdl_tag_3_[0-9]+]]">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_4_[[K:[0-9]+]]">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"[[SHARED]]">
; // CHECK-NOT: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_4_[[K]]"
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_4_{{[0-9]+}}">
; // CHECK-LABEL: sym_name = "::foo::by_closure"
; // CHECK-COUNT-3: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_{{[34]}}_{{[0-9]+}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-match-fn visit_twice (Fn)
  (visit Fn)
  (visit Fn))

(define-match-fn add_by_closure (Ctx)
  (define Shared (distinct-member-name))
  (visit visit_twice
    (match-fn ()
      (add_member Ctx Shared)
      (add_member Ctx (distinct-member-name)))))

(define-context by_closure ()
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
                          (visit add_by_closure Ctx)))))

; // Make one name for all iterations of a recursive match-fn.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_loop
; // CHECK: "nbdl.loop"
; // CHECK-NOT: nbdl.distinct_name
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_5_0">
; // CHECK-NOT: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag
; // CHECK: "nbdl.continue"
; // CHECK-LABEL: sym_name = "::foo::by_loop"
; // CHECK: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_5_0">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-match-fn add_by_loop (N Ctx)
  (add_member Ctx (distinct-member-name))
  (match-if (visit '|std::equal_to<int>{}| N '|int{0}|)
    (noop N)
    (visit add_by_loop (visit '|std::minus<int>{}| N '|int{1}|) Ctx)))

(define-context by_loop ()
  (member: '.a 'int (init-args: 2)
           (init-store: (lambda (Self Ctx)
                          (visit add_by_loop Self Ctx)))))

; // Make a name for each alternative that an else covers and share the name
; // that is made outside of it.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_else
; // CHECK-NOT: nbdl.distinct_name
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_6">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_7_[[K0:[0-9]+]]">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_6">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_7_[[K1:[0-9]+]]">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_6">
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_7_[[K2:[0-9]+]]">
; // CHECK-LABEL: sym_name = "::foo::by_else"
; // CHECK-COUNT-4: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_{{6|7_[0-9]+}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-context by_else ()
  (member: '.value 'foo::int_or_float (init-args: 1))
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
    (define Shared (distinct-member-name))
    (match (get Ctx '.value)
      (else => (lambda (_)
        (add_member Ctx Shared)
        (add_member Ctx (distinct-member-name)))))))))

; // Make a name for each alternative in a match-fn that an else visits.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_visit_in_else
; // CHECK-NOT: nbdl.distinct_name
; // CHECK-COUNT-3: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_2_{{[0-9]+}}">
; // CHECK-NOT: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag
; // CHECK-LABEL: sym_name = "::foo::by_visit_in_else"
; // CHECK-COUNT-3: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_2_{{[0-9]+}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-context by_visit_in_else ()
  (member: '.value 'foo::int_or_float (init-args: 1))
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
    (match (get Ctx '.value)
      (else => (lambda (_) (visit add_one Ctx))))))))

; // Make a name for each alternative that the else of a path match covers.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_path_else
; // CHECK-NOT: nbdl.distinct_name
; // CHECK: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_8_{{[0-9]+}}">
; // CHECK-COUNT-4: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_9_{{[0-9]+}}">
; // CHECK-NOT: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag
; // CHECK-LABEL: sym_name = "::foo::by_path_else"
; // CHECK-COUNT-5: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_{{[89]_[0-9]+}}">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-context by_path_else ()
  (member: '.value 'foo::inner_or_float (init-args: 1.0))
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
    ; // Get the path from another root so it is not known to be selected.
    (match (get (lift-store (construct 'foo::path_source)) '.value)
      ('foo::inner => (lambda (Inner)
        (match (get Inner '.value)
          ('int => (lambda (Int)
            (match-path Ctx (get-path Int)
              (lambda (_) (add_member Ctx (distinct-member-name)))
              (lambda (_) (add_member Ctx (distinct-member-name))))))
          (else => noop))))
      (else => noop))))))

; // Use a name in more than one statement and keep a string of the same text.
; // CHECK-LABEL: func.func private @nbdl_struct_init_by_statements
; // CHECK-NOT: nbdl.distinct_name
; // CHECK-COUNT-2: "nbdl.member_name"() : () -> !nbdl.member_name<"nbdl_tag_10_0">
; // CHECK: "nbdl.literal"() <{value = "nbdl_tag_10"}>
; // CHECK-LABEL: sym_name = "::foo::by_statements"
; // CHECK: "nbdl.define_member"({{.*}}) <{key = !nbdl.member_name<"nbdl_tag_10_0">}>
; // CHECK-NOT: key = !nbdl.member_name<"nbdl_tag
; // CHECK: {nbdl.delayed_def}
(define-match-fn add_by_statements (Ctx)
  (define Name (distinct-member-name))
  (add_member Ctx Name)
  (visit 'foo::increment (mut! (get Ctx Name)))
  (visit 'foo::sink "nbdl_tag_10"))

(define-context by_statements ()
  (member: '.a 'int (init-args: 0)
           (init-store: (lambda (Self Ctx)
                          (visit add_by_statements Ctx)))))

(write-nbdl-module (finalize-module))
}
} // namespace foo
} // namespace

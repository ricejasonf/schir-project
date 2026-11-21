// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fsyntax-only %s | FileCheck %s

#include <nbdl/ext/std/unordered_map.hpp>
#include <nbdl/spec.hpp>
#include <string>
#include <unordered_map>

namespace {
namespace foo {

using int_or_text = nbdl::variant<int, std::string, float>;
using int_to_text = std::unordered_map<int, std::string>;

struct app {
  int plain;
  int_or_text either;
  int_to_text names;
  int selected;
};

// Receive a value.
struct sink { };

} // namespace foo
} // namespace

#pragma schir_scheme
{
(import (schir base) (schir mlir) (nbdl spec))

; // Fold a match of a node that an enclosing overload already selected.
; // CHECK-LABEL: @test_fold_by_hand(
; // CHECK: ^bb0(%[[A:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.visit"(%{{.*}}, %[[A]])
; // CHECK-NOT: "nbdl.match"
; // CHECK: func.func
(define-fn test_fold_by_hand ((S : 'foo::app) (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (match (get Root '.either)
         ('int => (lambda (X) (visit Sink X)))
         (else => noop))))
    (else => noop)))

; // Fold the match of the node of a path match on the same root.
; // CHECK-LABEL: @test_fold_match_path(
; // CHECK: ^bb0(%[[A:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"std::{{basic_string<.*>|string}}">>):
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.visit"(%{{.*}}, %[[A]])
; // CHECK-NOT: "nbdl.tag"
; // CHECK: func.func
(define-fn test_fold_match_path ((S : 'foo::app) (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('std::string =>
     (lambda (Text)
       (match-path Root (get-path Text)
         (lambda (X) (visit Sink X)))))
    (else => noop)))

; // Fold the match of a node with a nested path key.
; // CHECK-LABEL: @test_fold_nested_path(
; // CHECK: ^bb0(%[[A:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"std::{{basic_string<.*>|string}}">>):
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.visit"(%{{.*}}, %[[A]])
; // CHECK-NOT: "nbdl.tag"
; // CHECK: func.func
(define-fn test_fold_nested_path ((S : 'foo::app) (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.names (get Root '.selected))
    ('std::string =>
     (lambda (Name)
       (match-path Root (get-path Name)
         (lambda (X) (visit Sink X))
         (lambda (X) (noop X)))))
    (else => noop)))

; // Do not fold a match of a node from another root.
; // CHECK-LABEL: @test_no_fold_other_root(
; // CHECK: ^bb0(%{{.*}}: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK: "nbdl.match"
; // CHECK: ^bb0(%[[X:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK-NEXT: "nbdl.visit"(%{{.*}}, %[[X]])
(define-fn test_no_fold_other_root ((S : 'foo::app) (Proto : 'foo::app)
                                    (Sink : 'foo::sink)) -> ()
  (match (get (lift-store Proto) '.either)
    ('int =>
     (lambda (Int)
       (match (get (lift-store S) '.either)
         ('int => (lambda (X) (visit Sink X)))
         (else => noop))))
    (else => noop)))

; // Do not fold a match with a runtime key.
; // CHECK-LABEL: @test_no_fold_runtime_key(
; // CHECK: "nbdl.match"(%{{[0-9]+}}, %arg1)
; // CHECK: "nbdl.match"(%{{[0-9]+}}, %arg1)
(define-fn test_no_fold_runtime_key ((S : 'foo::app) (Key : 'int)
                                     (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.names Key)
    ('std::string =>
     (lambda (Name)
       (match (get Root '.names Key)
         ('std::string => (lambda (X) (visit Sink X)))
         (else => noop))))
    (else => noop)))

; // Do not fold a match after a mutation of the root.
; // CHECK-LABEL: @test_no_fold_mutation(
; // CHECK: mutArgs
; // CHECK: "nbdl.match"
; // CHECK: ^bb0(%[[X:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK-NEXT: "nbdl.visit"(%{{.*}}, %[[X]])
(define-fn test_no_fold_mutation ((S : 'foo::app) (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (visit Sink (mut! Root))
       (match (get Root '.either)
         ('int => (lambda (X) (visit Sink X)))
         (else => noop))))
    (else => noop)))

; // Do not fold a match after a mutation of the root in a nested match.
; // CHECK-LABEL: @test_no_fold_nested_mutation(
; // CHECK: mutArgs
; // CHECK: "nbdl.match"
; // CHECK: ^bb0(%[[X:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK-NEXT: "nbdl.visit"(%{{.*}}, %[[X]])
(define-fn test_no_fold_nested_mutation ((S : 'foo::app)
                                         (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (match (get Root '.plain)
         ('int =>
          (lambda (Plain)
            (visit Sink (mut! Plain))
            (match (get Root '.either)
              ('int => (lambda (X) (visit Sink X)))
              (else => noop)))))))
    (else => noop)))

; // Fold a match after a mutation of another root.
; // CHECK-LABEL: @test_fold_other_mutation(
; // CHECK: ^bb0(%[[A:arg[0-9]+]]: !nbdl.store<!nbdl.cpp<"int">>):
; // CHECK: mutArgs
; // CHECK-NOT: "nbdl.match"
; // CHECK: "nbdl.visit"(%{{.*}}, %[[A]])
(define-fn test_fold_other_mutation ((S : 'foo::app) (Other : 'foo::app)
                                     (Sink : 'foo::sink)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (visit Sink (mut! (lift-store Other)))
       (match (get Root '.either)
         ('int => (lambda (X) (visit Sink X)))
         (else => noop))))
    (else => noop)))

(write-nbdl-module (finalize-module))

} // schir_scheme

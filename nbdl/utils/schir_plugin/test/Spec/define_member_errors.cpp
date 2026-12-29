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
using int_or_float = nbdl::variant<int, float>;

// Expect each error of the inference passes as a note.
// expected-error@* 6 {{nbdl inference passes failed}}

// Use define-member as an operand.
// expected-error@+7 {{define-member cannot be used as an operand}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-match-fn use_as_operand (Self Ctx)
  (visit 'foo::ignore
         (define-member Ctx '.x 'int (init-args: 1))))
(finalize-module)
}

// Match a store in the init args.
// expected-error@+5 {{operation failed verification}}
// expected-note@+5 {{cannot match a store in the init args of a member: x}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-match-fn get_in_init_args (Self Ctx)
  (define-member Ctx '.x 'int (init-args: (get Ctx '.a))))
(finalize-module)
}

// Define a member in a function that is not an init function.
// expected-note@+5 {{member is not defined in the init function of a struct: x}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn not_init ((X : 'int)) -> ()
  (define-member (lift-store X) '.x 'int (init-args: 1))
  (return))
(finalize-module)
}

// Use a value of the init function in the init args and in an else that is
// copied, which is reported once.
// expected-note@+11 {{init args of a member cannot use a value of the init function: x}}
// expected-note@+14 {{init args of a member cannot use a value of the init function: y}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp local_value)
(define-struct local_value ()
  (member: '.v 'foo::int_or_float (init-args: 1))
  (member: '.a 'int (init-args: 1)
    (init-store:
      (lambda (Self Ctx)
        (define-member Ctx '.x 'int (init-args: Self))
        (match (get Ctx '.v)
          (else =>
            (lambda (V)
              (define-member Ctx '.y 'int (init-args: V)))))))))
(finalize-module)
}

// Define a member on a path.
// expected-error@+6 {{expecting a store}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-match-fn path_store (Self Ctx)
  (define-member (get Ctx '.a) '.x 'int (init-args: 1)))
(finalize-module)
}

// Define a member on a value that is not a store.
// expected-error@+6 {{expecting a store to define-member (see lift-store)}}
// expected-note@* {{error raised here}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-fn raw_value ((X : 'int)) -> ()
  (define-member X '.x 'int (init-args: 1))
  (return))
(finalize-module)
}

// Define a member on a child that has a member of the same name and on the
// value of a member.
// expected-note@+7 {{member must be defined on the struct of the init function: x}}
// expected-note@+15 {{member must be defined on the struct of the init function: y}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp child other_store)
(define-match-fn add_x (Ctx)
  (define-member Ctx '.x 'int (init-args: 1)))
(define-struct child ()
  (member: '.x 'int (init-args: 1)))
(define-struct other_store ()
  (member: '.child child (init-args:))
  (member: '.a 'int (init-args: 1)
    (init-store:
      (lambda (Self Ctx)
        (visit add_x (get Ctx '.child))
        (define-member Self '.y 'int (init-args: 1))))))
(finalize-module)
}

// Define a member in different ways.
// expected-note@+12 {{the other definition is here}}
// expected-note@+12 {{member is defined more than once in different ways: x}}
// expected-note@+7 {{the other definition is here}}
// expected-note@+11 {{member is defined more than once in different ways: a}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp different)
(define-struct different ()
  (member: '.a 'int (init-args: 1)
    (init-store:
      (lambda (Self Ctx)
        (define-member Ctx '.x 'int (init-args: 1))
        (define-member Ctx '.x 'int (init-args: 2))
        (define-member Ctx '.a 'long (init-args: 1))))))
(finalize-module)
}

// Define a member in a match of a member that does not exist.
// expected-note@+10 {{the enclosing match is here}}
// expected-note@+9 {{struct ::foo::unresolved_match has no member: b}}
// expected-note@+10 {{unable to resolve the definition of member: x}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp unresolved_match)
(define-struct unresolved_match ()
  (member: '.a 'int (init-args: 1)
    (init-store: (lambda (Self Ctx)
      (match (get Ctx '.b)
        ('int => (lambda (_)
          (define-member Ctx '.x 'int (init-args: 1)))))))))
(finalize-module)
}

// Define a stable member in a struct that is not stable.
// expected-note@+9 {{a struct with a stable member must be stable: x}}
#pragma schir_scheme
{
(import (nbdl spec) (nbdl spec context))
(export-cpp stable_s not_stable)
(define-context stable_s ())
(define-struct not_stable ()
  (member: '.a 'int (init-args: 1)
    (init-store: (lambda (Self Ctx)
      (define-member Ctx '.x stable_s (init-args:))))))
(finalize-module)
}
}  // namespace foo

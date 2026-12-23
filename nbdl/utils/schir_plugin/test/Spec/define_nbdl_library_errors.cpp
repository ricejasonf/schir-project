// RUN: rm -rf %t
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t \
// RUN:   -fsyntax-only -ferror-limit=0 -Xclang -verify %s

// Do not write files for a library with an error.
// RUN: not ls %t/_NBDL*

// Reject a library without a prebuilt module path.
// RUN: not clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fsyntax-only -DNO_PATH %s 2>&1 \
// RUN:   | FileCheck %s
// CHECK: error: {{.*}}define-nbdl-library requires a prebuilt module path

#include <nbdl/spec.hpp>

#ifdef NO_PATH
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error no-path)
  (import (nbdl spec)))
}
#else

// expected-note@* 0+ {{error raised here}}
// expected-note@* 0+ {{while expanding syntax}}

// Reject a library that is not at translation unit scope.
namespace foo {
// expected-error@+4 {{define-nbdl-library must be at translation unit scope}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error scope)
  (import (nbdl spec))
  (begin))
}
}

// Reject an exported function that C++ and C cannot link to.
// expected-error@+8 {{library function is not exported to C++ or C}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error not-exported)
  (import (nbdl spec))
  (export f)
  (begin
    (define-fn f () -> ('int)
      (return 5))))
}

// Reject a function that an exported match-fn refers to.
// expected-error@+8 {{library function is not exported to C++ or C}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error reachable)
  (import (nbdl spec))
  (export g)
  (begin
    (define-fn f () -> ('int)
      (return 5))
    (define-match-fn g (Fn)
      (visit Fn (visit f)))))
}

// Reject an exported function that is a C++ template.
// expected-error@+9 {{library function must have known parameter types}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error unknown-params)
  (import (nbdl spec))
  (export f)
  (export-cpp f)
  (begin
    (define-fn f ((A : !auto)) -> ('int)
      (return 5))))
}

// Reject an exported struct whose init function cannot be linked to.
// expected-error@+8 {{init function of library struct is not exported}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error init-store)
  (import (nbdl spec))
  (export s)
  (begin
    (define-struct s ()
      (member: '.x 'int (init-args: 0)
               (init-store: (lambda (Self Ctx) (noop Self)))))))
}

// Reject a second namespace.
// expected-error@+6 {{library has more than one namespace}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error two-namespaces)
  (import (nbdl spec))
  (namespace foo)
  (namespace bar))
}

// Reject an exported name that is not defined.
// expected-error@+6 {{exported name is not defined: nope}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error undefined)
  (import (nbdl spec))
  (export-cpp nope))
}

// Reject a definition that is not in a begin.
// expected-error@+6 {{identifier does not match}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error stray-definition)
  (import (nbdl spec))
  (define-fn f () -> ('int)
    (return 5)))
}

// Reject an unknown declaration.
// expected-error@+6 {{identifier does not match}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error unknown-declaration)
  (import (nbdl spec))
  (export-ccp f))
}
#endif

// RUN: rm -rf %t
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t \
// RUN:   -DOWNER -fsyntax-only %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t \
// RUN:   -fsyntax-only -ferror-limit=0 -Xclang -verify %s

// Do not write files for a library with an error.
// RUN: not ls %t/_NBDLL5Serror*

#include <nbdl/spec.hpp>

#ifdef OWNER
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (my store)
  (import (nbdl spec))
  (export-cpp f)
  (export (rename f renamed) visit-hidden)
  (begin
    (define-fn f ((A : 'int)) -> ('int)
      (return A))
    (define-fn hidden ((A : 'int)) -> ('int)
      (return A))
    (define-syntax visit-hidden
      (syntax-rules ()
        ((visit-hidden Arg) (visit hidden Arg))))))
}
#else

// expected-note@* 0+ {{error raised here}}
// expected-note@* 0+ {{while expanding syntax}}

// Reject an exported name that is imported.
// expected-error@+6 {{exported name is defined by another library (my store): renamed}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error imported-export)
  (import (nbdl spec) (my store))
  (export-cpp renamed))
}

// Reject a function that is not in the module of its library.
// expected-error@*:* {{definition is not exported by the library (my store): hidden}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error hidden)
  (import (nbdl spec) (my store))
  (export-cpp g)
  (begin
    (define-fn g ((A : 'int)) -> ('int)
      (return (visit-hidden A)))))
}

// Reject a function that is not defined by a nbdl library.
// expected-error@+16 {{library uses a definition that is not in a library: plain}}
#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir base) define-library))
(define-library (plain spec)
  (import (nbdl spec))
  (export plain)
  (begin
    (define-fn plain ((A : 'int)) -> ('int)
      (return A))))
(import (plain spec))
(define-nbdl-library (error plain-spec)
  (import (nbdl spec) (plain spec))
  (begin
    (define-fn g ((A : 'int)) -> ('int)
      (return (visit plain A)))))
}

// Reject the use of a library outside of a library.
// expected-error@+7 {{definition of a library may only be used by a library: f}}
#pragma schir_scheme
{
(import (nbdl spec) (my store))
(export-cpp h)
(define-fn h ((A : 'int)) -> ('int)
  (return
    (visit renamed A)))
(finalize-module)
}

// Reject a function of a library with an error.
// expected-error@+7 {{exported name is not defined: nope}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error broken)
  (import (nbdl spec))
  (export k)
  (export-cpp k nope)
  (begin
    (define-fn k ((A : 'int)) -> ('int)
      (return A))))
}

// expected-error@+7 {{library is not built because of an error: (error broken)}}
#pragma schir_scheme
{
(define-nbdl-library (error broken-user)
  (import (nbdl spec) (error broken))
  (begin
    (define-fn g ((A : 'int)) -> ('int)
      (return (visit k A)))))
}

// Reject a library that is not built.
// expected-error@* {{my/missing.sld}}
#pragma schir_scheme
{
(import (nbdl spec))
(define-nbdl-library (error missing)
  (import (nbdl spec) (my missing)))
}
#endif

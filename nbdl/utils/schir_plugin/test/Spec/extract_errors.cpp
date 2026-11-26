// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_SEQUENCED -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_SEQUENCED_MATCH_FN -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_NEVER_VISITED -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_NESTED_NEVER_VISITED -fsyntax-only -Xclang -verify %s

#include <nbdl/spec.hpp>

namespace foo {
struct sink {
  void operator()(int) const { }
};
}

// expected-error@* {{nbdl inference passes failed}}

#ifdef TEST_SEQUENCED
// expected-note@+7 {{'nbdl.extract' may not sequence operations in its body}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp sequenced)
(define-fn sequenced ((Sink : 'foo::sink) (I : 'int)) -> (!nbdl.unknown)
  (return (extract (yield)
            (visit Sink I)
            (visit yield I))))
(finalize-module)
}
#endif

#ifdef TEST_SEQUENCED_MATCH_FN
// expected-note@+6 {{'nbdl.extract' may not sequence operations in its body}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp sequenced_match_fn)
(define-match-fn yield_logged (K S X)
  (visit S X)
  (visit K X))
(define-fn sequenced_match_fn ((Sink : 'foo::sink) (I : 'int))
    -> (!nbdl.unknown)
  (return (extract (yield) (visit yield_logged yield Sink I))))
(finalize-module)
}
#endif

#ifdef TEST_NEVER_VISITED
// expected-note@+6 {{extract yields the empty type}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp never_visited)
(define-fn never_visited ((Sink : 'foo::sink)) -> (!nbdl.unknown)
  (return (extract (yield) (visit Sink 1))))
(finalize-module)
}
#endif

#ifdef TEST_NESTED_NEVER_VISITED
// expected-note@+9 {{extract yields the empty type}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp nested_never_visited)
(define-fn nested_never_visited ((Sink : 'foo::sink) (B : 'int) (I : 'int))
    -> (!nbdl.unknown)
  (return (extract (outer)
            (match-if B
              (visit outer (extract (inner) (visit Sink 1)))
              (visit outer I)))))
(finalize-module)
}
#endif

// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_NO_INIT_ARGS -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_SEVERAL_INIT_ARGS -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_STORE_ALTS -fsyntax-only -Xclang -verify %s

#include <nbdl/spec.hpp>

#ifdef TEST_NO_INIT_ARGS
// expected-error@* {{operation failed verification}}
// expected-note@+6 {{'nbdl.construct' op expecting a single init-arg to infer the type from}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp no_init_args)
(define-fn no_init_args () -> (!nbdl.unknown)
  (return (construct !auto)))
(finalize-module)
}
#endif

#ifdef TEST_SEVERAL_INIT_ARGS
// expected-error@* {{operation failed verification}}
// expected-note@+6 {{'nbdl.construct' op expecting a single init-arg to infer the type from}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp several_init_args)
(define-fn several_init_args ((I : 'int)) -> (!nbdl.unknown)
  (return (construct !auto I I)))
(finalize-module)
}
#endif

#ifdef TEST_STORE_ALTS
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+6 {{unable to infer a type from a store with several alternatives: '!nbdl.store<!nbdl.cpp<"int">, !nbdl.cpp<"float">>'}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp store_alts)
(define-fn store_alts ((B : 'int) (I : 'int) (F : 'float)) -> (!nbdl.unknown)
  (return (construct !auto
            (lift-store (extract (yield)
                          (match-if B
                            (visit yield I)
                            (visit yield F)))))))
(finalize-module)
}
#endif

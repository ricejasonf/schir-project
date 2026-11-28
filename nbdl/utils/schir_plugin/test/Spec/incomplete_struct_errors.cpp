// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_FUNC_RESULT -fsyntax-only -Xclang -verify %s
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -DTEST_MEMBER -fsyntax-only -Xclang -verify %s

#include <nbdl/spec.hpp>

namespace foo {

inline int add_one(int X) {
  return X + 1;
}

template <typename T>
int take(T const& X) {
  return X.v;
}

// Leave a C++ visit with a forward-declared struct argument unresolved.

#ifdef TEST_FUNC_RESULT
// expected-error@* {{nbdl inference passes failed}}
// expected-note@+9 {{unable to infer result type of function: ::foo::user}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp holder_s user)
(define-struct holder_s ()
  (member: '.v !auto
    (init-args: (extract (yield)
                  (visit yield (visit 'foo::add_one (construct 'int 3)))))))
(define-fn user ((H : holder_s)) -> (!nbdl.unknown)
  (return (visit 'foo::take H)))
(finalize-module)
}
#endif

#ifdef TEST_MEMBER
// expected-error@+9 {{struct ::foo::user has a member whose type is not inferred: n}}
#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp holder_s user)
(define-struct holder_s ()
  (member: '.v !auto
    (init-args: (extract (yield)
                  (visit yield (visit 'foo::add_one (construct 'int 3)))))))
(define-struct user ()
  (member: '.n !auto (init-args: (visit 'foo::take (construct holder_s)))))
(finalize-module)
}
#endif

}  // namespace foo

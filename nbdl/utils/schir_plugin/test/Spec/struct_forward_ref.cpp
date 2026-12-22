// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t
// RUN: %t

//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

// Refer to structs before their definitions.

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

namespace foo {

template <typename T>
struct ref {
  T& value;
};

#pragma schir_scheme
{
(import (nbdl spec))
(export-cpp first second self_ref tag_user later_tag)

; // Refer to each other in init params.
(define-struct first ((X : 'int) (S : (& second)))
  (member: '.x 'int (init-args: X))
  (member: '.s "foo::ref<foo::second>" (init-args: S)))
(define-struct second ((X : 'int) (F : (& first)))
  (member: '.x 'int (init-args: X))
  (member: '.f "foo::ref<foo::first>" (init-args: F)))

; // Refer to the struct itself.
(define-struct self_ref ((X : 'int) (S : (& self_ref)))
  (member: '.x 'int (init-args: X))
  (member: '.s "foo::ref<foo::self_ref>" (init-args: S)))

; // Refer to a later struct without members.
(define-struct tag_user ((T : (& later_tag)))
  (member: '.t "foo::ref<foo::later_tag>" (init-args: T)))
(define-struct later_tag ())
(finalize-module)
}

}  // namespace foo

int main() {
  alignas(foo::second) unsigned char Buffer[sizeof(foo::second)];
  auto& SecondRef = reinterpret_cast<foo::second&>(Buffer);
  foo::first First(1, SecondRef);
  auto* Second = new (Buffer) foo::second(2, First);
  SCHIR_ASSERT(&First.s.value == Second);
  SCHIR_ASSERT(&Second->f.value == &First);
  SCHIR_ASSERT(Second->f.value.x == 1);

  foo::self_ref Self(3, Self);
  SCHIR_ASSERT(&Self.s.value == &Self);

  foo::later_tag Tag;
  foo::tag_user User(Tag);
  SCHIR_ASSERT(&User.t.value == &Tag);
}

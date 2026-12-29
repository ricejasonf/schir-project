// RUN: rm -rf %t && mkdir -p %t
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -Wall -Werror -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -DOTHER -c %s -o %t/other.o
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -Wall -Werror -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -c %s -o %t/main.o
// RUN: clang++ %t/other.o %t/main.o -o %t/main
// RUN: %t/main

// Define different functions and structs of the same names in two translation
// units.

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <vector>

struct ping { };

struct add_t {
  int amount;

  void operator()(int& X) const { X += amount; }
};

#if defined(OTHER)
inline constexpr int unit_value = 2;
using unit_number = double;
#define CHECK_UNIT check_other
#else
inline constexpr int unit_value = 1;
using unit_number = int;
#define CHECK_UNIT check_main
#endif

namespace {
constexpr add_t add_unit{unit_value};

struct int_sink {
  int* dest;

  void operator()(int X) const { *dest = X + unit_value; }
};
}  // namespace

void check_other();

namespace foo {
#if defined(OTHER)
#pragma schir_scheme
{
(import (nbdl spec))
(define c-op-name "arith.addi")
}
#else
#pragma schir_scheme
{
(import (nbdl spec))
(define c-op-name "arith.subi")
}
#endif

#pragma schir_scheme
{
(import (nbdl spec)
        (only (schir mlir) create-op result))

(define i32 (type "i32"))
(export-cpp get_unit visit_unit unit_app unit_data unit_alias unit_tag
            tag_value send)
(export-c combine)
(export-c-internal combine_internal)

(define-fn get_unit () -> ('int)
  (return 'unit_value))

(define-match-fn visit_unit (X Fn)
  (visit Fn X))

(define-fn combine_internal ((A : i32) (B : i32)) -> (i32)
  (return (result (create-op c-op-name
                             (loc: 0)
                             (operands: A B)
                             (attributes:)
                             (result-types: i32)))))

(define-fn combine ((A : i32) (B : i32)) -> (i32)
  (return (visit combine_internal A B)))

(define-match-fn on_ping (Count Msg)
  (visit 'add_unit (mut! Count)))

(define-fn send ((Count : (& unit_app))) -> ()
  (listen 'ping (get (lift-store Count) '.count) on_ping)
  (notify (lift-store Count) (lift-store (construct 'ping)))
  (return))

; // Run a different init function.
(define-struct unit_app ()
  (member: '.count 'int (init-args: 0)
           (init-store: (lambda (Count Ctx)
                          (visit 'add_unit (mut! Count))))))

; // Hold a member of a different type.
(define-struct unit_data ()
  (member: '.number 'unit_number (init-args: 'unit_value)))
(define-alias unit_alias 'unit_number)

(define-struct unit_tag ())
(define-fn tag_value ((Tag : unit_tag)) -> ('int)
  (return 'unit_value))

(finalize-module)
}
}  // namespace foo

void CHECK_UNIT() {
  SCHIR_ASSERT(foo::get_unit() == unit_value);
  SCHIR_ASSERT(foo::combine(7, 2) == (unit_value == 2 ? 9 : 5));

  int Result = 0;
  foo::visit_unit(5, int_sink{&Result});
  SCHIR_ASSERT(Result == 5 + unit_value);

  foo::unit_app App;
  SCHIR_ASSERT(App.count == unit_value);
  foo::send(App);
  SCHIR_ASSERT(App.count == 2 * unit_value);

  // Instantiate a template with a struct.
  std::vector<foo::unit_data> Data(3);
  for (foo::unit_data& D : Data)
    SCHIR_ASSERT(D.number == unit_value);
  foo::unit_alias Alias(unit_number{unit_value});
  SCHIR_ASSERT(Alias.nbdl_get_strong_alias_value() == unit_value);
  SCHIR_ASSERT(foo::tag_value(foo::unit_tag{}) == unit_value);
}

#if !defined(OTHER)
int main() {
  check_main();
  check_other();
}
#endif

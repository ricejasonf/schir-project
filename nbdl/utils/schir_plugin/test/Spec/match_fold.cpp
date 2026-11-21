// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so \
// RUN:   -fpass-plugin=SchirLLVMPass.so \
// RUN:   %s -o %t
// RUN: %t

#include <nbdl/spec.hpp>
#include <nbdl/tags.hpp>
#include <schir/SCHIR_ASSERT.h>
#include <string>

namespace {
namespace foo {

using int_or_text = nbdl::variant<int, std::string>;

struct app {
  int_or_text either;
};

struct result {
  int value = 0;
  std::string text;
  bool not_matched = false;
};

// Record the value or the else of a match.
struct recorder {
  result* r;

  void operator()(int value) const { r->value = value; }
  void operator()(std::string const& text) const { r->text = text; }
  void operator()(nbdl::not_matched) const { r->not_matched = true; }
  void operator()(nbdl::unresolved) const { }
};

// Set the variant to its text alternative.
struct set_text {
  void operator()(app& a) const { a.either = std::string("text"); }
};

#pragma schir_scheme
{
(import (schir base) (schir mlir) (nbdl spec))

(export-cpp match_again match_path_again match_after_set)

; // Match the node that an enclosing overload selected again.
(define-fn match_again ((S : 'foo::app) (Rec : 'foo::recorder)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (match (get Root '.either)
         ('int => (lambda (X) (visit Rec X)))
         (else => noop))))
    (else => noop)))

; // Match the path of the node that an enclosing overload selected.
(define-fn match_path_again ((S : 'foo::app) (Rec : 'foo::recorder)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('std::string =>
     (lambda (Text)
       (match-path Root (get-path Text)
         (lambda (X) (visit Rec X))
         (lambda (X) (visit Rec X)))))
    (else => noop)))

; // Match the node again after a mutation that changes its alternative.
(define-fn match_after_set ((S : 'foo::app) (Set : 'foo::set_text)
                            (Rec : 'foo::recorder)) -> ()
  (define Root (lift-store S))
  (match (get Root '.either)
    ('int =>
     (lambda (Int)
       (visit Set (mut! Root))
       (match (get Root '.either)
         ('int => (lambda (X) (visit Rec X)))
         (else => (lambda (X) (visit Rec X))))))
    (else => noop)))

(finalize-module)
}

} // namespace foo
} // namespace

int main() {
  {
    foo::app App{.either = 42};
    foo::result R;
    foo::match_again(App, foo::recorder{&R});
    SCHIR_ASSERT(R.value == 42);
  }
  {
    foo::app App{.either = std::string("name")};
    foo::result R;
    foo::match_path_again(App, foo::recorder{&R});
    SCHIR_ASSERT(R.text == "name" && !R.not_matched);
  }
  {
    foo::app App{.either = 42};
    foo::result R;
    foo::match_after_set(App, foo::set_text{}, foo::recorder{&R});
    SCHIR_ASSERT(R.value == 0 && R.text == "text");
  }
}

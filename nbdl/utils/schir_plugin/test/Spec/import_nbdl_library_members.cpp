// RUN: rm -rf %t && mkdir -p %t

// Build the libraries in one translation unit.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -DOWNER -c %s -o %t/owner.o

// Visit their match-fns in another one.
// RUN: clang++ -std=c++26 -I %schir_module_path -I %nbdl_module_path \
// RUN:   -fplugin=SchirClang.so -fpass-plugin=SchirLLVMPass.so \
// RUN:   -fplugin-arg-SchirClang-prebuilt-module-path=%t/bc \
// RUN:   -c %s -o %t/user.o
// RUN: clang++ %t/owner.o %t/user.o -o %t/user
// RUN: %t/user

#include <nbdl/spec.hpp>
#include <schir/SCHIR_ASSERT.h>

struct ping { };

struct increment_t {
  void operator()(int& Count) const { ++Count; }
};
inline constexpr increment_t increment{};

#if defined(OWNER)
#pragma schir_scheme
{
(import (nbdl spec))

(define-nbdl-library (my counts)
  (import (nbdl spec) (nbdl spec context))
  (namespace foo::counts)
  (export-cpp owned send_owned)
  (export add_count owned)
  (begin
    (define-match-fn on_ping (Count Msg)
      (visit 'increment (mut! Count)))
    (define-match-fn add_count (Ctx)
      (define Count
        (define-member Ctx (distinct-member-name) 'int (init-args: 10)))
      (listen 'ping Count on_ping))

    ; // Define the members of a struct of the library.
    (define-context owned ()
      (member: '.a 'int (init-args: 0)
               (init-store: (lambda (Self Ctx)
                              (visit add_count Ctx)
                              (visit add_count Ctx)))))
    (define-fn send_owned ((App : (& owned)) (Msg : 'ping)) -> ()
      (notify (lift-store App) (lift-store Msg))
      (return))))

; // Make a name in another library.
(define-nbdl-library (my totals)
  (import (nbdl spec))
  (export add_total)
  (begin
    (define-match-fn add_total (Ctx)
      (define Total
        (define-member Ctx (distinct-member-name) 'int (init-args: 20)))
      (visit 'increment (mut! Total)))))
}

#else
#pragma schir_scheme
{
(import (nbdl spec))

(define-nbdl-library (my user)
  (import (nbdl spec) (nbdl spec context) (my counts) (my totals))
  (namespace user)
  (export-cpp app holder send_ping)
  (begin
    (define-context app ()
      (member: '.a 'int (init-args: 0)
               (init-store: (lambda (Self Ctx)
                              (visit add_count Ctx)
                              (visit add_total Ctx)
                              (visit add_count Ctx)
                              (visit 'increment
                                (mut! (define-member Ctx (distinct-member-name)
                                        'int (init-args: 30))))))))
    ; // Contain a struct of the other library.
    (define-context holder ()
      (member: '.child owned (init-args:)))
    (define-fn send_ping ((App : (& app)) (Msg : 'ping)) -> ()
      (notify (lift-store App) (lift-store Msg))
      (return))))
}

// Count the members of type int that are equal to Value.
template <typename S>
int count_members(S const& Object, int Value) {
  auto const& [...Xs] = Object;
  return (0 + ... + int(Xs == Value));
}

// Get the number of members.
template <typename S>
int size(S const& Object) {
  auto const& [...Xs] = Object;
  return sizeof...(Xs);
}

int main() {
  user::app App;
  SCHIR_ASSERT(size(App) == 5);
  user::send_ping(App, ping{});
  SCHIR_ASSERT(count_members(App, 11) == 2);
  SCHIR_ASSERT(count_members(App, 21) == 1);
  SCHIR_ASSERT(count_members(App, 31) == 1);

  user::holder Holder;
  SCHIR_ASSERT(size(Holder.child) == 3);
  foo::counts::send_owned(Holder.child, ping{});
  SCHIR_ASSERT(count_members(Holder.child, 11) == 2);
}
#endif

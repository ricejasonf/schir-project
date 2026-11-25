//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//
#ifndef NBDL_RAW_VARIANT_HPP
#define NBDL_RAW_VARIANT_HPP

#include <nbdl/ext/std/variant.hpp>
#include <nbdl/match.hpp>

#include <variant>

namespace nbdl {
  // Hold one of the distinct types T..., flattened when lifted to a store.
  template <typename ...T>
  struct raw_variant : std::variant<T...> {
    using std::variant<T...>::variant;
    using std::variant<T...>::operator=;
  };

  // Match the alternative like a std::variant.
  template <typename ...T>
  struct match_impl<raw_variant<T...>>
    : match_impl<std::variant<T...>>
  { };
}

#endif

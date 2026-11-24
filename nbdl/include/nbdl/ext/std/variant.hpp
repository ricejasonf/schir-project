//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//
#ifndef NBDL_EXT_STD_VARIANT
#define NBDL_EXT_STD_VARIANT

#include <nbdl/concept/Store.hpp>
#include <nbdl/match.hpp>

#include <utility>
#include <variant>

namespace nbdl
{
  template <typename ...T>
  struct match_impl<std::variant<T...>>
  {
    // Match the alternative, recursing into an alternative that is a store.
    template <typename Store, typename Fn>
    static constexpr void apply(Store&& s, Fn&& fn)
    {
      std::visit([&](auto&& alt)
      {
        if constexpr(nbdl::Store<decltype(alt)>)
        {
          nbdl::match(std::forward<decltype(alt)>(alt), std::forward<Fn>(fn));
        }
        else
        {
          std::forward<Fn>(fn)(std::forward<decltype(alt)>(alt));
        }
      }, std::forward<Store>(s));
    }
  };
}

#endif

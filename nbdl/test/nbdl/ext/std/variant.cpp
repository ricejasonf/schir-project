//
// Copyright Jason Rice 2026
// Distributed under the Boost Software License, Version 1.0.
// (See accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)
//

#include <nbdl/ext/std/variant.hpp>
#include <nbdl/match.hpp>

#include <boost/hana.hpp>
#include <catch.hpp>
#include <string>
#include <variant>

namespace hana = boost::hana;

TEST_CASE("Match the alternative of an std::variant.", "[ext]")
{
  std::variant<int, std::string> var = std::string("hello");

  {
    bool result = false;
    nbdl::match(var, hana::overload_linearly(
      [](int) { }
    , [&](std::string& x)
      {
        result = x == "hello";
        x += '!';
      }
    ));
    CHECK(result);
    CHECK(std::get<std::string>(var) == std::string("hello!"));
  }
  {
    var = 42;
    int result = 0;
    nbdl::match(var, hana::overload_linearly(
      [&](int x) { result = x; }
    , [](std::string const&) { }
    ));
    CHECK(result == 42);
  }
}

TEST_CASE("Match an alternative of an std::variant that is a store.", "[ext]")
{
  using inner = std::variant<int, float>;
  std::variant<inner, std::string> var = inner(2.5f);

  float result = 0;
  nbdl::match(var, hana::overload_linearly(
    [&](float x) { result = x; }
  , [](auto const&) { }
  ));
  CHECK(result == 2.5f);
}

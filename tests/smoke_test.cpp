#include <catch2/catch_test_macros.hpp>

#include <hvda/Version.h>

#include <string>

TEST_CASE("version_string_set", "[smoke]")
{
    REQUIRE(std::string(hvda::kVersionString) == "0.1.0");
}

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "polyarb/arb.hpp"

using namespace polyarb;
using Catch::Approx;
using Book = std::vector<Level>;

namespace {
std::vector<Leg> legs(const std::vector<Book>& books, double fee_rate = 0) {
    std::vector<Leg> out;
    for (const auto& b : books) out.push_back({b, {fee_rate}});
    return out;
}
}  // namespace

TEST_CASE("all-YES basket needs the asks to sum below $1") {
    std::vector<Book> b{{{0.50, 100}}, {{0.30, 40}}, {{0.15, 60}}};  // sum 0.95
    auto r = walk_all_yes(legs(b));
    REQUIRE(r);
    CHECK(r->sets == 40);  // the thinnest leg limits it
    CHECK(r->payout == Approx(40));
    CHECK(r->profit == Approx(0.05 * 40));
    CHECK(r->min_legs == 3);

    std::vector<Book> fair{{{0.50, 100}}, {{0.35, 40}}, {{0.15, 60}}};  // sum 1.00
    CHECK_FALSE(walk_all_yes(legs(fair)));
}

TEST_CASE("all-YES is impossible when any outcome has no sellers") {
    std::vector<Book> b{{{0.10, 100}}, {{0.10, 100}}, {}};
    CHECK_FALSE(walk_all_yes(legs(b)));
}

TEST_CASE("all-YES walks depth until the edge is gone") {
    std::vector<Book> b{{{0.40, 10}, {0.45, 100}}, {{0.50, 100}}};  // 0.90 for 10, then 0.95
    auto r = walk_all_yes(legs(b), {.min_edge = 0.06});
    REQUIRE(r);
    CHECK(r->sets == 10);
}

TEST_CASE("NO set with no edge returns nothing") {
    // NO asks 0.70 and 0.40: cost 1.10 for a guaranteed 1.00 back.
    CHECK_FALSE(walk_no_set(legs({{{0.70, 50}}, {{0.40, 50}}})));
}

TEST_CASE("NO set profit = sum(1 - ask) - 1, and shrinks as legs run dry") {
    // NO asks 0.30, 0.40, 0.50 -> sum(1 - a) = 0.7 + 0.6 + 0.5 = 1.8 -> edge 0.8 per basket.
    std::vector<Book> b{{{0.30, 10}}, {{0.40, 20}}, {{0.50, 30}}};
    auto r = walk_no_set(legs(b));
    REQUIRE(r);
    // First 10 baskets use all three legs: cost 1.2, pay 2 -> +0.8 each.
    // Then leg 0 is empty: legs 1 and 2 cost 0.9, pay 1 -> +0.1 each for 10 more.
    CHECK(r->sets == 20);
    CHECK(r->profit == Approx(10 * 0.8 + 10 * 0.1));
    CHECK(r->max_legs == 3);
    CHECK(r->min_legs == 2);
}

TEST_CASE("NO set leaves out a NO priced at a full dollar") {
    // A NO at 1.00 adds 1 - 1.00 = 0, so it stays out of the basket.
    std::vector<Book> b{{{0.30, 10}}, {{0.30, 10}}, {{1.00, 10}}};
    auto r = walk_no_set(legs(b));
    REQUIRE(r);
    CHECK(r->max_legs == 2);
    CHECK(r->profit == Approx(10 * (0.7 + 0.7 - 1)));
}

TEST_CASE("a fee never makes a NO leg worthless by itself") {
    // fee = rate * a * (1 - a) < (1 - a), so even a 0.999 NO still adds value at rate 0.05.
    std::vector<Book> b{{{0.30, 10}}, {{0.30, 10}}, {{0.999, 10}}};
    auto r = walk_no_set(legs(b, 0.05));
    REQUIRE(r);
    CHECK(r->max_legs == 3);
    CHECK(taker_fee(0.999, 1, {0.05}) < 1 - 0.999);
}

TEST_CASE("fees are charged per leg at its own price") {
    std::vector<Book> b{{{0.40, 10}}, {{0.50, 10}}};  // all-YES: 0.90 + fees
    auto r = walk_all_yes(legs(b, 0.05));
    REQUIRE(r);
    CHECK(r->fees == Approx(10 * 0.05 * (0.40 * 0.60 + 0.50 * 0.50)));
    CHECK(r->profit == Approx(10 * 0.10 - r->fees));
}

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "polyarb/screen.hpp"

using namespace polyarb;
using Catch::Approx;

namespace {
OutcomeSeries series(std::vector<std::pair<std::int64_t, double>> pts, double fee_rate = 0) {
    OutcomeSeries o;
    for (auto [t, p] : pts) o.yes.push_back({t, p, 60});
    o.fee = {fee_rate};
    return o;
}
}  // namespace

TEST_CASE("sums are sampled on a common grid with prices carried forward") {
    std::vector<OutcomeSeries> ev{
        series({{0, 0.50}, {7200, 0.60}}),
        series({{0, 0.30}, {3600, 0.25}, {7200, 0.25}}),
        series({{0, 0.20}, {7200, 0.15}}),
    };
    auto s = event_sums(ev, {.bucket = 3600, .max_stale = 7200});
    REQUIRE(s.size() == 3);
    CHECK(s[0].sum == Approx(1.00));
    CHECK(s[1].sum == Approx(0.95));  // only the second outcome moved; others carried forward
    CHECK(s[1].buy_yes_edge == Approx(0.05));
    CHECK(s[2].sum == Approx(1.00));
}

TEST_CASE("the grid starts once every outcome has a price") {
    // An augmented event: the third outcome is only listed at t = 7200.
    std::vector<OutcomeSeries> ev{
        series({{0, 0.6}, {10800, 0.6}}),
        series({{0, 0.4}, {10800, 0.3}}),
        series({{7200, 0.1}, {10800, 0.1}}),
    };
    auto s = event_sums(ev, {.bucket = 3600, .max_stale = 7200});
    REQUIRE(s.size() == 2);
    CHECK(s.front().ts == 7200);
}

TEST_CASE("stale prices are skipped rather than trusted") {
    std::vector<OutcomeSeries> ev{series({{0, 0.5}, {36000, 0.5}}), series({{0, 0.5}, {36000, 0.5}})};
    auto s = event_sums(ev, {.bucket = 3600, .max_stale = 7200});
    // t = 0, 3600, 7200 are fresh; 10800 .. 32400 are too old; 36000 is fresh again.
    CHECK(s.size() == 4);
}

TEST_CASE("buy-every-NO edge and fees") {
    std::vector<OutcomeSeries> ev{series({{0, 0.60}, {3600, 0.60}}, 0.05),
                                  series({{0, 0.50}, {3600, 0.50}}, 0.05)};
    auto s = event_sums(ev, {.bucket = 3600, .max_stale = 3600});
    REQUIRE_FALSE(s.empty());
    const double fees = 0.05 * (0.6 * 0.4 + 0.5 * 0.5);
    CHECK(s[0].buy_no_edge == Approx(0.10 - fees));
    CHECK(s[0].buy_yes_edge == Approx(-0.10 - fees));
}

TEST_CASE("an outcome with no data makes the event unscreenable") {
    std::vector<OutcomeSeries> ev{series({{0, 0.5}}), OutcomeSeries{}};
    CHECK(event_sums(ev).empty());
}

TEST_CASE("summarize counts edge time and the longest unbroken stretch") {
    std::vector<SumSample> s{
        {0, 0.97, 0.03, -0.03}, {3600, 0.96, 0.04, -0.04}, {7200, 1.00, 0.0, 0.0},
        {10800, 0.98, 0.02, -0.02}, {18000, 0.98, 0.02, -0.02},  // gap before 18000
    };
    auto st = summarize(s, 3600, 0.01);
    CHECK(st.samples == 5);
    CHECK(st.buy_yes_share == Approx(0.8));
    CHECK(st.buy_no_share == 0);
    CHECK(st.best_buy_yes == Approx(0.04));
    CHECK(st.longest_edge_hours == Approx(2.0));
    CHECK(st.median_sum == Approx(0.98));
    CHECK(st.min_sum == Approx(0.96));
}

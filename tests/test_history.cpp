#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>

#include "polyarb/history.hpp"
#include "polyarb/log.hpp"

using namespace polyarb;
namespace fs = std::filesystem;

// Trimmed from a real /v2/trades response.
static const char* kTrades = R"({"data":[
  {"timestamp":1797805946,"side":"BUY","price":0.5099998215,"size":1.960785,"outcome":"Rams",
   "outcome_index":1,"token_id":"6135","transaction_hash":"0x1af3","proxy_wallet":"0xaaa","title":"x"},
  {"timestamp":1797805900,"side":"SELL","price":0.49,"size":10,"outcome_index":0,
   "token_id":"7000","transaction_hash":"0x2bb","proxy_wallet":"0xbbb"}],
  "pagination":{"limit":2,"has_more":true,"next_cursor":"abc123"}})";

TEST_CASE("parse_trades_page reads fills and the next cursor") {
    std::vector<Trade> t;
    auto next = parse_trades_page(kTrades, t);
    CHECK(next == "abc123");
    REQUIRE(t.size() == 2);
    CHECK(t[0].ts == 1797805946);
    CHECK(t[0].side == 'B');
    CHECK(t[0].price == Catch::Approx(0.51).margin(1e-6));
    CHECK(t[1].side == 'S');
    CHECK(t[1].outcome_index == 0);
}

TEST_CASE("last page has no cursor; API errors throw") {
    std::vector<Trade> t;
    CHECK_FALSE(parse_trades_page(R"({"data":[],"pagination":{"has_more":false,"next_cursor":null}})", t));
    CHECK_THROWS(parse_trades_page(R"({"error":"rate limited","code":"rate_limited"})", t));
    std::vector<PricePoint> p;
    CHECK_THROWS(parse_prices_page(R"({"error":"'start' to 'end' must span at most 15 days"})", p));
}

TEST_CASE("parse_prices_page reads points with their resolution") {
    std::vector<PricePoint> p;
    parse_prices_page(R"({"data":[{"timestamp":1704412800,"price":0.5,"resolution_seconds":43200}],
                          "pagination":{"next_cursor":null}})", p);
    REQUIRE(p.size() == 1);
    CHECK(p[0].resolution == 43200);
}

TEST_CASE("merge_trades sorts oldest first and drops repeats from overlapping fetches") {
    std::vector<Trade> have;
    parse_trades_page(kTrades, have);
    std::vector<Trade> again;
    parse_trades_page(kTrades, again);
    again.push_back({1797806000, "6135", 'B', 0.52, 3, 1, "0x3cc", "0xccc"});
    CHECK(merge_trades(have, again) == 1);
    REQUIRE(have.size() == 3);
    CHECK(have.front().ts == 1797805900);
    CHECK(have.back().ts == 1797806000);
}

TEST_CASE("two fills in one transaction are both kept") {
    std::vector<Trade> have;
    merge_trades(have, {{100, "A", 'B', 0.5, 10, 0, "0xsame", "0x1"},
                        {100, "A", 'B', 0.5, 4, 0, "0xsame", "0x1"}});
    CHECK(have.size() == 2);
}

TEST_CASE("merge_prices keeps the finest resolution for each timestamp") {
    std::vector<PricePoint> have{{0, 0.40, 60}, {60, 0.41, 60}};
    // Later the API only has 12-hour data for that day: it must not replace our 1-minute points.
    CHECK(merge_prices(have, {{0, 0.45, 43200}, {43200, 0.5, 43200}}) == 1);
    REQUIRE(have.size() == 3);
    CHECK(have[0].resolution == 60);
    CHECK(have[0].price == 0.40);
    CHECK(have[2].ts == 43200);
}

TEST_CASE("CSV cache round-trips") {
    const fs::path dir = fs::temp_directory_path() / ("polyarb_hist_" + std::to_string(now_ns()));
    std::vector<Trade> t;
    parse_trades_page(kTrades, t);
    merge_trades(t, {});
    save_trades_csv(dir / "t.csv", t);
    auto back = load_trades_csv(dir / "t.csv");
    REQUIRE(back.size() == 2);
    CHECK(back[1].key() == t[1].key());

    save_prices_csv(dir / "p.csv", {{0, 0.25, 60}});
    auto pb = load_prices_csv(dir / "p.csv");
    REQUIRE(pb.size() == 1);
    CHECK(pb[0].price == 0.25);
    CHECK(load_trades_csv(dir / "missing.csv").empty());
    fs::remove_all(dir);
}

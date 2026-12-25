// Parser tests on trimmed-down real API responses (no network).
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "polyarb/client.hpp"

using namespace polyarb;
using Catch::Approx;

static const char* kMarkets = R"([
  {"slug": "fed-hike", "question": "Fed hike?", "outcomes": "[\"Yes\", \"No\"]",
   "clobTokenIds": "[\"111\", \"222\"]", "enableOrderBook": true, "acceptingOrders": true,
   "volume24hr": 5000.5, "negRisk": false, "feesEnabled": true,
   "feeSchedule": {"rate": 0.05, "exponent": 1, "takerOnly": true, "rebateRate": 0.15}},
  {"slug": "three-way", "outcomes": "[\"A\", \"B\", \"C\"]", "clobTokenIds": "[\"1\",\"2\",\"3\"]",
   "enableOrderBook": true, "volume24hr": 9000},
  {"slug": "no-book", "outcomes": "[\"Yes\", \"No\"]", "clobTokenIds": "[\"3\",\"4\"]",
   "enableOrderBook": false, "volume24hr": 9000},
  {"slug": "closed-to-orders", "outcomes": "[\"Yes\", \"No\"]", "clobTokenIds": "[\"5\",\"6\"]",
   "enableOrderBook": true, "acceptingOrders": false, "volume24hr": 9000},
  {"slug": "thin", "outcomes": "[\"Yes\", \"No\"]", "clobTokenIds": "[\"7\",\"8\"]",
   "enableOrderBook": true, "volume24hr": "12", "negRisk": true}
])";

TEST_CASE("parse_markets_page keeps only tradable binary markets") {
    std::vector<BinaryMarket> out;
    const PageInfo info = parse_markets_page(kMarkets, 0, out);
    CHECK(info.rows == 5);
    CHECK(info.lowest_volume_24h == 12);
    REQUIRE(out.size() == 2);
    CHECK(out[0].slug == "fed-hike");
    CHECK(out[0].outcomes[1] == "No");
    CHECK(out[0].token_ids[0] == "111");
    CHECK(out[0].fee.rate == 0.05);
    CHECK(out[1].fee.rate == 0);  // no feesEnabled -> fee-free
    CHECK(out[0].volume_24h == Approx(5000.5));
    CHECK(out[1].slug == "thin");
    CHECK(out[1].volume_24h == 12);  // numeric strings are accepted
    CHECK(out[1].neg_risk);
}

TEST_CASE("parse_markets_page applies the volume floor") {
    std::vector<BinaryMarket> out;
    parse_markets_page(kMarkets, 100, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].slug == "fed-hike");
}

TEST_CASE("parse_books reads string prices and sizes") {
    BookMap books;
    parse_books(R"([{"asset_id": "111", "timestamp": "1795563020257",
                     "bids": [{"price": "0.996", "size": "22709.35"}],
                     "asks": [{"price": "0.999", "size": "100"}, {"price": "0.998", "size": "5"}]}])",
                books);
    REQUIRE(books.count("111"));
    const OrderBook& b = books["111"];
    CHECK(b.ts_ms == 1795563020257);
    REQUIRE(b.bids.size() == 1);
    CHECK(b.bids[0].price == Approx(0.996));
    CHECK(b.bids[0].size == Approx(22709.35));
    CHECK(b.asks.size() == 2);
}

TEST_CASE("parsers reject non-array bodies") {
    std::vector<BinaryMarket> m;
    BookMap b;
    CHECK_THROWS(parse_markets_page(R"({"error": "x"})", 0, m));
    CHECK_THROWS(parse_books(R"({"error": "x"})", b));
}

TEST_CASE("empty page reports zero rows") {
    std::vector<BinaryMarket> out;
    const PageInfo info = parse_markets_page("[]", 0, out);
    CHECK(info.rows == 0);
    CHECK(out.empty());
}

TEST_CASE("parse_event_markets keeps closed markets and tags them with the event") {
    const auto ms = parse_event_markets(R"([{"slug": "who-wins", "markets": [
        {"slug": "a-wins", "conditionId": "0xa", "outcomes": "[\"Yes\", \"No\"]",
         "clobTokenIds": "[\"1\", \"2\"]", "enableOrderBook": true, "acceptingOrders": false,
         "closed": true, "negRisk": true},
        {"slug": "b-wins", "conditionId": "0xb", "outcomes": "[\"Yes\", \"No\"]",
         "clobTokenIds": "[\"3\", \"4\"]", "enableOrderBook": true, "negRisk": true},
        {"slug": "no-book", "outcomes": "[\"Yes\", \"No\"]", "clobTokenIds": "[\"5\", \"6\"]"}]}])");
    REQUIRE(ms.size() == 2);
    CHECK(ms[0].event_slug == "who-wins");
    CHECK(ms[0].condition_id == "0xa");
    CHECK(ms[1].neg_risk);
}

TEST_CASE("parse_neg_risk_event_slugs keeps only multi-outcome events") {
    std::vector<std::string> out;
    CHECK(parse_neg_risk_event_slugs(R"([{"slug":"who-wins","negRisk":true},
        {"slug":"yes-no-thing","negRisk":false},{"slug":"no-flag"}])", out) == 3);
    REQUIRE(out.size() == 1);
    CHECK(out[0] == "who-wins");
}

TEST_CASE("parse_neg_risk_events keeps markets and their open state") {
    std::vector<Event> out;
    CHECK(parse_neg_risk_events(R"([
      {"slug":"who-wins","title":"Who wins?","negRisk":true,"negRiskAugmented":true,"markets":[
        {"slug":"a","conditionId":"0xa","outcomes":"[\"Yes\",\"No\"]","clobTokenIds":"[\"1\",\"2\"]",
         "enableOrderBook":true,"acceptingOrders":true},
        {"slug":"b","conditionId":"0xb","outcomes":"[\"Yes\",\"No\"]","clobTokenIds":"[\"3\",\"4\"]",
         "enableOrderBook":true,"closed":true},
        {"slug":"movie-a","enableOrderBook":true,"closed":false},
        {"slug":"other","closed":false},
        {"slug":"old-placeholder","closed":true}]},
      {"slug":"plain","negRisk":false,"markets":[]}])", out) == 2);
    REQUIRE(out.size() == 1);
    CHECK(out[0].augmented);
    REQUIRE(out[0].markets.size() == 2);
    CHECK(out[0].markets[0].open);
    CHECK_FALSE(out[0].markets[1].open);
    CHECK(out[0].markets[1].event_slug == "who-wins");
    CHECK(out[0].untradeable_open == 2);  // movie-a and other; the closed placeholder can't win
}

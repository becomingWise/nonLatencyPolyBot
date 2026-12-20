// Historical trades and prices from Polymarket's Data API v2, plus the local
// CSV cache they are kept in. Parsing and merging are pure functions so they
// can be tested offline; HTTP lives in PolymarketClient.
//
// What the API keeps (docs.polymarket.com, Prices and Order Books):
//   trades         every fill, about three years back, newest first, cursor paged
//   prices-history 12-hour and 3-hour buckets forever; finer data expires
//                  (1-minute for at least 7 days, 5-minute at least 60 days,
//                  30-minute at least 90 days). Ranges span at most 15 days.
// Order book history is not available at all, hence polyarb_record.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace polyarb {

struct Trade {
    std::int64_t ts = 0;  // seconds since epoch
    std::string token_id;
    char side = 'B';      // 'B' buy, 'S' sell (taker side)
    double price = 0;
    double size = 0;
    int outcome_index = -1;
    std::string tx_hash;
    std::string wallet;

    // Identity for de-duplication: one transaction can hold several fills.
    std::string key() const;
};

struct PricePoint {
    std::int64_t ts = 0;         // bucket start, seconds since epoch
    double price = 0;
    std::int32_t resolution = 0; // bucket width in seconds
};

// --- parsing ---------------------------------------------------------------
// Both return the next_cursor, or nullopt on the last page. Throw on API errors.
std::optional<std::string> parse_trades_page(const std::string& body, std::vector<Trade>& out);
std::optional<std::string> parse_prices_page(const std::string& body, std::vector<PricePoint>& out);

// --- merging ---------------------------------------------------------------
// Adds `incoming` to `existing` (both any order). Result is sorted oldest first
// with exact duplicates removed. Returns how many trades were new.
std::size_t merge_trades(std::vector<Trade>& existing, std::vector<Trade> incoming);
// Same for prices; when two points share a timestamp the finer resolution wins,
// so data saved while it was still 1-minute is never replaced by coarser data.
std::size_t merge_prices(std::vector<PricePoint>& existing, std::vector<PricePoint> incoming);

// --- CSV cache -------------------------------------------------------------
std::vector<Trade> load_trades_csv(const std::filesystem::path& p);   // missing file -> empty
void save_trades_csv(const std::filesystem::path& p, const std::vector<Trade>& trades);
std::vector<PricePoint> load_prices_csv(const std::filesystem::path& p);
void save_prices_csv(const std::filesystem::path& p, const std::vector<PricePoint>& points);

}  // namespace polyarb

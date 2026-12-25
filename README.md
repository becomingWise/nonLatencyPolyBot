# nonLatencyPolyBot

Research tools for **arbitrage on Polymarket that doesn't depend on speed**:
pricing mistakes that hold for seconds or minutes, not microseconds.

Read-only for now: it pulls public market data and order books, finds trades
that would lock in profit, and logs snapshots so you can study how often they
appear. It places no orders.

## Strategy 1: YES + NO complete set

One YES share plus one NO share always pays exactly $1, and Polymarket lets you
merge a pair back into $1 (or split $1 into a pair) at any time. So:

| Trade | Condition | Profit per set |
|---|---|---|
| `BUY_BOTH` | ask(YES) + ask(NO) + fees < 1 | 1 − asks − fees |
| `SELL_BOTH` | bid(YES) + bid(NO) − fees > 1 | bids − 1 − fees |

The scanner walks **both order books level by level**, so the size and profit
it reports are what you could actually fill, not just the top of the book.

### Why this is almost never open

Polymarket's matching engine treats "buy YES at p" and "buy NO at 1 − p" as
the same order. That keeps `ask(YES) + ask(NO)` at or just above $1 most of the
time. When it does break, it's usually brief, thin, or eaten by fees. Measuring
*how* rare and *how* small it is, is the interesting result.

### Fees

Fees come from each market's `feesEnabled` / `feeSchedule` on Gamma, using
Polymarket's formula `fee = shares × rate × p × (1 − p)`, charged to takers
only ([docs](https://docs.polymarket.com/trading/fees)). Rates run from 0
(geopolitics) to 0.05 (sports, elections and others). Use `--fee-rate` to try
other assumptions.

## Build and run

Needs a C++20 compiler (GCC 13+ or Clang 17+), CMake 3.20+, libcurl,
Boost 1.81+ (headers only), OpenSSL and zstd. CMake downloads nlohmann/json
and Catch2 itself.

```bash
# Ubuntu/Debian: sudo apt install build-essential cmake pkg-config libcurl4-openssl-dev libboost-dev libssl-dev libzstd-dev
# macOS:         brew install cmake pkg-config curl boost openssl zstd
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build
```

```bash
./build/polyarb_scan                                   # one scan, top 200 markets
./build/polyarb_scan --fee-rate 0                       # ignore fees
./build/polyarb_scan --loop 60 --log data/snapshots.csv   # collect data over time
./build/polyarb_scan --help
```

### Downloading history (trades and prices)

Like Passivbot's candle cache: `polyarb_download` pulls Polymarket's official
Data API history into `data/history/`, and each re-run only fetches what is new.

```bash
./build/polyarb_download                                   # top 50 open markets
./build/polyarb_download --event <event-slug>              # every market in an event, open or closed
./build/polyarb_download --markets 200 --trades-days 0     # full trade history (~3 years max)
```

What the official API keeps, and so what you can backfill:

| Data | How far back |
|---|---|
| Every trade (time, price, size, side) | about 3 years |
| Prices, 3-hour and 12-hour | forever |
| Prices, 30-minute | 90 days |
| Prices, 5-minute | 60 days |
| Prices, 1-minute | about 7 days |
| Order books | not available: record them with `polyarb_record` |

Run it **at least weekly, ideally daily**, so 1-minute prices are saved before
the API coarsens them. The cache keeps the finest resolution it ever saw for
each timestamp. Example daily cron entry:

```bash
17 3 * * * cd /path/to/nonLatencyPolyBot && ./build/polyarb_download --markets 200 >> data/download.log 2>&1
```

Other official routes to on-chain trade data (no order books) are listed in
[Polymarket's data resources](https://docs.polymarket.com/resources/blockchain-data):
Goldsky, Dune and Allium.

### Live multi-outcome scanner

In an event where exactly one outcome wins (Gamma's `negRisk` events), two
baskets lock in a payout:

| Basket | Pays | Safe when |
|---|---|---|
| One YES of every outcome | $1 | every outcome that could still win is in it: none untradeable, list not truncated |
| NO on every outcome where 1 − ask − fee > 0 | k − 1 for k NOs (k if the winner is unlisted) | always |

```bash
./build/polyarb_scan --events 30                                   # one scan of the top 30 events
./build/polyarb_scan --events 30 --loop 60 --log data/events.csv   # log near-misses over time
```

It sizes both baskets through the real order books, level by level, with each
leg's fee, and shows how close each event is at the best prices even when the
answer is negative. Events with placeholder outcomes ("Movie A", "Other") that
have no order book get the all-YES basket blocked: an early version reported a
0.7-cent "profit" in an event where 27 untradeable outcomes could still win.

### Screening multi-outcome events

In an event where exactly one outcome wins, the YES prices should sum to $1.
`polyarb_screen` measures how far the sum strays over the downloaded history:

```bash
./build/polyarb_download --neg-risk-events 10 --closed --no-trades
./build/polyarb_screen --bucket 43200          # old markets often only have 12-hour data
```

**Read the results with care.** History has one price per interval, not
bids and asks. Long shots trade at fractions of a cent with wide spreads, so
their recorded prices sit above their bids. A live check of 12 open events
found price sums up to about 4 cents higher than the bids, which turned every
apparent "buy every NO" edge negative. The screen shows where to look; only
order books (`polyarb_record`) show what could actually be traded.

### Recording order book data

Polymarket's API has no historical order books, so `polyarb_record` builds
your own history from the live WebSocket feed:

```bash
./build/polyarb_record                        # top 50 markets into ./data, until Ctrl+C
./build/polyarb_record --duration 120         # quick two-minute test
./build/polyarb_record --markets 100 --out /path/to/disk
```

- Saves **raw messages exactly as received**, stamped with receive time in ns,
  so books can always be rebuilt even if parsing code changes later.
- Hourly files `data/YYYY-MM-DD/HH.tsv.zst` (UTC). It reconnects each hour,
  so every file starts with full book snapshots and replays on its own.
- Every change is checked against the exchange's reported best bid/ask;
  the stats line shows any mismatches (there should be none).
- Disconnects are logged as `gap` records and retried with backoff.
- Size: about 100 MB/hour (about 2.4 GB/day) for 50 markets.

## Layout

- `include/polyarb/arb.hpp`, `src/arb.cpp`: pricing math, pure functions, no I/O
- `include/polyarb/client.hpp`, `src/client.cpp`: libcurl + JSON client for the Gamma (markets) and CLOB (order books) APIs; parsing is split from I/O so it can be tested offline
- `include/polyarb/book.hpp`, `src/book.cpp`: tick-indexed order book (flat array per side, O(1) updates)
- `include/polyarb/feed.hpp`, `src/feed.cpp`: applies WebSocket messages to books and cross-checks the exchange's best prices
- `include/polyarb/log.hpp`, `src/log.cpp`: zstd-compressed, hourly-rotated append-only log
- `src/main.cpp`: `polyarb_scan` CLI and CSV logger
- `include/polyarb/history.hpp`, `src/history.cpp`: trade and price history parsing, merging and CSV cache
- `src/download.cpp`: `polyarb_download`, the incremental history downloader
- `include/polyarb/screen.hpp`, `src/screen.cpp`, `src/screen_main.cpp`: `polyarb_screen`, multi-outcome price-sum screen
- `src/record.cpp`: `polyarb_record`, the live recorder (Boost.Beast + C++20 coroutines)
- `tests/`: Catch2 unit tests, including a replay of a real feed capture (`tests/data/`)

## Next ideas

- Multi-outcome events (`negRisk`): YES prices across all outcomes should sum to $1
- Logically linked markets (e.g. "wins by 10+" must be ≤ "wins")
- Analyze `data/snapshots.csv`: how often, how long, how deep do gaps get?

## Note

Polymarket restricts trading by region (see each market's `restricted` flag
and their terms). This repo only reads public data.

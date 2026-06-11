# Limit Order Book — Matching Engine

A high-performance limit order book matching engine implemented in C++17, simulating core exchange infrastructure used in real-world trading systems.

---

## Overview

An order book is the backbone of every stock exchange. It maintains all pending buy (bid) and sell (ask) orders for an asset, sorted by price, and matches them using **price-time priority** — the same algorithm used by NSE, NYSE, and every major exchange.

This implementation supports four order types, input validation, order amendment, cancellation, and trade analytics including VWAP.

---

## Features

| Feature | Description |
|---|---|
| **LIMIT orders** | Rest on book if unfilled, match at specified price |
| **MARKET orders** | Sweep best available prices, discard unfilled remainder |
| **IOC orders** | Immediate-or-Cancel — match available, cancel remainder |
| **FOK orders** | Fill-or-Kill — all-or-nothing, reject if insufficient liquidity |
| **Order cancellation** | O(1) lookup by order ID via hash map |
| **Order amendment** | Modify price/qty with immediate re-matching if spread crossed |
| **Partial fills** | Tracks filled/original quantity with fill ratio |
| **VWAP** | Volume-weighted average price across all executed trades |
| **Input validation** | Rejects invalid orders with descriptive error messages |
| **Trade journal** | Sequenced log of all executed trades |

---

## Build & Run

**Requirements:** g++ with C++17 support

```bash
# Compile
g++ -std=c++17 -O2 -o order_book order_book_final.cpp

# Run
./order_book
```

**macOS users** — the file uses standard includes compatible with Apple clang. No additional dependencies required.

---

## Architecture

```
┌─────────────────────────────────────────────────────┐
│                     OrderBook                        │
│                                                      │
│  bids: map<Price, PriceLevel, greater<Price>>        │
│        └── highest price first → best bid = O(1)    │
│                                                      │
│  asks: map<Price, PriceLevel, less<Price>>           │
│        └── lowest price first  → best ask = O(1)    │
│                                                      │
│  orderIndex: unordered_map<OrderId, Order>           │
│              └── O(1) cancel/lookup by id            │
│                                                      │
│  PriceLevel: deque<Order>                            │
│              └── FIFO time priority within price     │
└─────────────────────────────────────────────────────┘
```

---

## Data Structure Decisions

### Why `std::map` for bids and asks?

Matching requires iterating price levels **in order** — best price first. `std::map` is a red-black tree that keeps keys sorted, so:

- Best bid = `bids.begin()` → O(1)
- Best ask = `asks.begin()` → O(1)
- Walk price levels during matching → O(k log n)

`std::unordered_map` has no ordering — it cannot support this access pattern.

### Why `std::deque` per price level?

**Price-time priority** means at the same price, the earliest order is matched first (FIFO). `std::deque` gives:

- O(1) `push_back` — add new order at back
- O(1) `pop_front` — remove fully filled order from front
- `std::vector` would cost O(n) for front deletion

### Why `std::unordered_map` for order index?

Cancellation takes an order ID as input. We need O(1) lookup by ID — no ordering required. Hash map is the right choice here.

---

## Order Matching Algorithm

```
placeLimitOrder(BUY, price=100.50, qty=15)
        │
        ▼
    match(order)
        │
        ├── is BUY? → iterate asks from lowest price
        │       │
        │       └── askPrice ≤ 100.50? → matchAgainstLevel()
        │               │
        │               ├── pop front of deque (FIFO)
        │               ├── fill min(incoming.qty, resting.qty)
        │               ├── record Trade
        │               ├── update quantities
        │               └── erase empty price level from map
        │
        └── qty remaining? → addToBook() → rests on bid side
```

**Time complexity:** O(k log n) where k = price levels crossed, n = distinct price levels. In practice k = 1–2 for most orders.

---

## Order Types

### LIMIT
Place an order at a specific price. If it doesn't immediately match, it rests on the book waiting for a counterpart.
```
BUY LIMIT @ $99.00 qty=40 → rests on bid side if no ask ≤ $99.00
```

### MARKET
Execute immediately at the best available price. If unfilled quantity remains (thin book), it is discarded — market orders never rest.
```
SELL MARKET qty=25 → sweeps best bids until qty exhausted
```

### IOC (Immediate-or-Cancel)
Match whatever is available right now. Cancel any unfilled remainder. Never rests on book.
```
SELL IOC @ $98.00 qty=30 → fills 20, cancels remaining 10
```

### FOK (Fill-or-Kill)
All-or-nothing. Pre-checks available liquidity before touching the book. If full quantity cannot be filled, the order is rejected and the book is unchanged.
```
BUY FOK @ $99.50 qty=500 → rejected (only 30 available)
BUY FOK @ $99.50 qty=10  → executes fully
```

---

## Amendment Logic

Amending an order removes it from its current price level and re-enters it through the matching engine. This ensures correctness:

```
Book: ASK $100 qty=10
Amend BUY order: $98 → $101

Without re-matching: rests at $101 (wrong — should have matched)
With re-matching:    immediately matches against ASK $100 ✓
```

Amendment cost: O(m + log n) for removal + O(k log n) for re-match.

---

## VWAP

Volume-Weighted Average Price measures the average price at which an asset traded, weighted by volume:

```
VWAP = Σ(price × qty) / Σ(qty)  across all trades in session
```

Used by institutional traders to benchmark execution quality. A buy order executed below VWAP is considered a good fill.

---

## Sample Output

```
▶ PHASE 1: Seed book
--------------------------------------------------
 ASKS (sell)
--------------------------------------------------
  ASK  $101.50   qty: 50
  ASK  $101.00   qty: 25
  ASK  $100.50   qty: 30

  --- mid: $100.00 | spread: $1.00 ---

  BID  $99.50   qty: 30
  BID  $99.00   qty: 40
  BID  $98.50   qty: 15
--------------------------------------------------
BIDS (buy)

▶ PHASE 2: BUY limit @ $100.50 qty=15 (crosses spread)
  ✓ TRADE  price=$100.50  qty=15  (buyId=8 sellId=4 seq=0)

=== BOOK STATS ===
VWAP       : $100.62
Trades     : 9
```

---

## Known Limitations (Production gaps)

| Gap | Production solution |
|---|---|
| Single-threaded | Mutex-protected queue + dedicated matching thread |
| No persistence | Write-ahead log (WAL) for crash recovery |
| No networking | TCP server layer, one thread per client |
| Single symbol | Add symbol ID to Order struct, one book per symbol |
| No risk checks | Pre-trade position limits and margin validation |
| No circuit breakers | Halt trading if price moves beyond threshold |

---


## Project Structure

```
order_book_final.cpp    ← complete single-file implementation
README.md               ← this file
```

---

## Author

Built as a systems programming project demonstrating C++ STL mastery, financial domain knowledge, and data structure design for high-performance trading infrastructure.

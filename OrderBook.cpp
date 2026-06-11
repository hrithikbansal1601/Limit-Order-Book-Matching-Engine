#include <iostream>
#include <map>
#include <unordered_map>
#include <deque>
#include <string>
#include <sstream>
#include <iomanip>
#include <vector>
#include <stdexcept>
#include <functional>
#include <cstdint>
#include <algorithm>

using Price    = double;
using Quantity = int;
using OrderId  = uint64_t;

enum class Side        { BUY, SELL };
enum class OrderType   { LIMIT, MARKET, IOC, FOK };
enum class OrderStatus { PENDING, PARTIAL, FILLED, CANCELLED, REJECTED };

std::string sideStr(Side s) { return s == Side::BUY ? "BUY" : "SELL"; }

std::string orderTypeStr(OrderType t) {
    switch (t) {
        case OrderType::LIMIT:  return "LIMIT";
        case OrderType::MARKET: return "MARKET";
        case OrderType::IOC:    return "IOC";
        case OrderType::FOK:    return "FOK";
    }
    return "UNKNOWN";
}

std::string statusStr(OrderStatus s) {
    switch (s) {
        case OrderStatus::PENDING:   return "PENDING";
        case OrderStatus::PARTIAL:   return "PARTIAL";
        case OrderStatus::FILLED:    return "FILLED";
        case OrderStatus::CANCELLED: return "CANCELLED";
        case OrderStatus::REJECTED:  return "REJECTED";
    }
    return "UNKNOWN";
}

struct ValidationError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void validateOrderParams(Price price, Quantity qty, OrderType type) {
    if (type == OrderType::LIMIT && price <= 0.0)
        throw ValidationError("LIMIT orders must have price > 0");
    if (qty <= 0)
        throw ValidationError("Quantity must be > 0");
    if (type == OrderType::MARKET && price != 0.0)
        throw ValidationError("MARKET orders must have price = 0");
}

struct Order {
    OrderId     id;
    Side        side;
    Price       price;
    Quantity    qty;
    OrderType   type;
    OrderStatus status;
    Quantity    originalQty;

    Order() : id(0), side(Side::BUY), price(0), qty(0),
              type(OrderType::LIMIT), status(OrderStatus::PENDING),
              originalQty(0) {}

    Order(OrderId id, Side side, Price price, Quantity qty, OrderType type)
        : id(id), side(side), price(price), qty(qty), type(type),
          status(OrderStatus::PENDING), originalQty(qty) {}

    Quantity filledQty()  const { return originalQty - qty; }
    double   fillRatio()  const {
        return originalQty > 0 ? 100.0 * filledQty() / originalQty : 0.0;
    }
};


struct Trade {
    OrderId  buyId, sellId;
    Price    price;
    Quantity qty;
    uint64_t timestamp;
};


struct OrderAmendRequest {
    OrderId  id;
    Price    newPrice = -1.0;   // -1 = unchanged
    Quantity newQty   = -1;     // -1 = unchanged
};


struct PriceLevel {
    std::deque<Order> orders;
    Quantity totalQty = 0;

    void add(const Order& o) {
        orders.push_back(o);
        totalQty += o.qty;
    }

    bool empty() const { return orders.empty(); }
};


std::vector<Trade>& operator+=(std::vector<Trade>& a, const std::vector<Trade>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}


class OrderBook {
public:
    // bids: highest price first (reverse sorted)
    std::map<Price, PriceLevel, std::greater<Price>> bids;
    // asks: lowest price first (default sorted)
    std::map<Price, PriceLevel>                       asks;

    // O(1) order lookup by id
    std::unordered_map<OrderId, Order> orderIndex;

    OrderId            nextId         = 1;
    uint64_t           tradeSequence  = 0;
    std::vector<Trade> tradeHistory;

    struct BookStats {
        int    bidLevels;
        int    askLevels;
        int    totalBidQty;
        int    totalAskQty;
        Price  midPrice;
        Price  spread;
        int    totalTrades;
        double vwap;    
    };

    std::vector<Trade> placeOrder(Side side, Price price, Quantity qty, OrderType type) {
        try {
            validateOrderParams(price, qty, type);
        } catch (const ValidationError& e) {
            std::cerr << "  ✗ REJECTED: " << e.what() << "\n";
            return {};
        }

        Order order(nextId++, side, price, qty, type);

        switch (type) {
            case OrderType::MARKET: return placeMarketOrder(order);
            case OrderType::IOC:    return placeIOCOrder(order);
            case OrderType::FOK:    return placeFOKOrder(order);
            default:                return placeLimitOrder(order);
        }
    }

    std::vector<Trade> amendOrder(const OrderAmendRequest& req) {
        auto it = orderIndex.find(req.id);
        if (it == orderIndex.end()) {
            std::cerr << "  ✗ Order " << req.id << " not found.\n";
            return {};
        }

        Order& o = it->second;
        if (o.status == OrderStatus::FILLED ||
            o.status == OrderStatus::CANCELLED ||
            o.status == OrderStatus::REJECTED) {
            std::cerr << "  ✗ Cannot amend " << statusStr(o.status) << " order.\n";
            return {};
        }

        if (o.side == Side::BUY)
            removeFromLevel(bids, o.price, o.id, o.qty);
        else
            removeFromLevel(asks, o.price, o.id, o.qty);

        if (req.newPrice >= 0.0) o.price = req.newPrice;
        if (req.newQty   >= 0)   o.qty   = req.newQty;
        o.originalQty = o.qty; 
        o.status = OrderStatus::PENDING;

        std::cout << "  ✓ Order " << req.id << " amended → price=$"
                  << std::fixed << std::setprecision(2) << o.price
                  << " qty=" << o.qty << "\n";

        Order updated = o;
        orderIndex.erase(req.id);
        return placeLimitOrder(updated);
    }

    bool cancelOrder(OrderId id) {
        auto it = orderIndex.find(id);
        if (it == orderIndex.end()) return false;

        Order& o = it->second;
        if (o.status == OrderStatus::FILLED ||
            o.status == OrderStatus::CANCELLED) return false;

        if (o.side == Side::BUY)
            removeFromLevel(bids, o.price, o.id, o.qty);
        else
            removeFromLevel(asks, o.price, o.id, o.qty);

        o.status = OrderStatus::CANCELLED;
        orderIndex.erase(id);
        return true;
    }

    Price bestBid() const { return bids.empty() ? -1 : bids.begin()->first; }
    Price bestAsk() const { return asks.empty() ? -1 : asks.begin()->first; }

    double spread()   const {
        return (bids.empty() || asks.empty()) ? -1 : bestAsk() - bestBid();
    }
    double midPrice() const {
        return (bids.empty() || asks.empty()) ? -1 : (bestBid() + bestAsk()) / 2.0;
    }

    double calculateVWAP() const {
        if (tradeHistory.empty()) return 0.0;
        double totalValue = 0.0;
        int    totalQty   = 0;
        for (const auto& t : tradeHistory) {
            totalValue += t.price * t.qty;
            totalQty   += t.qty;
        }
        return totalQty > 0 ? totalValue / totalQty : 0.0;
    }

    BookStats getStats() const {
        BookStats s;
        s.bidLevels   = bids.size();
        s.askLevels   = asks.size();
        s.totalBidQty = 0;
        s.totalAskQty = 0;
        for (auto& [p, lvl] : bids) s.totalBidQty += lvl.totalQty;
        for (auto& [p, lvl] : asks) s.totalAskQty += lvl.totalQty;
        s.midPrice    = midPrice();
        s.spread      = spread();
        s.totalTrades = tradeHistory.size();
        s.vwap        = calculateVWAP();
        return s;
    }

    void printStats() const {
        auto s = getStats();
        std::cout << "\n=== BOOK STATS ===\n"
                  << "Bid levels : " << s.bidLevels
                  << "  |  Ask levels : " << s.askLevels << "\n"
                  << "Bid qty    : " << s.totalBidQty
                  << "  |  Ask qty    : " << s.totalAskQty << "\n"
                  << "Mid price  : $" << std::fixed << std::setprecision(2) << s.midPrice << "\n"
                  << "Spread     : $" << std::fixed << std::setprecision(2) << s.spread   << "\n"
                  << "VWAP       : $" << std::fixed << std::setprecision(2) << s.vwap     << "\n"
                  << "Trades     : "  << s.totalTrades << "\n";
    }

    void printBook(int depth = 5) const {
        std::cout << "\n"
                  << std::setw(50) << std::setfill('-') << "" << std::setfill(' ') << "\n"
                  << std::setw(12) << "ASKS (sell)" << "\n"
                  << std::setw(50) << std::setfill('-') << "" << std::setfill(' ') << "\n";

        std::vector<std::pair<Price, const PriceLevel*>> askVec;
        for (auto& [p, lvl] : asks) askVec.push_back({p, &lvl});
        int shown = 0;
        for (int i = (int)askVec.size() - 1; i >= 0 && shown < depth; --i, ++shown)
            std::cout << "  ASK  $" << std::fixed << std::setprecision(2)
                      << askVec[i].first << "   qty: " << askVec[i].second->totalQty << "\n";

        if (spread() >= 0)
            std::cout << "\n  --- mid: $" << std::fixed << std::setprecision(2)
                      << midPrice() << " | spread: $" << spread() << " ---\n\n";
        else
            std::cout << "\n  --- no spread ---\n\n";

        int bidShown = 0;
        for (auto& [p, lvl] : bids) {
            if (bidShown++ >= depth) break;
            std::cout << "  BID  $" << std::fixed << std::setprecision(2)
                      << p << "   qty: " << lvl.totalQty << "\n";
        }

        std::cout << std::setw(50) << std::setfill('-') << "" << std::setfill(' ') << "\n"
                  << "BIDS (buy)\n\n";
    }

private:
    std::vector<Trade> placeLimitOrder(Order& order) {
        std::vector<Trade> trades = match(order);

        if (order.qty > 0) {
            order.status = (order.filledQty() > 0)
                           ? OrderStatus::PARTIAL
                           : OrderStatus::PENDING;
            addToBook(order);
        } else {
            order.status = OrderStatus::FILLED;
        }
        return trades;
    }

    std::vector<Trade> placeMarketOrder(Order& order) {
        order.price = (order.side == Side::BUY) ? 1e18 : 0.0;
        std::vector<Trade> trades = match(order);

        if (order.qty > 0)
            std::cout << "  ⚠ MARKET partially filled: "
                      << order.filledQty() << "/" << order.originalQty << " units.\n";

        order.status = OrderStatus::FILLED;
        return trades;
    }

    std::vector<Trade> placeIOCOrder(Order& order) {
        std::vector<Trade> trades = match(order);

        if (order.qty > 0)
            std::cout << "  ⚠ IOC: " << order.filledQty() << " filled, "
                      << order.qty << " cancelled.\n";

        order.qty    = 0;
        order.status = OrderStatus::FILLED;
        return trades;
    }

    std::vector<Trade> placeFOKOrder(Order& order) {
        Quantity available = 0;

        if (order.side == Side::BUY) {
            for (auto& [askPrice, level] : asks) {
                if (askPrice > order.price) break;
                available += level.totalQty;
                if (available >= order.qty) break;
            }
        } else {
            for (auto& [bidPrice, level] : bids) {
                if (bidPrice < order.price) break;
                available += level.totalQty;
                if (available >= order.qty) break;
            }
        }

        if (available < order.qty) {
            std::cout << "  ✗ FOK REJECTED: need " << order.qty
                      << " available " << available << "\n";
            order.status = OrderStatus::REJECTED;
            return {};
        }

        std::vector<Trade> trades = match(order);
        order.status = OrderStatus::FILLED;
        return trades;
    }

    std::vector<Trade> match(Order& incoming) {
        std::vector<Trade> trades;

        if (incoming.side == Side::BUY) {
            while (incoming.qty > 0 && !asks.empty()) {
                auto& [askPrice, level] = *asks.begin();
                if (incoming.price < askPrice) break;
                trades += matchAgainstLevel(incoming, level, askPrice, asks);
            }
        } else {
            while (incoming.qty > 0 && !bids.empty()) {
                auto& [bidPrice, level] = *bids.begin();
                if (incoming.price > bidPrice) break;
                trades += matchAgainstLevel(incoming, level, bidPrice, bids);
            }
        }

        for (auto& t : trades) {
            t.timestamp = tradeSequence++;
            tradeHistory.push_back(t);
        }
        return trades;
    }

    template<typename BookMap>
    std::vector<Trade> matchAgainstLevel(Order& incoming, PriceLevel& level,
                                          Price levelPrice, BookMap& book) {
        std::vector<Trade> trades;

        while (incoming.qty > 0 && !level.orders.empty()) {
            Order& resting  = level.orders.front();  // FIFO
            Quantity fillQty = std::min(incoming.qty, resting.qty);

            Trade t;
            t.price   = levelPrice;
            t.qty     = fillQty;
            t.buyId   = (incoming.side == Side::BUY) ? incoming.id : resting.id;
            t.sellId  = (incoming.side == Side::SELL) ? incoming.id : resting.id;
            trades.push_back(t);

            incoming.qty       -= fillQty;
            resting.qty        -= fillQty;
            level.totalQty     -= fillQty;

            if (resting.qty == 0) {
                orderIndex.erase(resting.id);  
                level.orders.pop_front();        
            }
        }

        if (level.empty())
            book.erase(levelPrice);   

        return trades;
    }

    void addToBook(const Order& o) {
        if (o.side == Side::BUY)
            bids[o.price].add(o);
        else
            asks[o.price].add(o);
        orderIndex[o.id] = o;   // O(1) hash map insert
    }


    template<typename BookMap>
    void removeFromLevel(BookMap& book, Price price, OrderId id, Quantity qty) {
        auto it = book.find(price);
        if (it == book.end()) return;

        PriceLevel& level = it->second;
        for (auto oit = level.orders.begin(); oit != level.orders.end(); ++oit) {
            if (oit->id == id) {
                level.totalQty -= qty;
                level.orders.erase(oit);   // O(m) deque erase
                break;
            }
        }
        if (level.empty()) book.erase(it);
    }
};


void printTrades(const std::vector<Trade>& trades, OrderType type = OrderType::LIMIT) {
    if (trades.empty()) {
        if      (type == OrderType::FOK) std::cout << "  → FOK rejected.\n";
        else if (type == OrderType::IOC) std::cout << "  → IOC remainder cancelled.\n";
        else                             std::cout << "  → No match. Order resting on book.\n";
        return;
    }
    for (const auto& t : trades)
        std::cout << "  ✓ TRADE  price=$" << std::fixed << std::setprecision(2)
                  << t.price << "  qty=" << t.qty
                  << "  (buyId=" << t.buyId << " sellId=" << t.sellId
                  << " seq=" << t.timestamp << ")\n";
}

int main() {
    OrderBook book;
    std::cout << "=== ORDER BOOK MATCHING ENGINE DEMO ===\n\n";

    std::cout << "▶ PHASE 1: Seed book\n";
    book.placeOrder(Side::BUY,  99.50,  20, OrderType::LIMIT);
    book.placeOrder(Side::BUY,  99.00,  40, OrderType::LIMIT);
    book.placeOrder(Side::BUY,  98.50,  15, OrderType::LIMIT);
    book.placeOrder(Side::SELL, 100.50, 30, OrderType::LIMIT);
    book.placeOrder(Side::BUY,  99.50,  10, OrderType::LIMIT);   // FIFO test
    book.placeOrder(Side::SELL, 101.00, 25, OrderType::LIMIT);
    book.placeOrder(Side::SELL, 101.50, 50, OrderType::LIMIT);
    book.printBook();

    std::cout << "▶ PHASE 2: BUY limit @ $100.50 qty=15 (crosses spread)\n";
    auto trades = book.placeOrder(Side::BUY, 100.50, 15, OrderType::LIMIT);
    printTrades(trades);
    book.printBook();

    std::cout << "▶ PHASE 3: SELL market qty=25\n";
    trades = book.placeOrder(Side::SELL, 0.0, 25, OrderType::MARKET);
    printTrades(trades, OrderType::MARKET);
    book.printBook();

    std::cout << "▶ PHASE 4: BUY limit @ $101.50 qty=100 (partial fill)\n";
    trades = book.placeOrder(Side::BUY, 101.50, 100, OrderType::LIMIT);
    printTrades(trades);
    book.printBook();

    std::cout << "▶ PHASE 5: SELL IOC @ $98.00 qty=30\n";
    trades = book.placeOrder(Side::SELL, 98.00, 30, OrderType::IOC);
    printTrades(trades, OrderType::IOC);
    book.printBook();

    std::cout << "▶ PHASE 6: BUY FOK @ $99.50 qty=500 (will reject)\n";
    trades = book.placeOrder(Side::BUY, 99.50, 500, OrderType::FOK);
    printTrades(trades, OrderType::FOK);
    book.printBook();

    std::cout << "▶ PHASE 7: BUY FOK @ $101.50 qty=5 (will fill)\n";
    trades = book.placeOrder(Side::BUY, 101.50, 5, OrderType::FOK);
    printTrades(trades, OrderType::FOK);
    book.printBook();

    std::cout << "▶ PHASE 8: Amend order id=2 price $99.00 → $101.50 (will match)\n";
    OrderAmendRequest amend;
    amend.id       = 2;
    amend.newPrice = 101.50;
    trades = book.amendOrder(amend);
    printTrades(trades);
    book.printBook();

    std::cout << "▶ PHASE 9: Cancel order id=3\n";
    bool cancelled = book.cancelOrder(3);
    std::cout << "  → " << (cancelled ? "Cancelled." : "Not found or already terminal.") << "\n";
    book.printBook();


    std::cout << "▶ PHASE 10: Invalid orders (error handling)\n";
    book.placeOrder(Side::BUY,  -50.0, 10, OrderType::LIMIT);  
    book.placeOrder(Side::SELL, 100.0,  0, OrderType::LIMIT);  
    book.placeOrder(Side::BUY,  100.0, 10, OrderType::MARKET);  

    std::cout << "\n▶ PHASE 11: Final statistics\n";
    book.printStats();

    std::cout << "\n=== TRADE JOURNAL ===\n";
    int n = 1;
    for (const auto& t : book.tradeHistory)
        std::cout << "Trade #" << n++ << ": $"
                  << std::fixed << std::setprecision(2) << t.price
                  << "  qty=" << t.qty
                  << "  seq=" << t.timestamp << "\n";

    return 0;
}


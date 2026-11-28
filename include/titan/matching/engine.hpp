#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "titan/core/bytes.hpp"
#include "titan/core/hash.hpp"
#include "titan/matching/command.hpp"
#include "titan/matching/event.hpp"
#include "titan/orderbook/flat_book.hpp"
#include "titan/orderbook/reference_book.hpp"
#include "titan/risk/risk.hpp"

namespace titan {

struct InstrumentConfig {
    std::string name;
    std::int32_t tick{100};  // one cent
    Qty lot{1};
    Price reference{1'000'000};  // seeds the price band, then follows the last trade
    std::uint32_t band_bps{0};   // 0 disables the band and the market order collar
    StpPolicy stp{StpPolicy::CancelNewest};
    std::uint32_t window{4096};
    std::uint32_t sparse_reserve{256};
};

struct EngineConfig {
    std::vector<InstrumentConfig> instruments;
    std::vector<ClientLimits> clients;
    std::uint32_t max_orders{1U << 20};
};

// Binds a book type to whatever storage its instances share.
struct FlatBackend {
    using Book = FlatBook;
    explicit FlatBackend(const EngineConfig& c) : storage(c.max_orders) {}
    Book make(SymbolId s, const InstrumentConfig& c) {
        return Book(storage, s, {c.tick, c.window, c.sparse_reserve});
    }
    BookStorage storage;
};
struct ReferenceBackend {
    using Book = ReferenceBook;
    explicit ReferenceBackend(const EngineConfig&) {}
    Book make(SymbolId, const InstrumentConfig&) { return {}; }
};

// Single-threaded, deterministic. Validation, risk, sequencing and event generation live here;
// the book only knows about price-time priority.
template <class Backend>
class MatchingEngine {
  public:
    using Book = typename Backend::Book;

    explicit MatchingEngine(const EngineConfig& cfg)
        : backend_(std::make_unique<Backend>(cfg)),
          max_orders_(cfg.max_orders),
          risk_(cfg.clients, cfg.instruments.size()) {
        instruments_.reserve(cfg.instruments.size());
        for (std::size_t i = 0; i < cfg.instruments.size(); ++i) {
            const InstrumentConfig& c = cfg.instruments[i];
            instruments_.push_back(Instrument{backend_->make(SymbolId(i), c), c.reference, c.tick,
                                              c.lot, c.band_bps, c.stp, TradingState::Trading});
        }
        config_hash_ = hash_config(cfg);
    }

    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    template <EventSink Sink>
    void process(const Command& c, Sink& sink) {
        ++command_seq_;
        Emitter<Sink> out{*this, sink, c};
        switch (c.kind) {
            case CommandKind::New:
                return on_new(c, out);
            case CommandKind::Cancel:
                return on_cancel(c, out);
            case CommandKind::Replace:
                return on_replace(c, out);
            case CommandKind::SetState:
                return on_set_state(c, out);
            case CommandKind::SetClient:
                return on_set_client(c, out);
        }
        out.reject(Reason::MalformedCommand);
    }

    [[nodiscard]] SeqNo command_seq() const noexcept { return command_seq_; }
    [[nodiscard]] SeqNo event_seq() const noexcept { return event_seq_; }
    [[nodiscard]] std::uint32_t open_orders() const noexcept { return open_orders_; }
    [[nodiscard]] std::size_t symbols() const noexcept { return instruments_.size(); }
    [[nodiscard]] const Book& book(SymbolId s) const { return instruments_[raw(s)].book; }
    [[nodiscard]] const RiskManager& risk() const noexcept { return risk_; }
    [[nodiscard]] Price reference(SymbolId s) const { return instruments_[raw(s)].reference; }
    [[nodiscard]] TradingState state(SymbolId s) const { return instruments_[raw(s)].state; }
    [[nodiscard]] std::uint64_t config_hash() const noexcept { return config_hash_; }

    // Digest of everything that can influence future output.
    [[nodiscard]] std::uint64_t state_hash() const {
        StateHash h;
        h.add(command_seq_);
        h.add(event_seq_);
        h.add(next_order_);
        for (const Instrument& ins : instruments_) {
            h.add(ins.reference.v);
            h.add(ins.state);
            for (const Side s : {Side::Buy, Side::Sell}) {
                h.add(std::uint64_t{0xb00c});
                ins.book.for_each(s, [&](const RestingOrder& o) {
                    h.add(o.id);
                    h.add(o.client);
                    h.add(o.price.v);
                    h.add(o.qty);
                });
            }
        }
        risk_.hash_into(h);
        return h.value();
    }

    // Canonical dump: counters, instrument state, then orders in priority order. Contains no
    // pointers, slots or ladder geometry, so any backend can load it.
    void save(ByteWriter& w) const {
        w.put(command_seq_);
        w.put(event_seq_);
        w.put(next_order_);
        for (const Instrument& ins : instruments_) {
            w.put(static_cast<std::uint32_t>(ins.reference.v));
            w.put(raw(ins.state));
        }
        risk_.save(w);
        for (const Instrument& ins : instruments_) {
            w.put(static_cast<std::uint32_t>(ins.book.order_count()));
            for (const Side s : {Side::Buy, Side::Sell}) {
                ins.book.for_each(s, [&](const RestingOrder& o) {
                    w.put(raw(o.id));
                    w.put(raw(o.client));
                    w.put(static_cast<std::uint32_t>(o.price.v));
                    w.put(o.qty);
                    w.put(raw(o.side));
                });
            }
        }
    }

    // Must be called on a freshly constructed engine. On failure the engine is unusable.
    [[nodiscard]] bool load(ByteReader& r) {
        command_seq_ = r.get<std::uint64_t>();
        event_seq_ = r.get<std::uint64_t>();
        next_order_ = r.get<std::uint64_t>();
        for (Instrument& ins : instruments_) {
            ins.reference = Price{static_cast<std::int32_t>(r.get<std::uint32_t>())};
            const auto state = r.get<std::uint8_t>();
            if (state > raw(TradingState::Closed)) return false;
            ins.state = static_cast<TradingState>(state);
        }
        if (!risk_.load(r)) return false;
        for (std::size_t i = 0; i < instruments_.size(); ++i) {
            const auto n = r.get<std::uint32_t>();
            for (std::uint32_t k = 0; k < n; ++k) {
                RestingOrder o;
                o.id = OrderId{r.get<std::uint64_t>()};
                o.client = ClientId{r.get<std::uint32_t>()};
                o.price = Price{static_cast<std::int32_t>(r.get<std::uint32_t>())};
                o.qty = r.get<std::uint32_t>();
                const auto side = r.get<std::uint8_t>();
                if (!r.ok() || side > 1 || o.qty == 0 || !risk_.known(o.client)) return false;
                o.side = static_cast<Side>(side);
                if (open_orders_ >= max_orders_ || instruments_[i].book.find(o.id)) return false;
                instruments_[i].book.rest(o);
                risk_.on_rest(o.client, SymbolId(i), o.side, o.qty);
                ++open_orders_;
            }
        }
        return r.ok();
    }

  private:
    struct Instrument {
        Book book;
        Price reference;
        std::int32_t tick;
        Qty lot;
        std::uint32_t band_bps;
        StpPolicy stp;
        TradingState state;
    };

    template <class Sink>
    struct Emitter {
        MatchingEngine& eng;
        Sink& sink;
        const Command& cmd;

        Event base(EventKind k) noexcept {
            Event e;
            e.seq = ++eng.event_seq_;
            e.command = eng.command_seq_;
            e.ts = cmd.ts;
            e.token = cmd.token;
            e.client = cmd.client;
            e.symbol = cmd.symbol;
            e.kind = k;
            e.side = cmd.side;
            e.order = cmd.order;
            e.price = cmd.price;
            e.qty = cmd.qty;
            return e;
        }
        void send(const Event& e) { sink.on_event(e); }
        void reject(Reason r) {
            Event e = base(EventKind::Rejected);
            e.reason = r;
            send(e);
        }
    };

    // Adapter handed to the book while it matches one incoming order.
    template <class Sink>
    struct MatchListener {
        MatchingEngine& eng;
        Emitter<Sink>& out;
        Instrument& ins;
        OrderId taker;
        Side taker_side;

        void on_fill(const Fill& f) {
            const Side maker_side = opposite(taker_side);
            const bool gone = f.maker_leaves == 0;
            eng.risk_.on_maker_fill(f.maker_client, out.cmd.symbol, maker_side, f.qty, gone);
            eng.risk_.on_taker_fill(out.cmd.client, out.cmd.symbol, taker_side, f.qty);
            if (gone) --eng.open_orders_;
            ins.reference = f.price;

            Event e = out.base(EventKind::Executed);
            e.token = 0;
            e.order = f.maker;
            e.client = f.maker_client;
            e.side = maker_side;
            e.contra = taker;
            e.contra_client = out.cmd.client;
            e.price = f.price;
            e.qty = f.qty;
            e.leaves = f.maker_leaves;
            e.contra_leaves = f.taker_leaves;
            e.on_book = 1;
            out.send(e);
        }

        void on_stp_cancel(const RestingOrder& o) {
            eng.risk_.on_unrest(o.client, out.cmd.symbol, o.side, o.qty);
            --eng.open_orders_;
            eng.emit_canceled(out, o.id, o.client, o.side, o.price, o.qty, Reason::SelfTrade, true);
        }
    };

    template <class Out>
    void emit_canceled(Out& out, OrderId id, ClientId client, Side side, Price px, Qty qty,
                       Reason why, bool on_book) {
        Event e = out.base(EventKind::Canceled);
        e.order = id;
        e.client = client;
        e.side = side;
        e.price = px;
        e.qty = qty;
        e.reason = why;
        e.on_book = on_book;
        out.send(e);
    }

    // Checks shared by new and replace. `px` is the price to validate.
    [[nodiscard]] static Reason validate(const Instrument& ins, Price px, Qty qty) noexcept {
        if (px.v <= 0 || px.v > kMaxPrice) return Reason::BadPrice;
        if (px.v % ins.tick != 0) return Reason::BadTick;
        if (qty == 0) return Reason::BadQty;
        if (qty % ins.lot != 0) return Reason::BadLot;
        if (ins.band_bps != 0) {
            const std::int64_t diff = std::int64_t{px.v} - ins.reference.v;
            const std::int64_t width = std::int64_t{ins.reference.v} * ins.band_bps;
            if ((diff < 0 ? -diff : diff) * 10'000 > width) return Reason::PriceBand;
        }
        return Reason::None;
    }

    // Worst price a market order may reach, or the extreme if bands are off.
    [[nodiscard]] static Price collar(const Instrument& ins, Side side) noexcept {
        if (ins.band_bps == 0) return Price{side == Side::Buy ? kMaxPrice : 1};
        const std::int64_t ref = ins.reference.v;
        const std::int64_t d = ref * ins.band_bps / 10'000;
        const std::int64_t p = side == Side::Buy ? ref + d : ref - d;
        return Price{static_cast<std::int32_t>(p < 1 ? 1 : p > kMaxPrice ? kMaxPrice : p)};
    }

    template <class Out>
    void on_new(const Command& c, Out& out) {
        if (raw(c.symbol) >= instruments_.size()) return out.reject(Reason::UnknownSymbol);
        if (!risk_.known(c.client)) return out.reject(Reason::UnknownClient);
        if (raw(c.side) > 1 || raw(c.type) > 1 || raw(c.tif) > 2) {
            return out.reject(Reason::MalformedCommand);
        }
        Instrument& ins = instruments_[raw(c.symbol)];
        if (ins.state != TradingState::Trading) return out.reject(Reason::NotTrading);
        if (!risk_.enabled(c.client)) return out.reject(Reason::ClientDisabled);

        IncomingOrder in;
        in.client = c.client;
        in.side = c.side;
        in.tif = c.tif;
        in.stp = ins.stp;
        in.qty = c.qty;
        Price risk_price;
        if (c.type == OrdType::Market) {
            if (c.qty == 0) return out.reject(Reason::BadQty);
            if (c.qty % ins.lot != 0) return out.reject(Reason::BadLot);
            // Internally an IOC limit at the collar, so a thin book cannot be swept to nonsense.
            in.price = collar(ins, c.side);
            if (in.tif == Tif::Day) in.tif = Tif::Ioc;
            risk_price = ins.reference;
        } else {
            if (const Reason r = validate(ins, c.price, c.qty); r != Reason::None) {
                return out.reject(r);
            }
            in.price = c.price;
            risk_price = c.price;
        }
        if (const Reason r = risk_.check(c.client, c.symbol, c.side, risk_price, c.qty, 0, true);
            r != Reason::None) {
            return out.reject(r);
        }
        // Conservative: an order that would fully match needs no slot, but whether it does is not
        // known until it has matched, and by then it is too late to refuse.
        if (in.tif == Tif::Day && open_orders_ >= max_orders_) return out.reject(Reason::BookFull);

        in.id = OrderId{next_order_++};
        Event e = out.base(EventKind::Accepted);
        e.order = in.id;
        e.leaves = c.qty;
        out.send(e);
        match(ins, in, out);
    }

    template <class Out>
    void match(Instrument& ins, const IncomingOrder& in, Out& out) {
        MatchListener<std::remove_reference_t<decltype(out.sink)>> l{*this, out, ins, in.id,
                                                                     in.side};
        const SubmitResult r = ins.book.submit(in, l);
        switch (r.outcome) {
            case Outcome::Filled:
                return;
            case Outcome::Rested: {
                risk_.on_rest(in.client, out.cmd.symbol, in.side, r.leaves);
                ++open_orders_;
                Event e = out.base(EventKind::Rested);
                e.order = in.id;
                e.side = in.side;
                e.price = in.price;
                e.leaves = r.leaves;
                e.qty = r.leaves;
                e.on_book = 1;
                out.send(e);
                return;
            }
            case Outcome::RemainderKilled:
                return emit_canceled(out, in.id, in.client, in.side, in.price, r.leaves,
                                     Reason::IocRemainder, false);
            case Outcome::FokKilled:
                return emit_canceled(out, in.id, in.client, in.side, in.price, r.leaves,
                                     Reason::FokUnfillable, false);
            case Outcome::StpKilled:
                return emit_canceled(out, in.id, in.client, in.side, in.price, r.leaves,
                                     Reason::SelfTrade, false);
        }
    }

    template <class Out>
    void on_cancel(const Command& c, Out& out) {
        if (raw(c.symbol) >= instruments_.size()) return out.reject(Reason::UnknownSymbol);
        Instrument& ins = instruments_[raw(c.symbol)];
        const auto h = ins.book.locate(c.order);
        if (h == Book::kNoOrder) return out.reject(Reason::UnknownOrder);
        const RestingOrder found = ins.book.at(h);
        if (found.client != c.client) return out.reject(Reason::NotOwner);
        // Cancels are allowed while halted; only a closed instrument refuses them.
        if (ins.state == TradingState::Closed) return out.reject(Reason::NotTrading);
        ins.book.cancel_at(h);
        risk_.on_unrest(c.client, c.symbol, found.side, found.qty);
        --open_orders_;
        emit_canceled(out, found.id, found.client, found.side, found.price, found.qty,
                      Reason::UserCancel, true);
    }

    // Shrinking at the same price keeps queue position. Any other change is cancel + new under the
    // same order id. A rejected replace leaves the original order alone.
    template <class Out>
    void on_replace(const Command& c, Out& out) {
        if (raw(c.symbol) >= instruments_.size()) return out.reject(Reason::UnknownSymbol);
        Instrument& ins = instruments_[raw(c.symbol)];
        const auto h = ins.book.locate(c.order);
        if (h == Book::kNoOrder) return out.reject(Reason::UnknownOrder);
        const RestingOrder found = ins.book.at(h);
        if (found.client != c.client) return out.reject(Reason::NotOwner);
        if (ins.state != TradingState::Trading) return out.reject(Reason::NotTrading);
        if (!risk_.enabled(c.client)) return out.reject(Reason::ClientDisabled);
        if (const Reason r = validate(ins, c.price, c.qty); r != Reason::None) return out.reject(r);
        if (const Reason r =
                risk_.check(c.client, c.symbol, found.side, c.price, c.qty, found.qty, false);
            r != Reason::None) {
            return out.reject(r);
        }

        Event e = out.base(EventKind::Replaced);
        e.side = found.side;
        e.leaves = c.qty;
        e.contra_leaves = found.qty;  // previous open quantity
        e.on_book = 1;
        if (c.price == found.price && c.qty <= found.qty) {
            ins.book.reduce_at(h, c.qty);
            risk_.on_shrink(c.client, c.symbol, found.side, found.qty - c.qty);
            e.kept = 1;
            out.send(e);
            return;
        }
        ins.book.cancel_at(h);
        risk_.on_unrest(c.client, c.symbol, found.side, found.qty);
        --open_orders_;
        out.send(e);

        IncomingOrder in;
        in.id = c.order;
        in.client = c.client;
        in.side = found.side;
        in.stp = ins.stp;
        in.price = c.price;
        in.qty = c.qty;
        match(ins, in, out);
    }

    template <class Out>
    void on_set_state(const Command& c, Out& out) {
        if (raw(c.symbol) >= instruments_.size()) return out.reject(Reason::UnknownSymbol);
        if (c.arg > raw(TradingState::Closed)) return out.reject(Reason::MalformedCommand);
        instruments_[raw(c.symbol)].state = static_cast<TradingState>(c.arg);
        Event e = out.base(EventKind::StateChanged);
        e.qty = c.arg;
        out.send(e);
    }

    template <class Out>
    void on_set_client(const Command& c, Out& out) {
        if (!risk_.known(c.client)) return out.reject(Reason::UnknownClient);
        if (c.arg > 1) return out.reject(Reason::MalformedCommand);
        risk_.set_enabled(c.client, c.arg == 1);
        Event e = out.base(EventKind::StateChanged);
        e.qty = c.arg;
        out.send(e);
    }

    [[nodiscard]] std::uint64_t hash_config(const EngineConfig& cfg) const {
        StateHash h;
        h.add(cfg.max_orders);
        h.add(cfg.instruments.size());
        for (const InstrumentConfig& i : cfg.instruments) {
            for (const char ch : i.name) h.add(ch);
            h.add(i.tick);
            h.add(i.lot);
            h.add(i.reference.v);
            h.add(i.band_bps);
            h.add(i.stp);
        }
        risk_.hash_config(h);
        return h.value();
    }

    std::unique_ptr<Backend> backend_;  // address must stay put, books point into it
    std::uint32_t max_orders_;
    std::uint32_t open_orders_{0};
    SeqNo command_seq_{0};
    SeqNo event_seq_{0};
    std::uint64_t next_order_{1};
    std::uint64_t config_hash_{0};
    std::vector<Instrument> instruments_;
    RiskManager risk_;
};

using FlatEngine = MatchingEngine<FlatBackend>;
using ReferenceEngine = MatchingEngine<ReferenceBackend>;

}  // namespace titan

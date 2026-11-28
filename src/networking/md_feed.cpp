#include "titan/networking/md_feed.hpp"

#include <algorithm>

namespace titan::net {

MdBooks::MdBooks(std::uint32_t symbols, std::uint32_t max_orders)
    : symbols_(symbols), max_orders_(max_orders) {
    clear();
}

void MdBooks::clear() {
    books_.clear();
    storage_ = std::make_unique<BookStorage>(max_orders_);
    books_.reserve(symbols_);
    for (std::uint32_t s = 0; s < symbols_; ++s) {
        books_.emplace_back(*storage_, SymbolId(s), PriceLadder::Config{100, 1024, 64});
    }
}

bool MdBooks::apply(const MdMessage& m) {
    if (raw(m.symbol) >= symbols_) return false;
    FlatBook& b = books_[raw(m.symbol)];
    switch (m.kind) {
        case MdKind::Add:
            if (m.qty == 0 || m.price.v <= 0 || storage_->pool.in_use() == max_orders_)
                return false;
            if (storage_->index.find(m.order) != kNil) return false;
            b.rest({m.order, ClientId{0}, m.side, m.price, m.qty});
            return true;
        case MdKind::Execute: {
            const auto o = b.find(m.order);
            if (!o || m.qty == 0 || m.qty > o->qty) return false;
            if (m.qty == o->qty) {
                b.cancel(m.order);
                return true;
            }
            return b.reduce_to(m.order, o->qty - m.qty);
        }
        case MdKind::Resize:
            return b.reduce_to(m.order, m.qty);
        case MdKind::Delete:
            return b.cancel(m.order).has_value();
        case MdKind::State:
            return true;
    }
    return false;
}

std::vector<MdMessage> MdBooks::snapshot() const {
    std::vector<MdMessage> out;
    out.reserve(orders());
    for (std::uint32_t s = 0; s < symbols_; ++s) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            books_[s].for_each(side, [&](const RestingOrder& o) {
                out.push_back({o.id, o.price, o.qty, SymbolId(s), MdKind::Add, side});
            });
        }
    }
    return out;
}

std::uint64_t MdBooks::hash() const {
    StateHash h;
    for (const FlatBook& b : books_) {
        for (const Side side : {Side::Buy, Side::Sell}) {
            h.add(std::uint64_t{0xb00c});
            b.for_each(side, [&](const RestingOrder& o) {
                h.add(o.id);
                h.add(o.price.v);
                h.add(o.qty);
            });
        }
    }
    return h.value();
}

MdPublisher::MdPublisher(std::uint64_t session, std::uint32_t symbols, std::uint32_t max_orders,
                         std::size_t history)
    : session_(session), books_(symbols, max_orders), history_(history), packet_(kMaxPacket) {}

void MdPublisher::seed(std::span<const MdMessage> orders) {
    for (const MdMessage& m : orders) {
        [[maybe_unused]] const bool ok = books_.apply(m);
        assert(ok);
    }
}

void MdPublisher::publish(const Event& e) {
    const auto m = to_market_data(e);
    if (!m) return;
    [[maybe_unused]] const bool ok = books_.apply(*m);
    assert(ok);
    assert(pending_ < kMaxPerPacket);
    history_[next_ % history_.size()] = *m;
    store_message(packet_.data() + kMdHeaderSize + pending_ * kMdMessageSize, *m);
    ++next_;
    ++pending_;
}

std::span<const std::byte> MdPublisher::flush() {
    if (pending_ == 0) return {};
    store_header(packet_.data(),
                 {session_, next_ - pending_, static_cast<std::uint16_t>(pending_)});
    const std::size_t size = kMdHeaderSize + pending_ * kMdMessageSize;
    pending_ = 0;
    return std::span(packet_).first(size);
}

std::span<const std::byte> MdPublisher::heartbeat() {
    assert(pending_ == 0);
    store_header(packet_.data(), {session_, next_, 0});
    return std::span(packet_).first(kMdHeaderSize);
}

RecoveryReply MdPublisher::answer(const RecoveryRequest& r) const {
    const SeqNo oldest = next_ > history_.size() ? next_ - history_.size() : 1;
    RecoveryReply out;
    out.session = session_;
    if (r.kind == RecoveryKind::Retransmit && r.from >= oldest && r.from <= next_) {
        out.kind = RecoveryKind::Retransmit;
        out.seq = r.from;
        const SeqNo end = std::min<SeqNo>(next_, r.from + r.count);
        for (SeqNo s = r.from; s < end; ++s) out.messages.push_back(history_[s % history_.size()]);
        return out;
    }
    out.kind = RecoveryKind::Snapshot;
    out.seq = next_;
    out.messages = books_.snapshot();
    return out;
}

FeedClient::FeedClient(const Config& cfg) : cfg_(cfg), books_(cfg.symbols, cfg.max_orders) {}

void FeedClient::need_snapshot() {
    if (state_ == State::NeedSnapshot) return;
    state_ = State::NeedSnapshot;
    requested_ = false;
}

void FeedClient::on_packet(std::span<const std::byte> packet) {
    const auto h = load_header(packet);
    if (!h) {
        ++stats_.malformed;
        return;
    }
    if (h->session != session_) {
        // New publisher incarnation: nothing from the old one means anything any more.
        session_ = h->session;
        pending_.clear();
        announced_ = 0;
        next_ = 0;
        requested_ = false;
        state_ = State::NeedSnapshot;
    }
    announced_ = std::max(announced_, h->seq + h->count);
    for (std::size_t i = 0; i < h->count; ++i) {
        const auto m = load_message(packet.data() + kMdHeaderSize + i * kMdMessageSize);
        if (!m) {
            ++stats_.malformed;
            return;
        }
        offer(h->seq + i, *m);
    }
    drain();
    note_gap();
}

void FeedClient::offer(SeqNo seq, const MdMessage& m) {
    if (state_ != State::NeedSnapshot) {
        if (seq < next_) {
            ++stats_.duplicates;
            return;
        }
        if (seq == next_ && pending_.empty()) {
            ++next_;
            ++stats_.applied;
            if (!books_.apply(m)) {
                ++stats_.inconsistent;
                need_snapshot();
            }
            return;
        }
    }
    if (pending_.size() >= cfg_.max_buffered) {
        // Too far behind to be worth replaying. While waiting for a snapshot, keep the newest
        // messages; the snapshot will be at least as new as the ones thrown away.
        need_snapshot();
        pending_.erase(pending_.begin());
    }
    if (pending_.emplace(seq, m).second) {
        ++stats_.buffered;
    } else {
        ++stats_.duplicates;
    }
}

void FeedClient::drain() {
    if (state_ == State::NeedSnapshot) return;
    while (!pending_.empty() && pending_.begin()->first <= next_) {
        const auto [seq, m] = *pending_.begin();
        pending_.erase(pending_.begin());
        if (seq < next_) {
            ++stats_.duplicates;
            continue;
        }
        ++next_;
        ++stats_.applied;
        if (!books_.apply(m)) {
            ++stats_.inconsistent;
            return need_snapshot();
        }
    }
}

void FeedClient::note_gap() {
    if (state_ == State::NeedSnapshot) return;
    if (next_ >= announced_) {
        state_ = State::Live;
        requested_ = false;
        gap_age_ = 0;
        return;
    }
    if (state_ == State::Live) {
        state_ = State::Gap;
        gap_age_ = 0;
        ++stats_.gaps;
    } else {
        ++gap_age_;
    }
}

std::optional<RecoveryRequest> FeedClient::take_request() {
    if (requested_) return std::nullopt;
    if (state_ == State::NeedSnapshot) {
        requested_ = true;
        return RecoveryRequest{RecoveryKind::Snapshot, 0, 0};
    }
    if (state_ == State::Gap && gap_age_ >= cfg_.reorder_grace) {
        requested_ = true;
        const SeqNo end = pending_.empty() ? announced_ : pending_.begin()->first;
        return RecoveryRequest{RecoveryKind::Retransmit, next_,
                               static_cast<std::uint32_t>(std::min<SeqNo>(end - next_, 1U << 16))};
    }
    return std::nullopt;
}

void FeedClient::on_reply(const RecoveryReply& r) {
    requested_ = false;
    if (session_ != 0 && r.session != session_) return;  // answer from a previous incarnation
    if (r.kind == RecoveryKind::Snapshot) {
        if (state_ != State::NeedSnapshot && r.seq <= next_) return;  // would move us backwards
        session_ = r.session;
        books_.clear();
        for (const MdMessage& m : r.messages) {
            if (!books_.apply(m)) {
                ++stats_.inconsistent;
                state_ = State::NeedSnapshot;
                return;
            }
        }
        next_ = r.seq;
        announced_ = std::max(announced_, r.seq);
        state_ = State::Live;
        ++stats_.snapshots;
    } else {
        if (state_ == State::NeedSnapshot) return;
        ++stats_.retransmits;
        for (std::size_t i = 0; i < r.messages.size(); ++i) {
            const SeqNo seq = r.seq + i;
            if (seq >= next_) pending_.emplace(seq, r.messages[i]);
        }
    }
    drain();
    if (state_ != State::NeedSnapshot) {
        // A new hole may already be visible behind the one just filled.
        state_ = next_ >= announced_ ? State::Live : State::Gap;
        gap_age_ = state_ == State::Gap ? cfg_.reorder_grace : 0;
    }
}

}  // namespace titan::net

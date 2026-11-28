#include "titan/networking/md_protocol.hpp"

namespace titan::net {

void store_message(std::byte* p, const MdMessage& m) noexcept {
    store_le(p, raw(m.order));
    store_le(p + 8, static_cast<std::uint32_t>(m.price.v));
    store_le(p + 12, m.qty);
    store_le(p + 16, raw(m.symbol));
    store_le(p + 18, static_cast<std::uint8_t>(m.kind));
    store_le(p + 19, static_cast<std::uint8_t>(m.side));
}

std::optional<MdMessage> load_message(const std::byte* p) noexcept {
    const auto kind = load_le<std::uint8_t>(p + 18);
    const auto side = load_le<std::uint8_t>(p + 19);
    if (kind < 1 || kind > 5 || side > 1) return std::nullopt;
    MdMessage m;
    m.order = OrderId{load_le<std::uint64_t>(p)};
    m.price = Price{static_cast<std::int32_t>(load_le<std::uint32_t>(p + 8))};
    m.qty = load_le<std::uint32_t>(p + 12);
    m.symbol = SymbolId{load_le<std::uint16_t>(p + 16)};
    m.kind = static_cast<MdKind>(kind);
    m.side = static_cast<Side>(side);
    return m;
}

void store_header(std::byte* p, const MdPacketHeader& h) noexcept {
    store_le(p, kMdMagic);
    store_le(p + 2, h.count);
    store_le(p + 4, h.session);
    store_le(p + 12, h.seq);
}

std::optional<MdPacketHeader> load_header(std::span<const std::byte> packet) noexcept {
    if (packet.size() < kMdHeaderSize) return std::nullopt;
    if (load_le<std::uint16_t>(packet.data()) != kMdMagic) return std::nullopt;
    MdPacketHeader h;
    h.count = load_le<std::uint16_t>(packet.data() + 2);
    h.session = load_le<std::uint64_t>(packet.data() + 4);
    h.seq = load_le<std::uint64_t>(packet.data() + 12);
    if (h.count > kMaxPerPacket) return std::nullopt;
    if (packet.size() != kMdHeaderSize + h.count * kMdMessageSize) return std::nullopt;
    return h;
}

std::optional<MdMessage> to_market_data(const Event& e) noexcept {
    MdMessage m;
    m.order = e.order;
    m.price = e.price;
    m.qty = e.qty;
    m.symbol = e.symbol;
    m.side = e.side;
    switch (e.kind) {
        case EventKind::Rested:
            m.kind = MdKind::Add;
            m.qty = e.leaves;
            return m;
        case EventKind::Executed:
            m.kind = MdKind::Execute;
            return m;
        case EventKind::Canceled:
            if (!e.on_book) return std::nullopt;
            m.kind = MdKind::Delete;
            return m;
        case EventKind::Replaced:
            m.kind = e.kept ? MdKind::Resize : MdKind::Delete;
            m.qty = e.leaves;
            return m;
        case EventKind::StateChanged:
            m.kind = MdKind::State;
            return m;
        case EventKind::Accepted:
        case EventKind::Rejected:
            return std::nullopt;
    }
    return std::nullopt;
}

void store_request(std::byte* p, const RecoveryRequest& r) noexcept {
    store_le(p, static_cast<std::uint8_t>(r.kind));
    store_le(p + 1, r.from);
    store_le(p + 9, r.count);
}

std::optional<RecoveryRequest> load_request(std::span<const std::byte> in) noexcept {
    if (in.size() < kRecoveryRequestSize) return std::nullopt;
    const auto kind = load_le<std::uint8_t>(in.data());
    if (kind != 1 && kind != 2) return std::nullopt;
    RecoveryRequest r;
    r.kind = static_cast<RecoveryKind>(kind);
    r.from = load_le<std::uint64_t>(in.data() + 1);
    r.count = load_le<std::uint32_t>(in.data() + 9);
    return r;
}

void append_reply(std::vector<std::byte>& out, const RecoveryReply& r) {
    const std::size_t at = out.size();
    out.resize(at + kRecoveryReplyHeader + r.messages.size() * kMdMessageSize);
    std::byte* p = out.data() + at;
    store_le(p, static_cast<std::uint8_t>(r.kind == RecoveryKind::Snapshot ? 'S' : 'M'));
    store_le(p + 1, r.session);
    store_le(p + 9, r.seq);
    store_le(p + 17, static_cast<std::uint32_t>(r.messages.size()));
    p += kRecoveryReplyHeader;
    for (const MdMessage& m : r.messages) {
        store_message(p, m);
        p += kMdMessageSize;
    }
}

std::optional<RecoveryReply> load_reply_header(std::span<const std::byte> in,
                                               std::uint32_t& count) noexcept {
    if (in.size() < kRecoveryReplyHeader) return std::nullopt;
    const auto kind = load_le<std::uint8_t>(in.data());
    if (kind != 'S' && kind != 'M') return std::nullopt;
    RecoveryReply r;
    r.kind = kind == 'S' ? RecoveryKind::Snapshot : RecoveryKind::Retransmit;
    r.session = load_le<std::uint64_t>(in.data() + 1);
    r.seq = load_le<std::uint64_t>(in.data() + 9);
    count = load_le<std::uint32_t>(in.data() + 17);
    if (count > kMaxRecoveryMessages) return std::nullopt;
    return r;
}

}  // namespace titan::net

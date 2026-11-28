#include "titan/networking/protocol.hpp"

namespace titan::net {

namespace {

class Out {
  public:
    Out(std::byte* p, MsgType t) : start_(p), p_(p + kFrameHeader) {
        put(static_cast<std::uint8_t>(t));
    }
    template <std::unsigned_integral T>
    Out& put(T v) noexcept {
        store_le(p_, v);
        p_ += sizeof v;
        return *this;
    }
    std::size_t finish() noexcept {
        const auto n = static_cast<std::size_t>(p_ - start_);
        store_le(start_, static_cast<std::uint16_t>(n - kFrameHeader));
        return n;
    }

  private:
    std::byte* start_;
    std::byte* p_;
};

class In {
  public:
    explicit In(std::span<const std::byte> s) : s_(s) {}
    template <std::unsigned_integral T>
    T get() noexcept {
        const T v = load_le<T>(s_.data() + pos_);
        pos_ += sizeof v;
        return v;
    }

  private:
    std::span<const std::byte> s_;
    std::size_t pos_{1};  // past the type byte
};

constexpr std::size_t kLoginSize = 1 + 1 + 4;
constexpr std::size_t kLoginAckSize = 1 + 1;
constexpr std::size_t kNewSize = 1 + 8 + 2 + 3 + 4 + 4;
constexpr std::size_t kCancelSize = 1 + 8 + 8 + 2;
constexpr std::size_t kReplaceSize = 1 + 8 + 8 + 2 + 4 + 4;
constexpr std::size_t kReportSize = 1 + 3 * 8 + 3 * 4 + 2 + 4;
static_assert(kReportSize <= kMaxFrame);

std::uint32_t u32(Price p) {
    return static_cast<std::uint32_t>(p.v);
}
Price price(std::uint32_t v) {
    return Price{static_cast<std::int32_t>(v)};
}

}  // namespace

std::size_t encode(std::byte* out, const Login& m) noexcept {
    return Out(out, MsgType::Login).put(m.version).put(raw(m.client)).finish();
}
std::size_t encode(std::byte* out, const LoginAck& m) noexcept {
    return Out(out, MsgType::LoginAck).put(raw(m.status)).finish();
}
std::size_t encode(std::byte* out, const Heartbeat&) noexcept {
    return Out(out, MsgType::Heartbeat).finish();
}
std::size_t encode(std::byte* out, const OrderRequest& m) noexcept {
    const Command& c = m.cmd;
    switch (c.kind) {
        case CommandKind::Cancel:
            return Out(out, MsgType::Cancel)
                .put(c.token)
                .put(raw(c.order))
                .put(raw(c.symbol))
                .finish();
        case CommandKind::Replace:
            return Out(out, MsgType::Replace)
                .put(c.token)
                .put(raw(c.order))
                .put(raw(c.symbol))
                .put(u32(c.price))
                .put(c.qty)
                .finish();
        default:
            return Out(out, MsgType::New)
                .put(c.token)
                .put(raw(c.symbol))
                .put(raw(c.side))
                .put(raw(c.type))
                .put(raw(c.tif))
                .put(u32(c.price))
                .put(c.qty)
                .finish();
    }
}
std::size_t encode(std::byte* out, const Report& m) noexcept {
    return Out(out, MsgType::Report)
        .put(m.seq)
        .put(m.token)
        .put(raw(m.order))
        .put(u32(m.price))
        .put(m.qty)
        .put(m.leaves)
        .put(raw(m.symbol))
        .put(raw(m.kind))
        .put(raw(m.side))
        .put(raw(m.reason))
        .put(m.kept)
        .finish();
}

std::optional<Message> decode(std::span<const std::byte> f) noexcept {
    if (f.empty()) return std::nullopt;
    In in(f);
    switch (static_cast<MsgType>(f[0])) {
        case MsgType::Login: {
            if (f.size() != kLoginSize) return std::nullopt;
            Login m;
            m.version = in.get<std::uint8_t>();
            m.client = ClientId{in.get<std::uint32_t>()};
            return m;
        }
        case MsgType::LoginAck: {
            if (f.size() != kLoginAckSize) return std::nullopt;
            return LoginAck{static_cast<LoginStatus>(in.get<std::uint8_t>())};
        }
        case MsgType::Heartbeat:
            if (f.size() != 1) return std::nullopt;
            return Heartbeat{};
        case MsgType::New: {
            if (f.size() != kNewSize) return std::nullopt;
            OrderRequest m;
            m.cmd.kind = CommandKind::New;
            m.cmd.token = in.get<std::uint64_t>();
            m.cmd.symbol = SymbolId{in.get<std::uint16_t>()};
            m.cmd.side = static_cast<Side>(in.get<std::uint8_t>());
            m.cmd.type = static_cast<OrdType>(in.get<std::uint8_t>());
            m.cmd.tif = static_cast<Tif>(in.get<std::uint8_t>());
            m.cmd.price = price(in.get<std::uint32_t>());
            m.cmd.qty = in.get<std::uint32_t>();
            return m;
        }
        case MsgType::Cancel: {
            if (f.size() != kCancelSize) return std::nullopt;
            OrderRequest m;
            m.cmd.kind = CommandKind::Cancel;
            m.cmd.token = in.get<std::uint64_t>();
            m.cmd.order = OrderId{in.get<std::uint64_t>()};
            m.cmd.symbol = SymbolId{in.get<std::uint16_t>()};
            return m;
        }
        case MsgType::Replace: {
            if (f.size() != kReplaceSize) return std::nullopt;
            OrderRequest m;
            m.cmd.kind = CommandKind::Replace;
            m.cmd.token = in.get<std::uint64_t>();
            m.cmd.order = OrderId{in.get<std::uint64_t>()};
            m.cmd.symbol = SymbolId{in.get<std::uint16_t>()};
            m.cmd.price = price(in.get<std::uint32_t>());
            m.cmd.qty = in.get<std::uint32_t>();
            return m;
        }
        case MsgType::Report: {
            if (f.size() != kReportSize) return std::nullopt;
            Report m;
            m.seq = in.get<std::uint64_t>();
            m.token = in.get<std::uint64_t>();
            m.order = OrderId{in.get<std::uint64_t>()};
            m.price = price(in.get<std::uint32_t>());
            m.qty = in.get<std::uint32_t>();
            m.leaves = in.get<std::uint32_t>();
            m.symbol = SymbolId{in.get<std::uint16_t>()};
            m.kind = static_cast<EventKind>(in.get<std::uint8_t>());
            m.side = static_cast<Side>(in.get<std::uint8_t>());
            m.reason = static_cast<Reason>(in.get<std::uint8_t>());
            m.kept = in.get<std::uint8_t>();
            return m;
        }
    }
    return std::nullopt;
}

FrameState split(std::span<const std::byte> in, std::span<const std::byte>& body,
                 std::size_t& consumed) noexcept {
    if (in.size() < kFrameHeader) return FrameState::NeedMore;
    const std::size_t len = load_le<std::uint16_t>(in.data());
    if (len == 0 || len > kMaxFrame) return FrameState::Invalid;
    if (in.size() < kFrameHeader + len) return FrameState::NeedMore;
    body = in.subspan(kFrameHeader, len);
    consumed = kFrameHeader + len;
    return FrameState::Complete;
}

}  // namespace titan::net

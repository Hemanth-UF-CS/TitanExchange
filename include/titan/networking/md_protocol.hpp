#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "titan/core/endian.hpp"
#include "titan/matching/event.hpp"

namespace titan::net {

// Order-by-order market data. A packet carries a session id, the sequence number of its first
// message and up to kMaxPerPacket fixed-size messages with consecutive sequence numbers. A packet
// with no messages is a heartbeat announcing the next sequence number.
enum class MdKind : std::uint8_t {
    Add = 1,      // new order at the back of its price level
    Execute = 2,  // qty traded off the order
    Resize = 3,   // order shrunk in place, qty is the new size
    Delete = 4,
    State = 5,  // trading state in qty, no order
};

struct MdMessage {
    OrderId order{};
    Price price{};
    Qty qty{0};
    SymbolId symbol{};
    MdKind kind{};
    Side side{};
    bool operator==(const MdMessage&) const = default;
};

inline constexpr std::size_t kMdMessageSize = 20;
inline constexpr std::size_t kMdHeaderSize = 20;  // magic:u16 count:u16 session:u64 seq:u64
inline constexpr std::uint16_t kMdMagic = 0x544d;
inline constexpr std::size_t kMaxPerPacket = 64;
inline constexpr std::size_t kMaxPacket = kMdHeaderSize + kMaxPerPacket * kMdMessageSize;

struct MdPacketHeader {
    std::uint64_t session{0};
    SeqNo seq{0};
    std::uint16_t count{0};
};

void store_message(std::byte* p, const MdMessage& m) noexcept;
std::optional<MdMessage> load_message(const std::byte* p) noexcept;
void store_header(std::byte* p, const MdPacketHeader& h) noexcept;
// Validates magic, count and that the packet is exactly as long as it should be.
std::optional<MdPacketHeader> load_header(std::span<const std::byte> packet) noexcept;

// What a book event looks like on the feed, if it is visible at all.
std::optional<MdMessage> to_market_data(const Event& e) noexcept;

// Recovery service, over TCP. Little-endian.
//   request  := kind:u8 from:u64 count:u32
//   Retransmit reply := 'M' session:u64 from:u64 count:u32 message*
//   Snapshot reply   := 'S' session:u64 next:u64 count:u32 message*   (Add messages, best first)
// A retransmit that reaches further back than the publisher's history is answered by a snapshot.
enum class RecoveryKind : std::uint8_t { Retransmit = 1, Snapshot = 2 };
struct RecoveryRequest {
    RecoveryKind kind{};
    SeqNo from{0};
    std::uint32_t count{0};
};
inline constexpr std::size_t kRecoveryRequestSize = 13;
inline constexpr std::size_t kRecoveryReplyHeader = 21;
inline constexpr std::uint32_t kMaxRecoveryMessages = 1U << 20;

struct RecoveryReply {
    RecoveryKind kind{};
    std::uint64_t session{0};
    SeqNo seq{0};  // first message, or first live sequence after the snapshot
    std::vector<MdMessage> messages;
};

void store_request(std::byte* p, const RecoveryRequest& r) noexcept;
std::optional<RecoveryRequest> load_request(std::span<const std::byte> in) noexcept;
void append_reply(std::vector<std::byte>& out, const RecoveryReply& r);
// `count` is the number of messages that follow the header.
std::optional<RecoveryReply> load_reply_header(std::span<const std::byte> in,
                                               std::uint32_t& count) noexcept;

}  // namespace titan::net

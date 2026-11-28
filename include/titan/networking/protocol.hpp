#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "titan/core/endian.hpp"
#include "titan/matching/command.hpp"
#include "titan/matching/event.hpp"

namespace titan::net {

// Order entry protocol. Little-endian, fixed layouts, no padding.
//   frame := length:u16 (bytes that follow) type:u8 body
inline constexpr std::uint8_t kProtocolVersion = 1;
inline constexpr std::size_t kFrameHeader = 2;
inline constexpr std::size_t kMaxFrame = 64;

enum class MsgType : std::uint8_t {
    Login = 'L',
    New = 'N',
    Cancel = 'C',
    Replace = 'R',
    Heartbeat = 'H',
    LoginAck = 'l',
    Report = 'r',
};

struct Login {
    std::uint8_t version{kProtocolVersion};
    ClientId client{};
};
enum class LoginStatus : std::uint8_t { Ok = 0, BadVersion = 1, UnknownClient = 2, AlreadyOn = 3 };
struct LoginAck {
    LoginStatus status{};
};
struct Heartbeat {};
struct OrderRequest {
    Command cmd;  // ts and client are filled in by the server
};
// One side's view of an event. The counterparty is not disclosed.
struct Report {
    SeqNo seq{0};
    std::uint64_t token{0};
    OrderId order{};
    Price price{};
    Qty qty{0};
    Qty leaves{0};
    SymbolId symbol{};
    EventKind kind{};
    Side side{};
    Reason reason{};
    std::uint8_t kept{0};
    bool operator==(const Report&) const = default;
};

using Message = std::variant<Login, LoginAck, Heartbeat, OrderRequest, Report>;

// Encoders write one frame and return its size. `out` must hold kMaxFrame + kFrameHeader bytes.
std::size_t encode(std::byte* out, const Login& m) noexcept;
std::size_t encode(std::byte* out, const LoginAck& m) noexcept;
std::size_t encode(std::byte* out, const Heartbeat& m) noexcept;
std::size_t encode(std::byte* out, const OrderRequest& m) noexcept;
std::size_t encode(std::byte* out, const Report& m) noexcept;

// Decodes a frame body (type byte onwards). nullopt if malformed. Enumerators inside order
// requests are not checked here; the engine rejects bad ones so the client gets an answer.
std::optional<Message> decode(std::span<const std::byte> frame) noexcept;

enum class FrameState : std::uint8_t { Complete, NeedMore, Invalid };
// Looks for one frame at the start of `in`. On Complete, `body` is set and `consumed` is its size.
FrameState split(std::span<const std::byte> in, std::span<const std::byte>& body,
                 std::size_t& consumed) noexcept;

}  // namespace titan::net

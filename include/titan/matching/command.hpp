#pragma once

#include <cstdint>
#include <type_traits>

#include "titan/core/types.hpp"

namespace titan {

enum class CommandKind : std::uint8_t {
    New = 1,
    Cancel = 2,
    Replace = 3,
    SetState = 4,   // `arg` holds a TradingState
    SetClient = 5,  // `arg` 1 enables, 0 disables new orders for `client`
};

enum class TradingState : std::uint8_t { Trading = 0, Halted = 1, Closed = 2 };

// The only input the engine accepts. Wall-clock time arrives as data so replay does not need one.
struct Command {
    Nanos ts{0};
    std::uint64_t token{0};  // echoed in the acknowledgement, opaque to the engine
    OrderId order{};         // cancel and replace
    ClientId client{};
    Price price{};
    Qty qty{0};  // replace: new open quantity
    SymbolId symbol{};
    CommandKind kind{CommandKind::New};
    Side side{};
    OrdType type{};
    Tif tif{};
    std::uint8_t arg{0};
    std::uint8_t reserved{0};
    std::uint32_t reserved2{0};
};
static_assert(sizeof(Command) == 48 && std::is_trivially_copyable_v<Command>);

}  // namespace titan

#pragma once

#include "titan/matching/engine.hpp"

// Fixed demo configuration shared by the server and the journal tool. The journal stores a hash of
// it, so a journal can only be replayed with the configuration it was written under.
inline titan::EngineConfig demo_config() {
    titan::EngineConfig cfg;
    for (const char* name : {"ALFA", "BRVO", "CHRL", "DLTA"}) {
        titan::InstrumentConfig ins;
        ins.name = name;
        ins.band_bps = 1'000;  // 10%
        cfg.instruments.push_back(ins);
    }
    cfg.clients.assign(16, titan::ClientLimits{});
    cfg.max_orders = 1U << 18;
    return cfg;
}

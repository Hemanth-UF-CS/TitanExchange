#pragma once

#include "titan/matching/command.hpp"

namespace titan {

// Write-ahead log seam between the engine thread and persistence.
class CommandLog {
  public:
    CommandLog() = default;
    CommandLog(const CommandLog&) = delete;
    CommandLog& operator=(const CommandLog&) = delete;
    virtual ~CommandLog() = default;

    // Buffers one command. False on an unrecoverable error.
    [[nodiscard]] virtual bool append(SeqNo seq, const Command& c) = 0;
    // Makes everything appended so far as durable as the log's policy promises.
    [[nodiscard]] virtual bool commit() = 0;
};

}  // namespace titan

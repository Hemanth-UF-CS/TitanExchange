#include "titan/networking/server.hpp"

#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "titan/messaging/doorbell.hpp"
#include "titan/messaging/spsc_ring.hpp"
#include "titan/networking/md_feed.hpp"
#include "titan/networking/poller.hpp"
#include "titan/networking/protocol.hpp"
#include "titan/networking/socket.hpp"

namespace titan::net {

namespace {

constexpr std::uint64_t kListenTag = 0;
constexpr std::size_t kReadBuffer = 16 * 1024;
constexpr int kSpinLimit = 2'000;
constexpr auto kMdHeartbeat = std::chrono::milliseconds(50);

Nanos wall_clock() {
    return static_cast<Nanos>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count());
}

void bump(std::atomic<std::uint64_t>& c, std::uint64_t n = 1) {
    c.fetch_add(n, std::memory_order_relaxed);
}

// Growable send queue with a hard cap.
class SendBuffer {
  public:
    void append(std::span<const std::byte> b) { data_.insert(data_.end(), b.begin(), b.end()); }
    [[nodiscard]] std::size_t size() const { return data_.size() - pos_; }
    // False on a dead connection.
    bool flush(int fd) {
        while (size() > 0) {
            const IoResult r = write_some(fd, std::span(data_).subspan(pos_));
            if (r.status == IoStatus::WouldBlock) break;
            if (r.status != IoStatus::Ok) return false;
            pos_ += r.bytes;
        }
        if (pos_ == data_.size()) {
            data_.clear();
            pos_ = 0;
        } else if (pos_ > 64 * 1024) {
            data_.erase(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(pos_));
            pos_ = 0;
        }
        return true;
    }

  private:
    std::vector<std::byte> data_;
    std::size_t pos_{0};
};

Report make_report(const Event& e, bool taker_view) {
    Report r;
    r.seq = e.seq;
    r.token = taker_view ? 0 : e.token;
    r.order = taker_view ? e.contra : e.order;
    r.price = e.price;
    r.qty = e.qty;
    r.leaves = taker_view ? e.contra_leaves : e.leaves;
    r.symbol = e.symbol;
    r.kind = e.kind;
    r.side = taker_view ? opposite(e.side) : e.side;
    r.reason = e.reason;
    r.kept = e.kept;
    return r;
}

}  // namespace

struct ExchangeServer::Impl {
    Impl(FlatEngine& e, CommandLog* l, const ServerConfig& c)
        : engine(e),
          log(l),
          cfg(c),
          inbound(c.inbound_capacity),
          outbound(c.outbound_capacity),
          md_ring(c.md_capacity),
          order_listener(tcp_listen(c.order_port)),
          recovery_listener(tcp_listen(c.recovery_port)),
          publisher(wall_clock(), static_cast<std::uint32_t>(e.symbols()), 1U << 20, c.md_history) {
        if (cfg.md_port != 0) md_socket = udp_connect(cfg.md_port);
        std::vector<MdMessage> seed;
        for (std::size_t s = 0; s < engine.symbols(); ++s) {
            for (const Side side : {Side::Buy, Side::Sell}) {
                engine.book(SymbolId(s)).for_each(side, [&](const RestingOrder& o) {
                    seed.push_back({o.id, o.price, o.qty, SymbolId(s), MdKind::Add, o.side});
                });
            }
        }
        publisher.seed(seed);
    }

    // ---- gateway thread ----

    struct Session {
        Fd fd;
        std::array<std::byte, kReadBuffer> in;
        std::size_t in_size{0};
        SendBuffer out;
        bool logged_in{false};
        bool want_write{false};
        bool reading{true};
        ClientId client{};
    };

    void gateway_main() {
        gw_poller.add(order_listener.get(), kListenTag, true, false);
        std::array<PollEvent, 64> evs;
        while (running.load(std::memory_order_acquire)) {
            bool progress = drain_outbound();
            progress |= drain_admin();
            // Retry sessions that were parked because the inbound ring was full.
            bool parked = false;
            for (auto it = sessions.begin(); it != sessions.end();) {
                auto& [tag, s] = *it;
                ++it;  // parse() may erase
                if (!s->reading) parked |= !resume(tag, *s);
            }

            int timeout = 100;
            if (cfg.busy_poll || progress) {
                timeout = 0;
            } else if (parked) {
                timeout = 1;
            } else {
                gw_bell.arm();
                if (outbound.size_approx() != 0) timeout = 0;
            }
            const std::size_t n = gw_poller.wait(evs, timeout);
            gw_bell.disarm();
            for (std::size_t i = 0; i < n; ++i) on_gateway_event(evs[i]);
        }
        sessions.clear();
    }

    void on_gateway_event(const PollEvent& ev) {
        if (ev.tag == kListenTag) {
            while (Fd fd = accept_nonblocking(order_listener)) {
                const std::uint64_t tag = next_tag++;
                gw_poller.add(fd.get(), tag, true, false);
                auto s = std::make_unique<Session>();
                s->fd = std::move(fd);
                sessions.emplace(tag, std::move(s));
            }
            return;
        }
        const auto it = sessions.find(ev.tag);
        if (it == sessions.end()) return;
        Session& s = *it->second;
        if (ev.writable && !flush(ev.tag, s)) return;
        if (ev.readable && s.reading) read_session(ev.tag, s);
    }

    void read_session(std::uint64_t tag, Session& s) {
        for (;;) {
            const IoResult r = read_some(s.fd.get(), std::span(s.in).subspan(s.in_size));
            if (r.status == IoStatus::WouldBlock) return;
            if (r.status != IoStatus::Ok) return close_session(tag);
            s.in_size += r.bytes;
            if (!parse(tag, s) || !s.reading) return;
        }
    }

    // Consumes whole frames. Returns false if the session was closed.
    bool parse(std::uint64_t tag, Session& s) {
        std::size_t pos = 0;
        bool blocked = false;
        for (;;) {
            std::span<const std::byte> body;
            std::size_t used = 0;
            const FrameState st = split(std::span(s.in).first(s.in_size).subspan(pos), body, used);
            if (st == FrameState::NeedMore) break;
            const auto m = st == FrameState::Complete ? decode(body) : std::nullopt;
            const Verdict v = m ? handle(tag, s, *m) : Verdict::Drop;
            if (v == Verdict::Drop) {
                bump(stats.protocol_disconnects);
                close_session(tag);
                return false;
            }
            if (v == Verdict::Retry) {
                blocked = true;
                break;
            }
            pos += used;
        }
        std::memmove(s.in.data(), s.in.data() + pos, s.in_size - pos);
        s.in_size -= pos;
        if (inbound_dirty) {
            inbound_dirty = false;
            engine_bell.ring();
        }
        if (blocked && s.reading) {
            bump(stats.inbound_full);
            set_interest(tag, s, false, s.want_write);
        }
        return flush(tag, s);
    }

    bool resume(std::uint64_t tag, Session& s) {
        s.reading = true;
        if (!parse(tag, s)) return true;
        if (!s.reading) return false;
        set_interest(tag, s, true, s.want_write);
        return true;
    }

    enum class Verdict { Ok, Retry, Drop };

    Verdict handle(std::uint64_t tag, Session& s, const Message& m) {
        if (const auto* login = std::get_if<Login>(&m)) {
            if (s.logged_in) return Verdict::Drop;
            LoginAck ack;
            if (login->version != kProtocolVersion) {
                ack.status = LoginStatus::BadVersion;
            } else if (raw(login->client) >= engine.risk().clients()) {
                ack.status = LoginStatus::UnknownClient;
            } else if (by_client.contains(raw(login->client))) {
                ack.status = LoginStatus::AlreadyOn;
            } else {
                s.logged_in = true;
                s.client = login->client;
                by_client[raw(login->client)] = tag;
            }
            send(s, ack);
            return Verdict::Ok;
        }
        if (!s.logged_in) return Verdict::Drop;
        if (std::holds_alternative<Heartbeat>(m)) {
            send(s, Heartbeat{});
            return Verdict::Ok;
        }
        if (const auto* req = std::get_if<OrderRequest>(&m)) {
            Command c = req->cmd;
            c.client = s.client;
            if (!inbound.try_push(c)) return Verdict::Retry;
            inbound_dirty = true;
            return Verdict::Ok;
        }
        return Verdict::Drop;  // server-to-client message from a client
    }

    template <class M>
    void send(Session& s, const M& m) {
        std::array<std::byte, kMaxFrame + kFrameHeader> buf;
        const std::size_t n = encode(buf.data(), m);
        s.out.append(std::span(buf).first(n));
    }

    bool flush(std::uint64_t tag, Session& s) {
        if (!s.out.flush(s.fd.get())) {
            close_session(tag);
            return false;
        }
        if (s.out.size() > cfg.max_send_buffer) {
            bump(stats.slow_disconnects);
            close_session(tag);
            return false;
        }
        const bool want = s.out.size() != 0;
        if (want != s.want_write) set_interest(tag, s, s.reading, want);
        return true;
    }

    void set_interest(std::uint64_t tag, Session& s, bool read, bool write) {
        s.reading = read;
        s.want_write = write;
        gw_poller.update(s.fd.get(), tag, read, write);
    }

    // Resting orders stay on the book; reports for a disconnected client are dropped.
    void close_session(std::uint64_t tag) {
        const auto it = sessions.find(tag);
        if (it == sessions.end()) return;
        gw_poller.remove(it->second->fd.get());
        if (it->second->logged_in) by_client.erase(raw(it->second->client));
        sessions.erase(it);
    }

    bool drain_outbound() {
        std::array<Event, 256> evs;
        const std::size_t n = outbound.pop_batch(evs);
        if (n == 0) return false;
        touched.clear();
        for (std::size_t i = 0; i < n; ++i) {
            const Event& e = evs[i];
            route(e.client, make_report(e, false));
            if (e.kind == EventKind::Executed) route(e.contra_client, make_report(e, true));
        }
        for (const std::uint64_t tag : touched) {
            if (const auto it = sessions.find(tag); it != sessions.end()) flush(tag, *it->second);
        }
        return true;
    }

    void route(ClientId c, const Report& r) {
        const auto it = by_client.find(raw(c));
        if (it == by_client.end()) return;
        send(*sessions.at(it->second), r);
        if (touched.empty() || touched.back() != it->second) touched.push_back(it->second);
    }

    bool drain_admin() {
        const std::lock_guard lock(admin_mutex);
        std::size_t n = 0;
        while (n < admin.size() && inbound.try_push(admin[n])) ++n;
        admin.erase(admin.begin(), admin.begin() + static_cast<std::ptrdiff_t>(n));
        if (n != 0) engine_bell.ring();
        return n != 0;
    }

    // ---- engine thread ----

    void engine_main() {
        std::vector<Command> batch(cfg.max_batch);
        std::vector<Event> events;
        events.reserve(4096);
        struct Sink {
            std::vector<Event>& out;
            void on_event(const Event& e) { out.push_back(e); }
        } sink{events};
        int idle = 0;
        while (running.load(std::memory_order_acquire)) {
            const std::size_t n = inbound.pop_batch(batch);
            if (n == 0) {
                wait_for_input(idle);
                continue;
            }
            idle = 0;
            // One timestamp per batch. It is journaled, so replay sees the same value, and it never
            // runs backwards even if the wall clock does.
            last_ts = std::max(last_ts + 1, wall_clock());
            events.clear();
            bool ok = true;
            for (std::size_t i = 0; i < n && ok; ++i) {
                batch[i].ts = last_ts;
                if (log != nullptr) ok = log->append(engine.command_seq() + 1, batch[i]);
                if (ok) engine.process(batch[i], sink);
            }
            // Nothing leaves the engine before the commands that caused it are committed.
            if (ok && log != nullptr) ok = log->commit();
            if (!ok) {
                fail_flag.store(true, std::memory_order_release);
                return;
            }
            publish(outbound, events, stats.outbound_stalls);
            if (gw_bell.must_ring()) gw_poller.wake();
            publish(md_ring, events, stats.md_stalls);
            if (md_bell.must_ring()) md_poller.wake();
            bump(stats.commands, n);
            bump(stats.events, events.size());
            bump(stats.batches);
        }
    }

    void wait_for_input(int& idle) {
        if (cfg.busy_poll || ++idle < kSpinLimit) {
            cpu_relax();
            return;
        }
        engine_bell.arm();
        if (inbound.size_approx() == 0 && running.load(std::memory_order_acquire)) {
            engine_bell.sleep();
        }
        engine_bell.disarm();
        idle = 0;
    }

    void publish(SpscRing<Event>& ring, std::span<const Event> evs,
                 std::atomic<std::uint64_t>& stalls) {
        bool stalled = false;
        while (!evs.empty()) {
            const std::size_t n = ring.push_batch(evs);
            evs = evs.subspan(n);
            if (n == 0) {
                if (!stalled) bump(stalls);
                stalled = true;
                // The consumer may be asleep with a full ring in front of it.
                if (gw_bell.must_ring()) gw_poller.wake();
                if (md_bell.must_ring()) md_poller.wake();
                if (!running.load(std::memory_order_acquire)) return;
                std::this_thread::yield();
            }
        }
    }

    // ---- publisher thread ----

    struct RecoverySession {
        Fd fd;
        std::array<std::byte, 256> in;
        std::size_t in_size{0};
        SendBuffer out;
        bool want_write{false};
    };

    void publisher_main() {
        md_poller.add(recovery_listener.get(), kListenTag, true, false);
        std::array<PollEvent, 64> evs;
        std::array<Event, 256> batch;
        auto last_sent = std::chrono::steady_clock::now();
        while (running.load(std::memory_order_acquire)) {
            const std::size_t n = md_ring.pop_batch(batch);
            for (std::size_t i = 0; i < n; ++i) {
                publisher.publish(batch[i]);
                if (publisher.packet_ready()) send_packet(publisher.flush());
            }
            const auto now = std::chrono::steady_clock::now();
            if (n != 0) {
                if (const auto p = publisher.flush(); !p.empty()) send_packet(p);
                last_sent = now;
            } else if (now - last_sent > kMdHeartbeat) {
                send_packet(publisher.heartbeat());
                last_sent = now;
            }
            int timeout = static_cast<int>(kMdHeartbeat.count());
            if (cfg.busy_poll || n != 0) {
                timeout = 0;
            } else {
                md_bell.arm();
                if (md_ring.size_approx() != 0) timeout = 0;
            }
            const std::size_t k = md_poller.wait(evs, timeout);
            md_bell.disarm();
            for (std::size_t i = 0; i < k; ++i) on_recovery_event(evs[i]);
        }
        recovery_sessions.clear();
    }

    void send_packet(std::span<const std::byte> p) {
        if (!md_socket) return;
        const std::uint64_t n = stats.md_packets.fetch_add(1, std::memory_order_relaxed) + 1;
        if (cfg.md_drop_every != 0 && n % cfg.md_drop_every == 0) return;
        // A refused or overflowing send is just loss. Subscribers recover from that anyway.
        if (write_some(md_socket.get(), p).status != IoStatus::Ok) bump(stats.md_send_failures);
    }

    void on_recovery_event(const PollEvent& ev) {
        if (ev.tag == kListenTag) {
            while (Fd fd = accept_nonblocking(recovery_listener)) {
                const std::uint64_t tag = next_recovery_tag++;
                md_poller.add(fd.get(), tag, true, false);
                auto s = std::make_unique<RecoverySession>();
                s->fd = std::move(fd);
                recovery_sessions.emplace(tag, std::move(s));
            }
            return;
        }
        const auto it = recovery_sessions.find(ev.tag);
        if (it == recovery_sessions.end()) return;
        RecoverySession& s = *it->second;
        bool alive = true;
        if (ev.writable) alive = s.out.flush(s.fd.get());
        while (alive && ev.readable) {
            const IoResult r = read_some(s.fd.get(), std::span(s.in).subspan(s.in_size));
            if (r.status == IoStatus::WouldBlock) break;
            if (r.status != IoStatus::Ok) {
                alive = false;
                break;
            }
            s.in_size += r.bytes;
            std::size_t pos = 0;
            while (alive && s.in_size - pos >= kRecoveryRequestSize) {
                const auto req = load_request(std::span(s.in).subspan(pos, kRecoveryRequestSize));
                pos += kRecoveryRequestSize;
                // One outstanding reply per connection keeps snapshot memory bounded.
                if (!req || s.out.size() != 0) {
                    alive = false;
                    break;
                }
                std::vector<std::byte> reply;
                append_reply(reply, publisher.answer(*req));
                s.out.append(reply);
                alive = s.out.flush(s.fd.get());
            }
            std::memmove(s.in.data(), s.in.data() + pos, s.in_size - pos);
            s.in_size -= pos;
        }
        if (!alive) {
            md_poller.remove(s.fd.get());
            recovery_sessions.erase(it);
            return;
        }
        const bool want = s.out.size() != 0;
        if (want != s.want_write) {
            s.want_write = want;
            md_poller.update(s.fd.get(), ev.tag, true, want);
        }
    }

    FlatEngine& engine;
    CommandLog* log;
    ServerConfig cfg;
    ServerStats stats;

    SpscRing<Command> inbound;  // gateway -> engine
    SpscRing<Event> outbound;   // engine -> gateway
    SpscRing<Event> md_ring;    // engine -> publisher
    Doorbell engine_bell;
    Doorbell gw_bell;
    Doorbell md_bell;

    std::atomic<bool> running{false};
    std::atomic<bool> fail_flag{false};

    // gateway thread
    Poller gw_poller;
    Fd order_listener;
    std::unordered_map<std::uint64_t, std::unique_ptr<Session>> sessions;
    std::unordered_map<std::uint32_t, std::uint64_t> by_client;
    std::vector<std::uint64_t> touched;
    std::uint64_t next_tag{1};
    bool inbound_dirty{false};
    std::mutex admin_mutex;
    std::vector<Command> admin;

    // engine thread
    Nanos last_ts{0};

    // publisher thread
    Poller md_poller;
    Fd recovery_listener;
    Fd md_socket;
    MdPublisher publisher;
    std::unordered_map<std::uint64_t, std::unique_ptr<RecoverySession>> recovery_sessions;
    std::uint64_t next_recovery_tag{1};

    std::thread gateway_thread;
    std::thread engine_thread;
    std::thread publisher_thread;
};

ExchangeServer::ExchangeServer(FlatEngine& engine, CommandLog* log, const ServerConfig& cfg)
    : impl_(std::make_unique<Impl>(engine, log, cfg)) {}

ExchangeServer::~ExchangeServer() {
    stop();
}

void ExchangeServer::start() {
    Impl& s = *impl_;
    if (s.running.exchange(true)) return;
    s.engine_thread = std::thread([&s] { s.engine_main(); });
    s.publisher_thread = std::thread([&s] { s.publisher_main(); });
    s.gateway_thread = std::thread([&s] { s.gateway_main(); });
}

void ExchangeServer::stop() {
    Impl& s = *impl_;
    if (!s.running.exchange(false)) return;
    s.engine_bell.ring();
    s.gw_poller.wake();
    s.md_poller.wake();
    s.gateway_thread.join();
    s.engine_thread.join();
    s.publisher_thread.join();
}

void ExchangeServer::submit_admin(const Command& c) {
    {
        const std::lock_guard lock(impl_->admin_mutex);
        impl_->admin.push_back(c);
    }
    impl_->gw_poller.wake();
}

std::uint16_t ExchangeServer::order_port() const {
    return local_port(impl_->order_listener);
}
std::uint16_t ExchangeServer::recovery_port() const {
    return local_port(impl_->recovery_listener);
}
const ServerStats& ExchangeServer::stats() const {
    return impl_->stats;
}
bool ExchangeServer::failed() const {
    return impl_->fail_flag.load(std::memory_order_acquire);
}

}  // namespace titan::net

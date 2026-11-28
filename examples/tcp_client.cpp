// Connects to a running titan_server, quotes both sides and prints what comes back.
//   tcp_client PORT [CLIENT_ID]
#include <cstdio>
#include <cstdlib>
#include <exception>

#include "titan/networking/client.hpp"

using namespace titan;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tcp_client PORT [CLIENT_ID]\n");
        return 2;
    }
    try {
        net::OrderClient client(static_cast<std::uint16_t>(std::strtoul(argv[1], nullptr, 10)));
        const ClientId id{argc > 2 ? static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10))
                                   : 0U};
        if (client.login(id) != net::LoginStatus::Ok) {
            std::fprintf(stderr, "login refused\n");
            return 1;
        }
        for (const Side side : {Side::Buy, Side::Sell}) {
            Command c;
            c.kind = CommandKind::New;
            c.token = side == Side::Buy ? 1 : 2;
            c.side = side;
            c.price = Price{side == Side::Buy ? 999'900 : 1'000'100};
            c.qty = 100;
            if (!client.send(c)) return 1;
        }
        while (const auto r = client.report(500)) {
            std::printf("seq %llu token %llu order %llu kind %u side %u %.4f x %u leaves %u reason %u\n",
                        static_cast<unsigned long long>(r->seq),
                        static_cast<unsigned long long>(r->token),
                        static_cast<unsigned long long>(raw(r->order)), raw(r->kind), raw(r->side),
                        r->price.v / 1e4, r->qty, r->leaves, raw(r->reason));
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}

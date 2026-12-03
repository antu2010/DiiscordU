// Byte-level tests for WebSocket framing and the handshake key (RFC 6455 section 1.3 and 5.7 examples).
#include "check.h"
#include "net/ws_frame.h"

#include <cstring>

using namespace net::ws;

static std::vector<uint8_t> bytes(std::initializer_list<int> v) {
    std::vector<uint8_t> out;
    for (int b : v) out.push_back((uint8_t)b);
    return out;
}

int main() {
    // RFC 6455 1.3: the accept key for this client key.
    CHECK_STR(acceptKey("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    // RFC 6455 5.7: a single-frame masked text message "Hello" with mask 37 fa 21 3d.
    {
        const uint8_t mask[4] = {0x37, 0xfa, 0x21, 0x3d};
        const auto f = encodeClientFrame(Text, (const uint8_t*)"Hello", 5, mask);
        CHECK(f == bytes({0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58}));
    }
    // Length encodings: 125 (1 byte), 126 and 65535 (2 bytes), 65536 (8 bytes).
    {
        const uint8_t mask[4] = {1, 2, 3, 4};
        std::vector<uint8_t> big(70000, 'x');
        CHECK_EQ(encodeClientFrame(Binary, big.data(), 125, mask).size(), (size_t)(2 + 4 + 125));
        CHECK_EQ(encodeClientFrame(Binary, big.data(), 126, mask).size(), (size_t)(4 + 4 + 126));
        CHECK_EQ(encodeClientFrame(Binary, big.data(), 65535, mask).size(), (size_t)(4 + 4 + 65535));
        const auto f = encodeClientFrame(Binary, big.data(), 65536, mask);
        CHECK_EQ(f.size(), (size_t)(10 + 4 + 65536));
        CHECK_EQ((int)f[1], 0x80 | 127);
        CHECK_EQ((int)f[7], 0x01); // 65536 = 0x0000000000010000, big-endian in bytes 2..9
        CHECK_EQ((int)f[8], 0x00);
        CHECK_EQ((int)f[9], 0x00);
    }
    // Server frames (unmasked): "Hello" in one frame, and fragmented ("Hel" + ping + "lo").
    {
        Parser p;
        Message m;
        const auto one = bytes({0x81, 0x05, 'H', 'e', 'l', 'l', 'o'});
        p.feed(one.data(), one.size());
        CHECK(p.next(m) == Parser::Status::Message);
        CHECK(m.op == Text && std::string(m.data.begin(), m.data.end()) == "Hello");
        CHECK(p.next(m) == Parser::Status::NeedMore);

        const auto frag1 = bytes({0x01, 0x03, 'H', 'e', 'l'});
        const auto ping = bytes({0x89, 0x01, 'p'});
        const auto frag2 = bytes({0x80, 0x02, 'l', 'o'});
        p.feed(frag1.data(), frag1.size());
        CHECK(p.next(m) == Parser::Status::NeedMore);
        p.feed(ping.data(), ping.size());
        CHECK(p.next(m) == Parser::Status::Message && m.op == Ping); // control frame between fragments
        p.feed(frag2.data(), frag2.size());
        CHECK(p.next(m) == Parser::Status::Message);
        CHECK(m.op == Text && std::string(m.data.begin(), m.data.end()) == "Hello");
    }
    // Byte-at-a-time delivery (TLS records split frames anywhere).
    {
        Parser p;
        Message m;
        std::vector<uint8_t> f = bytes({0x82, 0x7E, 0x01, 0x00});
        f.insert(f.end(), 256, 0x5A);
        int got = 0;
        for (uint8_t b : f) {
            p.feed(&b, 1);
            if (p.next(m) == Parser::Status::Message) got++;
        }
        CHECK_EQ(got, 1);
        CHECK(m.op == Binary && m.data.size() == 256 && m.data[255] == 0x5A);
    }
    // Close frames carry a code.
    {
        Parser p;
        Message m;
        const auto c = bytes({0x88, 0x02, 0x0F, 0xA4}); // 4004
        p.feed(c.data(), c.size());
        CHECK(p.next(m) == Parser::Status::Message && m.op == Close && m.closeCode() == 4004);
        Parser q;
        const auto none = bytes({0x88, 0x00});
        q.feed(none.data(), none.size());
        CHECK(q.next(m) == Parser::Status::Message && m.closeCode() == 1005);
    }
    // Protocol errors.
    {
        Message m;
        Parser a;
        const auto rsv = bytes({0xC1, 0x00});
        a.feed(rsv.data(), rsv.size());
        CHECK(a.next(m) == Parser::Status::Error);
        Parser b;
        const auto cont = bytes({0x80, 0x01, 'x'}); // continuation with nothing to continue
        b.feed(cont.data(), cont.size());
        CHECK(b.next(m) == Parser::Status::Error);
        Parser c;
        c.setMaxMessage(8);
        const auto big = bytes({0x81, 0x09, 1, 2, 3, 4, 5, 6, 7, 8, 9});
        c.feed(big.data(), big.size());
        CHECK(c.next(m) == Parser::Status::Error);
        Parser d;
        const auto ctrl = bytes({0x09, 0x00}); // fragmented control frame
        d.feed(ctrl.data(), ctrl.size());
        CHECK(d.next(m) == Parser::Status::Error);
    }
    // Close payload
    CHECK(closePayload(1000) == bytes({0x03, 0xE8}));
    return check::finish("test_ws_frame");
}

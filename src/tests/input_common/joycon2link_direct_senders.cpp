// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>

#include <boost/asio.hpp>
#include <catch2/catch_test_macros.hpp>

#include "common/joycon2link_optical.h"
#include "common/settings.h"
#include "input_common/drivers/joycon2link.h"
#include "input_common/input_engine.h"

namespace {

using namespace std::chrono_literals;
using boost::asio::ip::udp;
namespace Optical = Common::JoyCon2LinkOptical;

// Right-hand buttons in the J2LK report.
constexpr std::uint32_t BitY = 1u << 0;
constexpr std::uint32_t BitX = 1u << 1;
constexpr std::uint32_t BitA = 1u << 3;

// J2LK v1 controller report for one hand.
std::array<std::uint8_t, 52> Report(int side, bool connected, std::uint32_t buttons) {
    static std::uint64_t timestamp = 1000;
    std::array<std::uint8_t, 52> bytes{'J',
                                       '2',
                                       'L',
                                       'K',
                                       1,
                                       static_cast<std::uint8_t>(side),
                                       static_cast<std::uint8_t>(connected ? 1 : 0),
                                       0};
    timestamp += 5000;
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[8 + i] = static_cast<std::uint8_t>(timestamp >> (8 * i));
    }
    for (std::size_t i = 0; i < 4; ++i) {
        bytes[16 + i] = static_cast<std::uint8_t>(buttons >> (8 * i));
    }
    return bytes;
}

// J2LM v1 optical sample for one hand, on the surface.
std::array<std::uint8_t, 12> OpticalSample(int side, std::uint16_t x) {
    return {'J',
            '2',
            'L',
            'M',
            1,
            static_cast<std::uint8_t>(side),
            1,
            0,
            static_cast<std::uint8_t>(x),
            static_cast<std::uint8_t>(x >> 8),
            0,
            0};
}

// A Direct reader on a port the system picks, so the test never uses 26771.
struct Reader {
    Reader() {
        Settings::values.enable_joycon2link_direct.SetValue(true);
        engine = std::make_unique<InputCommon::JoyCon2Link>("joycon2link", 0);
    }
    ~Reader() {
        engine.reset();
        Settings::values.enable_joycon2link_direct.SetValue(saved_direct);
        Optical::Clear(0);
        Optical::Clear(1);
    }

    udp::endpoint Endpoint() const {
        return {boost::asio::ip::address_v4::loopback(), engine->GetListenPort()};
    }

    const bool saved_direct = Settings::values.enable_joycon2link_direct.GetValue();
    std::unique_ptr<InputCommon::JoyCon2Link> engine;
};

// A loopback sender standing in for the JoyCon2Link companion or for another local program.
class Sender {
public:
    Sender() : socket(io, udp::endpoint{boost::asio::ip::address_v4::loopback(), 0}) {}

    template <typename Packet>
    void Send(const udp::endpoint& to, const Packet& packet) {
        socket.send_to(boost::asio::buffer(packet), to);
    }

private:
    boost::asio::io_context io;
    udp::socket socket;
};

PadIdentifier Hand(int side) {
    const auto guid = side == 0 ? Common::UUID{"4a324c4b-0000-0000-0000-000000000001"}
                                : Common::UUID{"4a324c4b-0000-0000-0000-000000000002"};
    return {.guid = guid, .port = 0, .pad = static_cast<std::size_t>(side)};
}

bool Pressed(const Reader& reader, int side, Settings::NativeButton::Values button) {
    return reader.engine->GetButton(Hand(side), static_cast<int>(button));
}

// Waits until 'condition' holds, for at most two seconds.
template <typename Condition>
bool WaitFor(Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

std::size_t OpticalCount(std::size_t side) {
    std::scoped_lock lock{Optical::mutex};
    return Optical::samples[side].size();
}

// Sends 'packet' from 'from', then a marker report from the companion that flips Y on the right
// hand. Once Y has flipped, the reader has already handled the earlier packet: datagrams from one
// sender arrive in the order they were sent, and the reader handles them one at a time.
template <typename Packet>
void SendThenMarker(const Reader& reader, Sender& from, const Packet& packet, Sender& companion,
                    bool& marker_y) {
    const auto to = reader.Endpoint();
    from.Send(to, packet);
    marker_y = !marker_y;
    companion.Send(to, Report(1, true, BitA | (marker_y ? BitY : 0u)));
    REQUIRE(WaitFor([&] { return Pressed(reader, 1, Settings::NativeButton::Y) == marker_y; }));
}

} // namespace

TEST_CASE("JoyCon2Link Direct reader needs Direct on or the launch override",
          "[input_common][joycon2link]") {
    const bool saved = Settings::values.enable_joycon2link_direct.GetValue();
    Settings::values.enable_joycon2link_direct.SetValue(false);
    {
        InputCommon::JoyCon2Link engine{"joycon2link", 0};
        // The launch override also starts the reader, as in normal use.
        const char* enabled = std::getenv("LICHII_JOYCON2LINK");
        const bool overridden = enabled != nullptr && std::string_view{enabled} == "1";
        REQUIRE(InputCommon::JoyCon2LinkDirectListening() == overridden);
        REQUIRE((engine.GetListenPort() != 0) == overridden);
    }
    Settings::values.enable_joycon2link_direct.SetValue(saved);
}

TEST_CASE("JoyCon2Link Direct only hears the sender that connected a hand",
          "[input_common][joycon2link]") {
    Reader reader;
    REQUIRE(reader.engine->GetListenPort() != 0);
    REQUIRE(reader.engine->GetListenPort() != 26771);
    Sender companion;
    Sender other;
    bool marker_y = false;
    const auto to = reader.Endpoint();
    using Settings::NativeButton::A;
    using Settings::NativeButton::X;

    SECTION("A second sender cannot change a live hand") {
        companion.Send(to, Report(1, true, BitA));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, A); }));

        SendThenMarker(reader, other, Report(1, true, BitX), companion, marker_y);
        REQUIRE(Pressed(reader, 1, A));
        REQUIRE_FALSE(Pressed(reader, 1, X));
    }

    SECTION("Optical samples need the companion, a live hand and a request") {
        companion.Send(to, Report(1, true, BitA));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, A); }));

        // No guest holds a request for the right hand.
        SendThenMarker(reader, companion, OpticalSample(1, 5), companion, marker_y);
        REQUIRE(OpticalCount(1) == 0);

        // Another local sender, even while the right hand is requested.
        Optical::Request(1);
        SendThenMarker(reader, other, OpticalSample(1, 6), companion, marker_y);
        REQUIRE(OpticalCount(1) == 0);

        // The left hand is requested but has no live controller connection.
        Optical::Request(0);
        SendThenMarker(reader, companion, OpticalSample(0, 7), companion, marker_y);
        REQUIRE(OpticalCount(0) == 0);

        // The companion, a live hand and a request.
        Optical::Request(1);
        SendThenMarker(reader, companion, OpticalSample(1, 8), companion, marker_y);
        REQUIRE(OpticalCount(1) == 1);
    }

    SECTION("A new sender is accepted after the companion disconnects") {
        companion.Send(to, Report(1, true, BitA));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, A); }));
        companion.Send(to, Report(1, false, 0));
        REQUIRE(WaitFor([&] { return !Pressed(reader, 1, A); }));

        other.Send(to, Report(1, true, BitX));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, X); }));
    }

    SECTION("A new sender is accepted after the companion times out") {
        companion.Send(to, Report(1, true, BitA));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, A); }));

        // The companion stops sending, so the hand is released after 250 ms.
        REQUIRE(WaitFor([&] { return !Pressed(reader, 1, A); }));

        // A restarted JoyCon2Link sends from a new port.
        other.Send(to, Report(1, true, BitX));
        REQUIRE(WaitFor([&] { return Pressed(reader, 1, X); }));
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "common/settings.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_types.h"

namespace {

using Core::HID::EmulatedController;
using Core::HID::NpadIdType;
using Core::HID::NpadStyleIndex;
using Core::HID::NpadStyleTag;

NpadStyleTag DualAndLeft() {
    NpadStyleTag tag{};
    tag.joycon_dual.Assign(1);
    tag.joycon_left.Assign(1);
    return tag;
}

NpadStyleTag Style(NpadStyleIndex style) {
    NpadStyleTag tag{};
    switch (style) {
    case NpadStyleIndex::JoyconLeft:
        tag.joycon_left.Assign(1);
        break;
    case NpadStyleIndex::JoyconDual:
        tag.joycon_dual.Assign(1);
        break;
    default:
        break;
    }
    return tag;
}

// Player 1 as connected Dual Joy-Cons with Direct on, the setup a Join/Split rebinds.
struct DirectDualSetup {
    DirectDualSetup()
        : saved_player{Settings::values.players.GetValue()[0]},
          saved_direct{Settings::values.enable_joycon2link_direct.GetValue()} {
        auto& player = Settings::values.players.GetValue()[0];
        player.connected = true;
        player.controller_type = Settings::ControllerType::DualJoyconDetached;
        Settings::values.enable_joycon2link_direct.SetValue(true);
    }
    ~DirectDualSetup() {
        Settings::values.players.GetValue()[0] = saved_player;
        Settings::values.enable_joycon2link_direct.SetValue(saved_direct);
    }

    Settings::PlayerInput saved_player;
    bool saved_direct;
};

} // namespace

TEST_CASE("A deferred JoyCon2Link Direct reconnect uses the latest guest style update",
          "[hid][emulated_controller][joycon2link]") {
    DirectDualSetup setup;
    EmulatedController controller(NpadIdType::Player1);
    controller.ReloadFromSettings();
    controller.SetSupportedNpadStyleTag(Style(NpadStyleIndex::JoyconDual));
    REQUIRE(controller.IsConnected());
    REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconDual);

    // A Split rebinds P1 as a left Joy-Con but has not committed the new style yet, so the
    // original style is still Dual Joy-Cons. Reconnects stay blocked until the rebind ends.
    controller.Disconnect();
    controller.SetSupportedNpadStyleTag(DualAndLeft());
    controller.SetNpadStyleIndex(NpadStyleIndex::JoyconLeft);
    controller.Connect();
    REQUIRE(controller.IsConnected());
    controller.SetInputReconnectBlocked(true);

    // While blocked, the guest allows Dual Joy-Cons and the left Joy-Con. The controller would go
    // back to its original style, but that reconnect is skipped until the rebind ends.
    controller.SetSupportedNpadStyleTag(DualAndLeft());
    REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconLeft);

    SECTION("A newer guest update is kept by the replay") {
        // Newer decision: only the left Joy-Con is allowed, so the original style is not.
        controller.SetSupportedNpadStyleTag(Style(NpadStyleIndex::JoyconLeft));
        controller.SetInputReconnectBlocked(false);
        REQUIRE(controller.IsConnected());
        REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconLeft);
    }

    SECTION("The skipped reconnect runs on the replay when no newer update arrives") {
        controller.SetInputReconnectBlocked(false);
        REQUIRE(controller.IsConnected());
        REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconDual);
    }

    SECTION("Without Direct, a style update while blocked reconnects as before") {
        Settings::values.enable_joycon2link_direct.SetValue(false);
        controller.SetSupportedNpadStyleTag(DualAndLeft());
        REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconDual);
        controller.SetInputReconnectBlocked(false);
        REQUIRE(controller.IsConnected());
        REQUIRE(controller.GetNpadStyleIndex() == NpadStyleIndex::JoyconDual);
    }
}

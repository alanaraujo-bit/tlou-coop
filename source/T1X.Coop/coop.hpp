#pragma once
#include <cstdint>

// Co-op mod runtime: local control channel (UDP) and injected gamepad input.
namespace Coop
{
    // Starts the control server thread and installs the XInput hook. Safe to call once.
    void Init();

    // Gamepad state the mod injects into the game's XInput polling.
    struct PadState
    {
        uint16_t buttons;   // XINPUT_GAMEPAD_* bit mask
        uint8_t lt, rt;
        int16_t lx, ly, rx, ry;
    };
}

#pragma once

#include <windows.h>
#include <xinput.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// The native game consumes a single XInput stream and caches its packet number.
class GamepadInput {
public:
    using ReadPad = DWORD (WINAPI*)(DWORD, XINPUT_STATE*);

    void setVr(const XINPUT_GAMEPAD& state, bool active) {
        vr = state;
        vrActive = active;
    }

    DWORD read(DWORD index, XINPUT_STATE* result, ReadPad readPad, ULONGLONG now) {
        if (index != 0) return ERROR_DEVICE_NOT_CONNECTED;
        if (!result) return ERROR_BAD_ARGUMENTS;
        const bool discover = now >= nextDiscovery;
        if (discover) nextDiscovery = now + 500;
        for (DWORD i = 0; i < pads.size(); ++i) {
            auto& pad = pads[i];
            if (pad.connected || discover) pad.connected = readPad(i, &pad.state) == ERROR_SUCCESS;
        }
        if (selected == XUSER_MAX_COUNT || !pads[selected].connected ||
            !hasInput(pads[selected].state.Gamepad)) {
            // Keep a working pad during play. An idle replacement lets the
            // returning pad (or another intentional input) take over.
            DWORD available = selected != XUSER_MAX_COUNT && pads[selected].connected ? selected : XUSER_MAX_COUNT;
            for (DWORD i = 0; i < pads.size(); ++i) {
                if (!pads[i].connected) continue;
                if (available == XUSER_MAX_COUNT) available = i;
                if (hasInput(pads[i].state.Gamepad)) {
                    available = i;
                    break;
                }
            }
            selected = available;
        }
        XINPUT_GAMEPAD next{};
        if (selected != XUSER_MAX_COUNT) next = pads[selected].state.Gamepad;
        if (vrActive) {
            next.wButtons |= vr.wButtons;
            if (vr.bLeftTrigger > next.bLeftTrigger) next.bLeftTrigger = vr.bLeftTrigger;
            if (vr.bRightTrigger > next.bRightTrigger) next.bRightTrigger = vr.bRightTrigger;
            mergeStick(next.sThumbLX, next.sThumbLY, vr.sThumbLX, vr.sThumbLY);
            mergeStick(next.sThumbRX, next.sThumbRY, vr.sThumbRX, vr.sThumbRY);
        }
        const bool connected = selected != XUSER_MAX_COUNT || vrActive;
        if (connected != online || (connected && std::memcmp(&next, &combined.Gamepad, sizeof(next)) != 0)) {
            ++combined.dwPacketNumber;
            if (!combined.dwPacketNumber) ++combined.dwPacketNumber;
        }
        online = connected;
        combined.Gamepad = next;
        *result = combined;
        return online ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
    }

    bool recenterPressed() const {
        const WORD physical = selected == XUSER_MAX_COUNT ? 0 : pads[selected].state.Gamepad.wButtons;
        return ((physical | (vrActive ? vr.wButtons : 0)) & XINPUT_GAMEPAD_BACK) != 0;
    }

private:
    static bool hasInput(const XINPUT_GAMEPAD& pad) {
        return pad.wButtons || pad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ||
            pad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD || std::abs(int(pad.sThumbLX)) >= 9000 ||
            std::abs(int(pad.sThumbLY)) >= 9000 || std::abs(int(pad.sThumbRX)) >= 9000 ||
            std::abs(int(pad.sThumbRY)) >= 9000;
    }

    static void mergeStick(SHORT& x, SHORT& y, SHORT otherX, SHORT otherY) {
        const auto strength = [](SHORT a, SHORT b) { return int64_t(a)*a + int64_t(b)*b; };
        if (strength(otherX, otherY) > strength(x, y)) {
            x = otherX;
            y = otherY;
        }
    }

    struct Pad { XINPUT_STATE state{}; bool connected = false; };
    std::array<Pad, XUSER_MAX_COUNT> pads{};
    XINPUT_GAMEPAD vr{};
    XINPUT_STATE combined{};
    ULONGLONG nextDiscovery = 0;
    DWORD selected = XUSER_MAX_COUNT;
    bool online = false;
    bool vrActive = false;
};

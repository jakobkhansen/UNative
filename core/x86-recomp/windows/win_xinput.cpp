// win_xinput.cpp -- XInput: the host's game controller as an Xbox controller.
//
// The host sends a pad's whole state when it changes (rt_input_pad); the
// program polls it. A pad the host has not reported is not connected, as on
// a PC with no controller plugged in. Every XInput DLL a program may import
// (xinput1_1 to 1_4, 9_1_0) answers the same, by name and by ordinal. From
// XInput's documentation (xinput.h).

#include "win.h"

namespace {

constexpr uint32_t kPads = 4;
constexpr uint32_t ERROR_DEVICE_NOT_CONNECTED = 1167, ERROR_BAD_ARGUMENTS = 160, ERROR_EMPTY = 4306;

struct Pad {
    bool connected = false;
    RtPad state{};
    uint32_t packet = 0;   // changes whenever the state does
};
Pad g_pads[kPads];
std::mutex g_pads_lock;

/* XINPUT_GAMEPAD: wButtons, bLeftTrigger, bRightTrigger, sThumbLX, LY, RX, RY. */
void put_gamepad(uint32_t p, const RtPad& s) {
    ST16(p, s.buttons);
    ST8(p + 2, s.lt);
    ST8(p + 3, s.rt);
    ST16(p + 4, (uint16_t)s.lx);
    ST16(p + 6, (uint16_t)s.ly);
    ST16(p + 8, (uint16_t)s.rx);
    ST16(p + 10, (uint16_t)s.ry);
}

/* XINPUT_STATE: dwPacketNumber, then the gamepad. */
uint32_t get_state(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads || !a[1]) return ERROR_BAD_ARGUMENTS;
    std::lock_guard<std::mutex> l(g_pads_lock);
    const Pad& p = g_pads[a[0]];
    if (!p.connected) return ERROR_DEVICE_NOT_CONNECTED;
    ST32(a[1], p.packet);
    put_gamepad(a[1] + 4, p.state);
    return 0;
}

/* XINPUT_VIBRATION: the motors' speeds. Not felt yet; accepted. */
uint32_t set_state(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads) return ERROR_BAD_ARGUMENTS;
    std::lock_guard<std::mutex> l(g_pads_lock);
    return g_pads[a[0]].connected ? 0 : ERROR_DEVICE_NOT_CONNECTED;
}

/* XINPUT_CAPABILITIES: Type, SubType, Flags, the gamepad's controls (an
 * Xbox 360 controller's: every button, 8-bit triggers, 10-bit sticks), its
 * two vibration motors. */
uint32_t get_capabilities(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads || !a[2]) return ERROR_BAD_ARGUMENTS;
    std::lock_guard<std::mutex> l(g_pads_lock);
    if (!g_pads[a[0]].connected) return ERROR_DEVICE_NOT_CONNECTED;
    uint32_t p = a[2];
    ST8(p, 1);        // XINPUT_DEVTYPE_GAMEPAD
    ST8(p + 1, 1);    // XINPUT_DEVSUBTYPE_GAMEPAD
    ST16(p + 2, 0);
    put_gamepad(p + 4, RtPad{0xF3FF, 0xFF, 0xFF, -64, -64, -64, -64});
    ST16(p + 16, 0xFFFF);
    ST16(p + 18, 0xFFFF);
    return 0;
}

uint32_t enable(Ctx*, const uint32_t*) { return 0; }

/* XINPUT_BATTERY_INFORMATION: a wired controller. */
uint32_t get_battery(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads || !a[2]) return ERROR_BAD_ARGUMENTS;
    ST8(a[2], 1);       // BATTERY_TYPE_WIRED
    ST8(a[2] + 1, 3);   // BATTERY_LEVEL_FULL
    std::lock_guard<std::mutex> l(g_pads_lock);
    return g_pads[a[0]].connected ? 0 : ERROR_DEVICE_NOT_CONNECTED;
}

/* Keystrokes (the buttons as text-entry events): none queued. */
uint32_t get_keystroke(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads && a[0] != 0xFF) return ERROR_BAD_ARGUMENTS;
    return ERROR_EMPTY;
}

/* The pad's audio devices: none. */
uint32_t get_dsound_guids(Ctx*, const uint32_t* a) {
    if (a[0] >= kPads) return ERROR_BAD_ARGUMENTS;
    for (int i = 1; i <= 2; i++) if (a[i]) memset(G2H(a[i]), 0, 16);
    std::lock_guard<std::mutex> l(g_pads_lock);
    return g_pads[a[0]].connected ? 0 : ERROR_DEVICE_NOT_CONNECTED;
}

#define XI_NAME(dll, name, n, fn) \
    WinApi xi_##dll##_##name(#dll ".dll!" #name, &win_adapter<n, fn, true, false>, &win_adapter<n, fn, true, true>);
#define XI_ORD(dll, ord, n, fn) \
    WinApi xo_##dll##_##ord(#dll ".dll!#" #ord, &win_adapter<n, fn, true, false>, &win_adapter<n, fn, true, true>);
#define XI_DLL(dll)                                                     \
    XI_NAME(dll, XInputGetState, 2, get_state)                          \
    XI_NAME(dll, XInputSetState, 2, set_state)                          \
    XI_NAME(dll, XInputGetCapabilities, 3, get_capabilities)            \
    XI_NAME(dll, XInputEnable, 1, enable)                               \
    XI_NAME(dll, XInputGetDSoundAudioDeviceGuids, 3, get_dsound_guids)  \
    XI_NAME(dll, XInputGetBatteryInformation, 3, get_battery)           \
    XI_NAME(dll, XInputGetKeystroke, 3, get_keystroke)
// The ordinals of xinput1_3 and 1_4; 100 is XInputGetStateEx, the guide
// button too (never pressed here).
#define XI_ORDS(dll)                     \
    XI_ORD(dll, 2, 2, get_state)         \
    XI_ORD(dll, 3, 2, set_state)         \
    XI_ORD(dll, 4, 3, get_capabilities)  \
    XI_ORD(dll, 5, 1, enable)            \
    XI_ORD(dll, 6, 3, get_dsound_guids)  \
    XI_ORD(dll, 7, 3, get_battery)       \
    XI_ORD(dll, 8, 3, get_keystroke)     \
    XI_ORD(dll, 100, 2, get_state)

XI_DLL(xinput1_1)
XI_DLL(xinput1_2)
XI_DLL(xinput1_3)
XI_DLL(xinput1_4)
XI_DLL(xinput9_1_0)
XI_ORDS(xinput1_3)
XI_ORDS(xinput1_4)

} // namespace

void rt_input_pad(int index, const RtPad* state, bool connected) {
    if (index < 0 || (uint32_t)index >= kPads) return;
    std::lock_guard<std::mutex> l(g_pads_lock);
    Pad& p = g_pads[index];
    if (connected != p.connected) rt_log("windows: XInput: controller %d %s", index, connected ? "connected" : "gone");
    p.connected = connected;
    p.state = connected && state ? *state : RtPad{};
    p.packet++;
}

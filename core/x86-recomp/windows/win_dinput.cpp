// win_dinput.cpp -- DirectInput 8: the system mouse and keyboard every PC
// has (a program does not expect DirectInput8Create to fail), and no game
// controllers (a controller comes through XInput). The devices report no
// input yet: nothing pressed, nothing moved, no events.
//
// From DirectInput's documentation (dinput.h). The A and W interfaces are
// the same but for the strings in the structures they fill.

#include "win.h"

namespace {

enum : uint32_t {
    DI_OK = 0, DI_NOEFFECT = 1, E_NOINTERFACE = 0x80004002u, DIERR_UNSUPPORTED = 0x80004001u,
    DIERR_DEVICENOTREG = 0x80040154u, DIERR_OBJECTNOTFOUND = 0x80070002u, DIERR_INVALIDPARAM = 0x80070057u,
};

const char kIUnknown[] = "{00000000-0000-0000-C000-000000000046}";
const char kDirectInput8A[] = "{BF798030-483A-4DA2-AA99-5D64ED369700}";
const char kDirectInput8W[] = "{BF798031-483A-4DA2-AA99-5D64ED369700}";
const char kDevice8A[] = "{54D41080-DC15-4833-A41B-748F73A38179}";
const char kDevice8W[] = "{54D41081-DC15-4833-A41B-748F73A38179}";
const char kSysMouse[] = "{6F1D2B60-D5A0-11CF-BFC7-444553540000}";
const char kSysKeyboard[] = "{6F1D2B61-D5A0-11CF-BFC7-444553540000}";

/* The objects' own words, after the vtable and the reference count. */
constexpr uint32_t kWide = 8;      // the W interface: its structures hold UTF-16 strings
constexpr uint32_t kKind = 12;     // a device: which one
constexpr uint32_t kBuffer = 16;   // a device: its DIPROP_BUFFERSIZE
enum : uint32_t { kMouse = 1, kKeyboard = 2 };

struct DeviceInfo { const char* guid; uint32_t type, axes, buttons, usage; const char* name; };
const DeviceInfo kMouseInfo = {kSysMouse, 0x0212, 3, 8, 2, "Mouse"};            // DI8DEVTYPE_MOUSE, TRADITIONAL
const DeviceInfo kKeyboardInfo = {kSysKeyboard, 0x0413, 0, 128, 6, "Keyboard"};  // DI8DEVTYPE_KEYBOARD, PCENH
const DeviceInfo& info(uint32_t kind) { return kind == kMouse ? kMouseInfo : kKeyboardInfo; }
uint32_t device_of(uint32_t guid) {
    return win_guid_is(guid, kSysMouse) ? kMouse : win_guid_is(guid, kSysKeyboard) ? kKeyboard : 0;
}

/* DIDEVICEINSTANCE: dwSize, guidInstance, guidProduct, dwDevType, tszInstanceName[260],
 * tszProductName[260], and but for the DirectX 3 form, guidFFDriver, wUsagePage, wUsage. */
uint32_t fill_instance(uint32_t p, uint32_t kind, bool wide) {
    const DeviceInfo& d = info(kind);
    uint32_t names = wide ? 520 : 260, size = LD32(p);
    if (size != 40 + 2 * names + 20 && size != 40 + 2 * names) return DIERR_INVALIDPARAM;
    memset(G2H(p + 4), 0, size - 4);
    win_guid_write(p + 4, d.guid);
    win_guid_write(p + 20, d.guid);
    ST32(p + 36, d.type);
    for (uint32_t at : {p + 40, p + 40 + names}) {
        if (wide) win_write16(at, 260, win_utf16(d.name));
        else win_write8(at, 260, d.name);
    }
    if (size > 40 + 2 * names) {
        ST16(p + 40 + 2 * names + 16, 1);   // HID usage page: generic desktop
        ST16(p + 40 + 2 * names + 18, (uint16_t)d.usage);
    }
    return DI_OK;
}

/* ── IDirectInputDevice8 ──────────────────────────────────────────────── */

uint32_t dev_query_interface(Ctx* c, const uint32_t* a) {
    if (win_guid_is(a[1], kIUnknown) || win_guid_is(a[1], kDevice8A) || win_guid_is(a[1], kDevice8W)) {
        ST32(a[2], a[0]);
        win_com_add_ref(c, a);
        return DI_OK;
    }
    if (a[2]) ST32(a[2], 0);
    return E_NOINTERFACE;
}
/* DIDEVCAPS (or its DirectX 3 form): dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs, ... */
uint32_t dev_caps(Ctx*, const uint32_t* a) {
    uint32_t p = a[1], size = LD32(p);
    if (size != 44 && size != 24) return DIERR_INVALIDPARAM;
    const DeviceInfo& d = info(LD32(a[0] + kKind));
    memset(G2H(p + 4), 0, size - 4);
    ST32(p + 4, 1);   // DIDC_ATTACHED
    ST32(p + 8, d.type);
    ST32(p + 12, d.axes);
    ST32(p + 16, d.buttons);
    return DI_OK;
}
/* DIPROP_BUFFERSIZE (MAKEDIPROP(1)) in a DIPROPDWORD: a 16-byte header, then the value. */
uint32_t dev_get_property(Ctx*, const uint32_t* a) {
    if (a[1] != 1) return DIERR_UNSUPPORTED;
    ST32(a[2] + 16, LD32(a[0] + kBuffer));
    return DI_OK;
}
uint32_t dev_set_property(Ctx*, const uint32_t* a) {
    if (a[1] == 1) ST32(a[0] + kBuffer, LD32(a[2] + 16));
    return DI_OK;
}
uint32_t dev_state(Ctx*, const uint32_t* a) {
    if (a[2]) memset(G2H(a[2]), 0, a[1]);
    return DI_OK;
}
uint32_t dev_data(Ctx*, const uint32_t* a) {
    if (a[3]) ST32(a[3], 0);
    return DI_OK;
}
uint32_t dev_info(Ctx*, const uint32_t* a) { return fill_instance(a[1], LD32(a[0] + kKind), LD32(a[0] + kWide) != 0); }
uint32_t dev_ok(Ctx*, const uint32_t*) { return DI_OK; }
uint32_t dev_unsupported(Ctx*, const uint32_t*) { return DIERR_UNSUPPORTED; }
uint32_t dev_no_object(Ctx*, const uint32_t*) { return DIERR_OBJECTNOTFOUND; }
uint32_t dev_no_effect(Ctx*, const uint32_t*) { return DIERR_DEVICENOTREG; }
uint32_t dev_poll(Ctx*, const uint32_t*) { return DI_NOEFFECT; }   // a mouse or a keyboard is not polled

uint32_t device_vtable() {
    static const WinMethod m[32] = {
        {&win_com_method<3, dev_query_interface>, "IDirectInputDevice8::QueryInterface"},
        {&win_com_method<1, win_com_add_ref>, "IDirectInputDevice8::AddRef"},
        {&win_com_method<1, win_com_release>, "IDirectInputDevice8::Release"},
        {&win_com_method<2, dev_caps>, "IDirectInputDevice8::GetCapabilities"},
        {&win_com_method<4, dev_ok>, "IDirectInputDevice8::EnumObjects"},
        {&win_com_method<3, dev_get_property>, "IDirectInputDevice8::GetProperty"},
        {&win_com_method<3, dev_set_property>, "IDirectInputDevice8::SetProperty"},
        {&win_com_method<1, dev_ok>, "IDirectInputDevice8::Acquire"},
        {&win_com_method<1, dev_ok>, "IDirectInputDevice8::Unacquire"},
        {&win_com_method<3, dev_state>, "IDirectInputDevice8::GetDeviceState"},
        {&win_com_method<5, dev_data>, "IDirectInputDevice8::GetDeviceData"},
        {&win_com_method<2, dev_ok>, "IDirectInputDevice8::SetDataFormat"},
        {&win_com_method<2, dev_ok>, "IDirectInputDevice8::SetEventNotification"},
        {&win_com_method<3, dev_ok>, "IDirectInputDevice8::SetCooperativeLevel"},
        {&win_com_method<4, dev_no_object>, "IDirectInputDevice8::GetObjectInfo"},
        {&win_com_method<2, dev_info>, "IDirectInputDevice8::GetDeviceInfo"},
        {&win_com_method<3, dev_ok>, "IDirectInputDevice8::RunControlPanel"},
        {&win_com_method<4, dev_ok>, "IDirectInputDevice8::Initialize"},
        {&win_com_method<5, dev_unsupported>, "IDirectInputDevice8::CreateEffect"},
        {&win_com_method<4, dev_ok>, "IDirectInputDevice8::EnumEffects"},
        {&win_com_method<3, dev_no_effect>, "IDirectInputDevice8::GetEffectInfo"},
        {&win_com_method<2, dev_unsupported>, "IDirectInputDevice8::GetForceFeedbackState"},
        {&win_com_method<2, dev_unsupported>, "IDirectInputDevice8::SendForceFeedbackCommand"},
        {&win_com_method<4, dev_ok>, "IDirectInputDevice8::EnumCreatedEffectObjects"},
        {&win_com_method<2, dev_unsupported>, "IDirectInputDevice8::Escape"},
        {&win_com_method<1, dev_poll>, "IDirectInputDevice8::Poll"},
        {&win_com_method<5, dev_ok>, "IDirectInputDevice8::SendDeviceData"},
        {&win_com_method<5, dev_unsupported>, "IDirectInputDevice8::EnumEffectsInFile"},
        {&win_com_method<5, dev_unsupported>, "IDirectInputDevice8::WriteEffectToFile"},
        {&win_com_method<4, dev_unsupported>, "IDirectInputDevice8::BuildActionMap"},
        {&win_com_method<4, dev_unsupported>, "IDirectInputDevice8::SetActionMap"},
        {&win_com_method<2, dev_unsupported>, "IDirectInputDevice8::GetImageInfo"},
    };
    static const uint32_t vt = win_com_vtable(m, 32);
    return vt;
}

/* ── IDirectInput8 ────────────────────────────────────────────────────── */

uint32_t di_query_interface(Ctx* c, const uint32_t* a) {
    if (win_guid_is(a[1], kIUnknown) || win_guid_is(a[1], kDirectInput8A) || win_guid_is(a[1], kDirectInput8W)) {
        ST32(a[2], a[0]);
        win_com_add_ref(c, a);
        return DI_OK;
    }
    if (a[2]) ST32(a[2], 0);
    return E_NOINTERFACE;
}
uint32_t di_create_device(Ctx*, const uint32_t* a) {
    uint32_t kind = device_of(a[1]);
    if (!kind) {
        if (a[2]) ST32(a[2], 0);
        return DIERR_DEVICENOTREG;
    }
    uint32_t dev = win_com_object(device_vtable(), 20);
    ST32(dev + kWide, LD32(a[0] + kWide));
    ST32(dev + kKind, kind);
    ST32(a[2], dev);
    return DI_OK;
}
/* The devices of a class (DI8DEVCLASS_ALL 0, POINTER 2, KEYBOARD 3) or a type
 * (DI8DEVTYPE_MOUSE 0x12, KEYBOARD 0x13), to a callback that returns
 * DIENUM_STOP (0) to end it. None of them has force feedback. */
uint32_t di_enum_devices(Ctx* c, const uint32_t* a) {
    bool wide = LD32(a[0] + kWide) != 0;
    if (a[4] & 0x100) return DI_OK;   // DIEDFL_FORCEFEEDBACK
    uint32_t inst = win_alloc(1100);
    for (uint32_t kind : {kMouse, kKeyboard}) {
        uint32_t type = info(kind).type & 0xFF, cls = kind == kMouse ? 2 : 3;
        if (a[1] != 0 && a[1] != cls && a[1] != type) continue;
        ST32(inst, wide ? 1100 : 580);
        fill_instance(inst, kind, wide);
        if (win_call2(c, a[2], inst, a[3]) == 0) break;
    }
    win_free(inst);
    return DI_OK;
}
uint32_t di_device_status(Ctx*, const uint32_t* a) { return device_of(a[1]) ? DI_OK : DIERR_DEVICENOTREG; }
uint32_t di_find_device(Ctx*, const uint32_t*) { return DIERR_DEVICENOTREG; }
uint32_t di_ok(Ctx*, const uint32_t*) { return DI_OK; }
uint32_t di_unsupported(Ctx*, const uint32_t*) { return DIERR_UNSUPPORTED; }

uint32_t di_vtable() {
    static const WinMethod m[11] = {
        {&win_com_method<3, di_query_interface>, "IDirectInput8::QueryInterface"},
        {&win_com_method<1, win_com_add_ref>, "IDirectInput8::AddRef"},
        {&win_com_method<1, win_com_release>, "IDirectInput8::Release"},
        {&win_com_method<4, di_create_device>, "IDirectInput8::CreateDevice"},
        {&win_com_method<5, di_enum_devices>, "IDirectInput8::EnumDevices"},
        {&win_com_method<2, di_device_status>, "IDirectInput8::GetDeviceStatus"},
        {&win_com_method<3, di_ok>, "IDirectInput8::RunControlPanel"},
        {&win_com_method<3, di_ok>, "IDirectInput8::Initialize"},
        {&win_com_method<4, di_find_device>, "IDirectInput8::FindDevice"},
        {&win_com_method<6, di_ok>, "IDirectInput8::EnumDevicesBySemantics"},
        {&win_com_method<5, di_unsupported>, "IDirectInput8::ConfigureDevices"},
    };
    static const uint32_t vt = win_com_vtable(m, 11);
    return vt;
}

} // namespace

WINAPI_(dinput8, DirectInput8Create, 5) {
    bool wide = win_guid_is(a[2], kDirectInput8W);
    if (!wide && !win_guid_is(a[2], kDirectInput8A)) {
        if (a[3]) ST32(a[3], 0);
        return E_NOINTERFACE;
    }
    uint32_t di = win_com_object(di_vtable(), 12);
    ST32(di + kWide, wide ? 1 : 0);
    ST32(a[3], di);
    rt_log("windows: DirectInput8Create: the system mouse and keyboard, no game controllers");
    return DI_OK;
}

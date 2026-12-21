// win_d3d9.cpp -- Direct3D 9: the IDirect3D9 object (one adapter, Shader
// Model 3) and the devices it creates.
//
// Its objects are COM objects the runtime makes (win.h).

#include "win.h"

#include <array>
#include <utility>

namespace {

enum : uint32_t {
    D3D_OK = 0, D3DERR_NOTAVAILABLE = 0x8876086Au, D3DERR_INVALIDCALL = 0x8876086Cu, E_NOINTERFACE = 0x80004002u,
    D3DFMT_UNKNOWN = 0, D3DFMT_R8G8B8 = 20, D3DFMT_A8R8G8B8 = 21, D3DFMT_X8R8G8B8 = 22, D3DFMT_R5G6B5 = 23,
};

int g_mode_w = 1280, g_mode_h = 720;

/* ── IDirect3DDevice9 ─────────────────────────────────────────────────── */

const char* const kDevice[119] = {
    "QueryInterface", "AddRef", "Release", "TestCooperativeLevel", "GetAvailableTextureMem", "EvictManagedResources",
    "GetDirect3D", "GetDeviceCaps", "GetDisplayMode", "GetCreationParameters", "SetCursorProperties", "SetCursorPosition",
    "ShowCursor", "CreateAdditionalSwapChain", "GetSwapChain", "GetNumberOfSwapChains", "Reset", "Present", "GetBackBuffer",
    "GetRasterStatus", "SetDialogBoxMode", "SetGammaRamp", "GetGammaRamp", "CreateTexture", "CreateVolumeTexture",
    "CreateCubeTexture", "CreateVertexBuffer", "CreateIndexBuffer", "CreateRenderTarget", "CreateDepthStencilSurface",
    "UpdateSurface", "UpdateTexture", "GetRenderTargetData", "GetFrontBufferData", "StretchRect", "ColorFill",
    "CreateOffscreenPlainSurface", "SetRenderTarget", "GetRenderTarget", "SetDepthStencilSurface", "GetDepthStencilSurface",
    "BeginScene", "EndScene", "Clear", "SetTransform", "GetTransform", "MultiplyTransform", "SetViewport", "GetViewport",
    "SetMaterial", "GetMaterial", "SetLight", "GetLight", "LightEnable", "GetLightEnable", "SetClipPlane", "GetClipPlane",
    "SetRenderState", "GetRenderState", "CreateStateBlock", "BeginStateBlock", "EndStateBlock", "SetClipStatus",
    "GetClipStatus", "GetTexture", "SetTexture", "GetTextureStageState", "SetTextureStageState", "GetSamplerState",
    "SetSamplerState", "ValidateDevice", "SetPaletteEntries", "GetPaletteEntries", "SetCurrentTexturePalette",
    "GetCurrentTexturePalette", "SetScissorRect", "GetScissorRect", "SetSoftwareVertexProcessing",
    "GetSoftwareVertexProcessing", "SetNPatchMode", "GetNPatchMode", "DrawPrimitive", "DrawIndexedPrimitive",
    "DrawPrimitiveUP", "DrawIndexedPrimitiveUP", "ProcessVertices", "CreateVertexDeclaration", "SetVertexDeclaration",
    "GetVertexDeclaration", "SetFVF", "GetFVF", "CreateVertexShader", "SetVertexShader", "GetVertexShader",
    "SetVertexShaderConstantF", "GetVertexShaderConstantF", "SetVertexShaderConstantI", "GetVertexShaderConstantI",
    "SetVertexShaderConstantB", "GetVertexShaderConstantB", "SetStreamSource", "GetStreamSource", "SetStreamSourceFreq",
    "GetStreamSourceFreq", "SetIndices", "GetIndices", "CreatePixelShader", "SetPixelShader", "GetPixelShader",
    "SetPixelShaderConstantF", "GetPixelShaderConstantF", "SetPixelShaderConstantI", "GetPixelShaderConstantI",
    "SetPixelShaderConstantB", "GetPixelShaderConstantB", "DrawRectPatch", "DrawTriPatch", "DeletePatch", "CreateQuery",
};

template <int K>
void device_not_yet(Ctx* c) {
    rt_fatal(c, "IDirect3DDevice9::%s: Direct3D rendering is not implemented yet", kDevice[K]);
}
template <size_t... K>
constexpr std::array<RecompFn, sizeof...(K)> device_stubs(std::index_sequence<K...>) { return {&device_not_yet<K>...}; }

uint32_t g_d3d9;   // the IDirect3D9 object, which GetDirect3D returns
uint32_t g_device_params;

uint32_t dev_query_interface(Ctx*, const uint32_t* a) { if (a[2]) ST32(a[2], 0); return E_NOINTERFACE; }
uint32_t dev_test_cooperative(Ctx*, const uint32_t*) { return D3D_OK; }
uint32_t dev_available_texture_mem(Ctx*, const uint32_t*) { return 1024u << 20; }
uint32_t dev_get_direct3d(Ctx*, const uint32_t* a) { ST32(a[1], g_d3d9); win_com_add_ref(nullptr, &g_d3d9); return D3D_OK; }
uint32_t fill_caps(uint32_t p);
uint32_t dev_get_caps(Ctx*, const uint32_t* a) { return fill_caps(a[1]); }
uint32_t dev_get_display_mode(Ctx*, const uint32_t* a) {
    ST32(a[2], (uint32_t)g_mode_w); ST32(a[2] + 4, (uint32_t)g_mode_h); ST32(a[2] + 8, 60); ST32(a[2] + 12, D3DFMT_X8R8G8B8);
    return D3D_OK;
}
uint32_t dev_get_creation_parameters(Ctx*, const uint32_t* a) {
    memcpy(G2H(a[1]), G2H(g_device_params), 16);
    return D3D_OK;
}

uint32_t device_vtable() {
    static uint32_t vt = 0;
    if (vt) return vt;
    static const auto stubs = device_stubs(std::make_index_sequence<119>());
    WinMethod m[119];
    for (int i = 0; i < 119; i++) m[i] = {stubs[i], kDevice[i]};
    m[0].fn = &win_com_method<3, dev_query_interface>;
    m[1].fn = &win_com_method<1, win_com_add_ref>;
    m[2].fn = &win_com_method<1, win_com_release>;
    m[3].fn = &win_com_method<1, dev_test_cooperative>;
    m[4].fn = &win_com_method<1, dev_available_texture_mem>;
    m[6].fn = &win_com_method<2, dev_get_direct3d>;
    m[7].fn = &win_com_method<2, dev_get_caps>;
    m[8].fn = &win_com_method<3, dev_get_display_mode>;
    m[9].fn = &win_com_method<2, dev_get_creation_parameters>;
    vt = win_com_vtable(m, 119);
    return vt;
}

/* ── IDirect3D9 ───────────────────────────────────────────────────────── */

uint32_t d3d_query_interface(Ctx*, const uint32_t* a) { if (a[2]) ST32(a[2], 0); return E_NOINTERFACE; }
uint32_t d3d_register_software_device(Ctx*, const uint32_t*) { return D3DERR_INVALIDCALL; }
uint32_t d3d_adapter_count(Ctx*, const uint32_t*) { return 1; }

uint32_t d3d_adapter_identifier(Ctx*, const uint32_t* a) {
    uint32_t p = a[3];
    if (a[1] != 0) return D3DERR_INVALIDCALL;
    memset(G2H(p), 0, 1100);
    win_write8(p, 512, "d3d9.dll");
    win_write8(p + 512, 512, "Direct3D 9 on the device's GPU");
    win_write8(p + 1024, 32, "\\\\.\\DISPLAY1");
    ST32(p + 1056, 0x00010000); ST32(p + 1060, 0x00090000);   // DriverVersion 9.0.1.0
    ST32(p + 1064, 0x10DE);   // VendorId: one whose drivers games know (NVIDIA)
    ST32(p + 1068, 0x11C0);   // DeviceId: a GeForce of the game's day
    ST32(p + 1076, 0xA1);
    for (int i = 0; i < 16; i++) ST8(p + 1080 + i, (uint8_t)(0x5A + i));   // DeviceIdentifier
    ST32(p + 1096, 1);        // WHQL
    return D3D_OK;
}

/* The modes the device offers: the screen's own size, and the common ones below it. */
std::vector<std::pair<int, int>> modes() {
    static const int common[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1366, 768},
                                    {1600, 900}, {1920, 1080}, {2560, 1440}};
    std::vector<std::pair<int, int>> m;
    for (auto& c : common) if (c[0] <= g_mode_w && c[1] <= g_mode_h) m.emplace_back(c[0], c[1]);
    if (m.empty() || m.back() != std::make_pair(g_mode_w, g_mode_h)) m.emplace_back(g_mode_w, g_mode_h);
    return m;
}
uint32_t d3d_mode_count(Ctx*, const uint32_t* a) {
    return a[2] == D3DFMT_X8R8G8B8 || a[2] == D3DFMT_A8R8G8B8 ? (uint32_t)modes().size() : 0;
}
uint32_t d3d_enum_modes(Ctx*, const uint32_t* a) {
    auto m = modes();
    if (a[3] >= m.size()) return D3DERR_INVALIDCALL;
    uint32_t p = a[4];
    ST32(p, (uint32_t)m[a[3]].first); ST32(p + 4, (uint32_t)m[a[3]].second); ST32(p + 8, 60); ST32(p + 12, a[2]);
    return D3D_OK;
}
uint32_t d3d_display_mode(Ctx*, const uint32_t* a) {
    uint32_t p = a[2];
    ST32(p, (uint32_t)g_mode_w); ST32(p + 4, (uint32_t)g_mode_h); ST32(p + 8, 60); ST32(p + 12, D3DFMT_X8R8G8B8);
    return D3D_OK;
}
uint32_t d3d_check_device_type(Ctx*, const uint32_t* a) { return a[2] == 1 ? D3D_OK : D3DERR_NOTAVAILABLE; }   // HAL only

/* What formats the device takes; refined with the renderer behind it. */
bool format_supported(uint32_t f) {
    switch (f) {
    case 20: case 21: case 22: case 23: case 24: case 25: case 26:   // R8G8B8 .. A4R4G4B4
    case 28: case 31: case 32: case 33: case 34: case 35: case 36:   // A8, A2B10G10R10, A8B8G8R8, X8B8G8R8, G16R16, A2R10G10B10, A16B16G16R16
    case 50: case 51: case 60: case 63:                              // L8, A8L8, V8U8, Q8W8V8U8
    case 70: case 71: case 75: case 77: case 80: case 81:            // D16_LOCKABLE, D32, D24S8, D24X8, D16, D32F_LOCKABLE
    case 111: case 112: case 113: case 114: case 115: case 116:      // R16F .. A32B32G32R32F
        return true;
    default:
        // FourCC formats: the DXT block compressions, and the depth textures games probe for.
        return f == 0x31545844 || f == 0x32545844 || f == 0x33545844 || f == 0x34545844 || f == 0x35545844   // DXT1-5
            || f == 0x5A544E49;                                                                                  // INTZ
    }
}
uint32_t d3d_check_device_format(Ctx*, const uint32_t* a) { return format_supported(a[6]) ? D3D_OK : D3DERR_NOTAVAILABLE; }
uint32_t d3d_check_multisample(Ctx*, const uint32_t* a) {
    if (a[6]) ST32(a[6], 1);
    return a[5] == 0 ? D3D_OK : D3DERR_NOTAVAILABLE;   // no multisampling yet
}
uint32_t d3d_check_depth_stencil(Ctx*, const uint32_t*) { return D3D_OK; }
uint32_t d3d_check_conversion(Ctx*, const uint32_t*) { return D3D_OK; }
uint32_t d3d_get_caps(Ctx*, const uint32_t* a) { return fill_caps(a[3]); }
uint32_t d3d_adapter_monitor(Ctx*, const uint32_t*) { return 0x00010001; }

uint32_t d3d_create_device(Ctx* c, const uint32_t* a) {
    uint32_t pp = a[5], out = a[6];
    uint32_t w = LD32(pp), h = LD32(pp + 4), fmt = LD32(pp + 8), count = LD32(pp + 12), windowed = LD32(pp + 32);
    if (!w || !h) {
        int ww, wh;
        if (!rt_window_size(&ww, &wh)) { ww = g_mode_w; wh = g_mode_h; }
        if (!w) { w = (uint32_t)ww; ST32(pp, w); }
        if (!h) { h = (uint32_t)wh; ST32(pp + 4, h); }
    }
    if (fmt == D3DFMT_UNKNOWN) { fmt = D3DFMT_X8R8G8B8; ST32(pp + 8, fmt); }
    if (!count) ST32(pp + 12, 1);
    rt_log("windows: CreateDevice %ux%u format %u, %s, behavior 0x%x, window 0x%x", w, h, fmt, windowed ? "windowed" : "full screen",
           a[4], a[3]);
    g_device_params = win_alloc(16);
    ST32(g_device_params, a[1]); ST32(g_device_params + 4, a[2]); ST32(g_device_params + 8, a[3]); ST32(g_device_params + 12, a[4]);
    uint32_t dev = win_com_object(device_vtable());
    ST32(out, dev);
    return D3D_OK;
}

uint32_t d3d_vtable() {
    static uint32_t vt = 0;
    if (vt) return vt;
    static const WinMethod m[17] = {
        {&win_com_method<3, d3d_query_interface>, "IDirect3D9::QueryInterface"},
        {&win_com_method<1, win_com_add_ref>, "IDirect3D9::AddRef"},
        {&win_com_method<1, win_com_release>, "IDirect3D9::Release"},
        {&win_com_method<2, d3d_register_software_device>, "IDirect3D9::RegisterSoftwareDevice"},
        {&win_com_method<1, d3d_adapter_count>, "IDirect3D9::GetAdapterCount"},
        {&win_com_method<4, d3d_adapter_identifier>, "IDirect3D9::GetAdapterIdentifier"},
        {&win_com_method<3, d3d_mode_count>, "IDirect3D9::GetAdapterModeCount"},
        {&win_com_method<5, d3d_enum_modes>, "IDirect3D9::EnumAdapterModes"},
        {&win_com_method<3, d3d_display_mode>, "IDirect3D9::GetAdapterDisplayMode"},
        {&win_com_method<6, d3d_check_device_type>, "IDirect3D9::CheckDeviceType"},
        {&win_com_method<7, d3d_check_device_format>, "IDirect3D9::CheckDeviceFormat"},
        {&win_com_method<7, d3d_check_multisample>, "IDirect3D9::CheckDeviceMultiSampleType"},
        {&win_com_method<6, d3d_check_depth_stencil>, "IDirect3D9::CheckDepthStencilMatch"},
        {&win_com_method<5, d3d_check_conversion>, "IDirect3D9::CheckDeviceFormatConversion"},
        {&win_com_method<4, d3d_get_caps>, "IDirect3D9::GetDeviceCaps"},
        {&win_com_method<2, d3d_adapter_monitor>, "IDirect3D9::GetAdapterMonitor"},
        {&win_com_method<7, d3d_create_device>, "IDirect3D9::CreateDevice"},
    };
    vt = win_com_vtable(m, 17);
    return vt;
}

/* D3DCAPS9 for a Shader Model 3 device of the game's day. */
uint32_t fill_caps(uint32_t p) {
    memset(G2H(p), 0, 304);
    auto u = [&](uint32_t off, uint32_t v) { ST32(p + off, v); };
    auto f = [&](uint32_t off, float v) { STF(p + off, v); };
    u(0, 1);                       // D3DDEVTYPE_HAL
    u(8, 0x00020000);              // Caps: D3DCAPS_READ_SCANLINE
    u(12, 0xE0020000);             // Caps2: FULLSCREENGAMMA, DYNAMICTEXTURES, CANAUTOGENMIPMAP, CANSHARERESOURCE
    u(16, 0x000003A0);             // Caps3: ALPHA_FULLSCREEN_FLIP_OR_DISCARD, LINEAR_TO_SRGB, COPY_TO_VIDMEM/SYSTEMMEM
    u(20, 0x8000000F);             // PresentationIntervals: IMMEDIATE, ONE..FOUR
    u(24, 0x00000001);             // CursorCaps
    u(28, 0x001BBEF0);             // DevCaps: HW T&L, pure device, draw-prim2, ...
    u(32, 0x000EF2F2);             // PrimitiveMiscCaps: blend-op, separate alpha blend, MRT independent bit depths...
    u(36, 0x07732191);             // RasterCaps: dither, z-test, fog, mip LOD bias, anisotropy, scissor, slope-scaled depth bias, depth bias
    u(40, 0xFF); u(44, 0x3FFF); u(48, 0x3FFF); u(52, 0xFF);
    u(56, 0x00084208);             // ShadeCaps
    u(60, 0x0001EC45);             // TextureCaps: perspective, alpha, projected, cube, volume, mipmaps of each
    u(64, 0x03030700); u(68, 0x03030300); u(72, 0x03030300);
    u(76, 0x3F); u(80, 0x3F); u(84, 0x1F);
    u(88, 8192); u(92, 8192); u(96, 2048); u(100, 8192); u(104, 8192); u(108, 16);
    f(112, 1e10f); f(116, -1e8f); f(120, -1e8f); f(124, 1e8f); f(128, 1e8f);
    u(136, 0x1FF); u(140, 0x00180008); u(144, 0x03FFFFFF);
    u(148, 8); u(152, 8);          // MaxTextureBlendStages, MaxSimultaneousTextures
    u(156, 0x17B); u(160, 8); u(164, 8); u(168, 4); u(172, 8);
    f(176, 256.0f);
    u(180, 0xFFFFFF); u(184, 0xFFFFFF); u(188, 16); u(192, 255);
    u(196, 0xFFFE0300);            // VertexShaderVersion 3.0
    u(200, 256);
    u(204, 0xFFFF0300);            // PixelShaderVersion 3.0
    f(208, 65504.0f);
    u(212, 0x51);                  // DevCaps2: stream offset, stretch-rect from textures, shared stream offsets
    u(224, 0); u(228, 0); u(232, 1);
    u(236, 0x30F);                 // DeclTypes
    u(240, 4);                     // NumSimultaneousRTs
    u(244, 0x03000300);
    u(248, 1); u(252, 24); u(256, 32); u(260, 4);              // VS20Caps
    u(264, 0x1F); u(268, 24); u(272, 32); u(276, 4); u(280, 512);   // PS20Caps
    u(284, 0x00000300);
    u(288, 0xFFFF); u(292, 0xFFFF); u(296, 32768); u(300, 32768);
    return D3D_OK;
}

} // namespace

WINAPI_(d3d9, Direct3DCreate9, 1) {
    int w, h;
    if (rt_window_size(&w, &h)) { g_mode_w = w; g_mode_h = h; }
    if (!g_d3d9) g_d3d9 = win_com_object(d3d_vtable());
    rt_log("windows: Direct3DCreate9(%u)", a[0]);
    return g_d3d9;
}
WINAPI_(d3d9, D3DPERF_BeginEvent, 2) { return 0; }
WINAPI_(d3d9, D3DPERF_EndEvent, 0) { return 0; }
WINAPI_(d3d9, D3DPERF_SetOptions, 1) { return 0; }
WINAPI_(d3d9, D3DPERF_SetMarker, 2) { return 0; }
WINAPI_(d3d9, D3DPERF_GetStatus, 0) { return 0; }

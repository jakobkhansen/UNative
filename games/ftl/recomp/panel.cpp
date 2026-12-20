// panel.cpp -- FTL's second screen.
//
// FTL is played paused as much as not, and a ship is run with small clicks on
// a crowded HUD. On a device with a second screen this moves the enemy's
// window there -- drawn by the game itself, live, and targeted by touching it
// -- and adds big buttons that do what the game's own hotkeys do: power a
// system up or down, power or arm a weapon or drone, pause. Out of combat the
// second screen shows the ship's state.
//
// Three of the game's functions are replaced (replace.txt):
//   CApp::OnLoop         taps from the second screen are acted on, through the
//                        calls the hotkeys make, before the frame's logic; the
//                        second screen's description is updated after it;
//   CombatControl::RenderTarget
//                        the enemy's window: while the second screen is up it
//                        is left out of the main frame...
//   CApp::OnRender       ...and drawn after it, onto the second screen, by the
//                        game's own RenderTarget, with the game's viewport and
//                        projection pointed at the window's rectangle.
// Offsets and addresses come from fields.h, which the lift writes from
// fields.txt and the user's own binary.

#include "rt.h"
#include "dualscreen.h"
#include "fields.h"

#include <stdlib.h>
#include <string.h>

#include <string>

namespace {

constexpr int W = 620, H = 540;   // the shape of the device's second screen

constexpr uint32_t kBg = 0xff0b0f14, kBox = 0xff18212b, kText = 0xffe6e9ec, kDim = 0xff8593a1,
                   kGood = 0xff46c45e, kBad = 0xffd9443f, kWarn = 0xffe8a33d, kBonus = 0xffe8d35c,
                   kEmpty = 0xff2b3744, kUp = 0xff2f6fd6, kDown = 0xff4a5563, kDark = 0xff101418,
                   kPowered = 0xff2c7a45, kShield = 0xff59b6ff, kClear = 0x00000000;

/* In combat: where the enemy's window goes on the panel, and what it shows of the game's screen. */
struct Rect { float x, y, w, h; };
constexpr Rect kEnemyView = {184, 0, 436, 540};

unsigned g_frame;            // frames rendered
bool g_bottom_live;          // the second screen is up: the enemy's window goes there
bool g_drawing_bottom;       // RenderTarget is being called for the second screen
uint64_t g_target;           // this frame's CombatControl, when it had a target to draw
unsigned g_target_frame;     // the last frame that had one
bool g_target_seen;          // since the second screen went up
Rect g_target_src;           // the game-screen rectangle shown on the second screen

/* ShipSystem::iSystemType */
const char* system_name(int type) {
    static const char* const names[] = {"Shields", "Engines", "Oxygen", "Weapons", "Drones", "Medbay",
                                        "Piloting", "Sensors", "Doors", "Teleporter", "Cloaking",
                                        "Artillery", "Battery", "Clone Bay", "Mind Ctrl", "Hacking"};
    return type >= 0 && type < (int)(sizeof names / sizeof *names) ? names[type] : "System";
}
/* Subsystems take no reactor power; weapons and drones are powered one by one. */
bool subsystem(int type) { return type == 6 || type == 7 || type == 8 || type == 12; }
bool armaments(int type) { return type == 3 || type == 4; }

int32_t i32(uint64_t a) { return (int32_t)LD32(a); }
bool b8(uint64_t a) { return LD8(a) != 0; }
float fraction(float v, float max) { return max <= 0 ? 0 : v <= 0 ? 0 : v >= max ? 1 : v / max; }
/* A std::string member (GCC's reference-counted string): its characters. */
const char* cstr(uint64_t a) {
    uint64_t p = LD64(a);
    return p ? (const char*)(uintptr_t)p : "";
}
/* Calls a member function that returns a std::string, and releases it as the
 * game's own callers do (the string's rep sits 24 bytes before its characters). */
std::string string_call(Ctx* c, uint64_t fn, uint64_t self) {
    uint64_t result = 0, alloc = 0;
    rt_guest_call2(c, fn, (uint64_t)(uintptr_t)&result, self);
    if (!result) return {};
    std::string s((const char*)(uintptr_t)result);
    rt_guest_call2(c, FN_String_Dispose, result - 24, (uint64_t)(uintptr_t)&alloc);
    return s;
}

/* A weapon or drone box: what the panel shows of it. */
struct Armament { int slot; std::string name; bool powered, armed; float charge; };

template <typename F>
void each_armament(Ctx* c, uint64_t boxes, bool weapons, F f) {
    uint64_t b = LD64(boxes), e = LD64(boxes + 8);
    for (int i = 0; b + 8 * (uint64_t)i < e && i < 8; i++) {
        uint64_t box = LD64(b + 8 * (uint64_t)i);
        if (!box || (rt_guest_call1(c, weapons ? FN_WeaponBox_Empty : FN_DroneBox_Empty, box) & 0xff)) continue;
        Armament a{i, string_call(c, weapons ? FN_WeaponBox_Name : FN_DroneBox_Name, box),
                   (rt_guest_call1(c, weapons ? FN_WeaponBox_Powered : FN_DroneBox_Powered, box) & 0xff) != 0,
                   false, 0};
        if (weapons) {
            a.armed = b8(box + FIELD_WeaponBox__armed);
            if (uint64_t w = LD64(box + FIELD_WeaponBox__pWeapon))
                a.charge = fraction(LDF(w + FIELD_ProjectileFactory__cooldown_first),
                                    LDF(w + FIELD_ProjectileFactory__cooldown_second));
        }
        f(a);
    }
}

bool starts(const char* s, const char* prefix, int* n) {
    size_t len = strlen(prefix);
    if (strncmp(s, prefix, len) != 0) return false;
    *n = atoi(s + len);
    return true;
}

void act(Ctx* c, uint64_t gui, const char* id) {
    int n;
    uint64_t weapons = gui + FIELD_CommandGui__combatControl_weapControl;
    uint64_t drones = gui + FIELD_CommandGui__combatControl_droneControl;
    if (!strcmp(id, "pause")) {
        rt_guest_call3(c, FN_CommandGui_SetPaused, gui, b8(gui + FIELD_CommandGui__bPaused) ? 0 : 1, 0);
    } else if (starts(id, "up:", &n) || starts(id, "down:", &n)) {
        uint64_t box = rt_guest_call2(c, FN_SystemControl_GetSystemBox, gui + FIELD_CommandGui__sysControl, (uint64_t)n);
        // true: the box's MouseClick (power up); false: its MouseRightClick (power down).
        if (box) rt_guest_call2(c, FN_SystemBox_ForceMouseClick, box, id[0] == 'u' ? 1 : 0);
    } else if (starts(id, "wpn:", &n)) {
        rt_guest_call2(c, FN_WeaponControl_SelectArmament, weapons, (uint64_t)n);   // power, or aim
    } else if (starts(id, "wpnoff:", &n)) {
        rt_guest_call2(c, FN_WeaponControl_DeselectArmament, weapons, (uint64_t)n);
    } else if (starts(id, "drn:", &n)) {
        rt_guest_call2(c, FN_DroneControl_SelectArmament, drones, (uint64_t)n);
    } else if (starts(id, "drnoff:", &n)) {
        rt_guest_call2(c, FN_DroneControl_DeselectArmament, drones, (uint64_t)n);
    }
}

/* ── the description ─────────────────────────────────────────────────────── */

void stat(DsPanel& p, int col, float y, const char* label, uint32_t color, const char* value) {
    float x = 6 + col * 152;
    p.rect(x, y, 148, 46, kBox);
    p.text(x + 10, y + 16, 11, kDim, 'l', "%s", label);
    p.text(x + 10, y + 38, 19, color, 'l', "%s", value);
}

/* Weapons and drones, one button each, in a column x..x+w from y; returns the y below them. */
float armament_rows(Ctx* c, DsPanel& p, uint64_t gui, float x, float w, float y, float bottom) {
    auto rows = [&](const char* title, uint64_t boxes, bool weapons) {
        bool header = false;
        each_armament(c, boxes, weapons, [&](const Armament& a) {
            if (y + 34 > bottom) return;
            if (!header) {
                p.text(x + 4, y + 10, 11, kDim, 'l', "%s", title);
                y += 14;
                header = true;
            }
            std::string n = std::to_string(a.slot);
            uint32_t bg = a.armed ? kWarn : a.powered ? kPowered : kDown;
            p.button(((weapons ? "wpn:" : "drn:") + n).c_str(), x, y + 2, w - 44, 30, bg, a.armed ? kDark : kText, 13,
                     "%.22s", a.name.c_str());
            if (weapons && a.powered) p.rect(x + 4, y + 27, (w - 52) * a.charge, 3, a.charge >= 1 ? kBonus : kShield);
            p.button(((weapons ? "wpnoff:" : "drnoff:") + n).c_str(), x + w - 40, y + 2, 40, 30, kDark, kDim, 11, "OFF");
            y += 34;
        });
        if (header) y += 6;
    };
    rows("WEAPONS", gui + FIELD_CommandGui__combatControl_weapControl_boxes, true);
    rows("DRONES", gui + FIELD_CommandGui__combatControl_droneControl_boxes, false);
    return y;
}

/* Systems with power bars and buttons, in a column x..x+w from y (compact: no bars). */
float system_rows(DsPanel& p, uint64_t ship, float x, float w, float y, float bottom, bool compact) {
    uint64_t sb = LD64(ship + FIELD_ShipManager__vSystemList), se = LD64(ship + FIELD_ShipManager__vSystemList + 8);
    float row = compact ? 34 : 38;
    for (uint64_t it = sb; it < se && it < sb + 8 * 32 && y + row <= bottom; it += 8) {
        uint64_t s = LD64(it);
        if (!s) continue;
        int type = i32(s + FIELD_ShipSystem__iSystemType);
        if (subsystem(type) || (compact && armaments(type))) continue;
        int powered = i32(s + FIELD_ShipSystem__powerState_first), level = i32(s + FIELD_ShipSystem__powerState_second);
        int damage = i32(s + FIELD_ShipSystem__healthState_second) - i32(s + FIELD_ShipSystem__healthState_first);
        int bonus = i32(s + FIELD_ShipSystem__iBonusPower) + i32(s + FIELD_ShipSystem__iBatteryPower);
        const char* trouble = i32(s + FIELD_ShipSystem__iHackEffect) > 0 ? "HACKED"
                              : b8(s + FIELD_ShipSystem__bOnFire)       ? "FIRE"
                              : b8(s + FIELD_ShipSystem__bBreached)     ? "BREACH" : nullptr;
        uint32_t name = damage > 0 || trouble ? kBad : kText;
        if (compact) {
            p.text(x + 4, y + 15, 13, name, 'l', "%s", system_name(type));
            p.text(x + 4, y + 29, 11, kDim, 'l', "%d/%d%s%s", powered, level - damage, trouble ? " " : "", trouble ? trouble : "");
        } else {
            p.text(x + 4, y + 21, 16, name, 'l', "%s", system_name(type));
            if (trouble) p.text(x + 4, y + 34, 10, kBad, 'l', "%s", trouble);
            for (int i = 0; i < level && i < 8; i++) {
                uint32_t col = i < powered ? kGood : i < powered + bonus ? kBonus : i >= level - damage ? kBad : kEmpty;
                p.rect(x + 106 + i * 13, y + 7, 10, 24, col);
            }
        }
        if (!armaments(type)) {
            std::string id = std::to_string(type);
            float bw = compact ? 40 : 46;
            p.button(("down:" + id).c_str(), x + w - 2 * bw - 6, y + 3, bw, row - 6, kDown, kText, 22, "-");
            p.button(("up:" + id).c_str(), x + w - bw, y + 3, bw, row - 6, kUp, kText, 22, "+");
        }
        y += row;
    }
    return y;
}

void header(Ctx* c, DsPanel& p, uint64_t gui, uint64_t ship, float x, float w) {
    int hull = i32(ship + FIELD_ShipManager__ship_hullIntegrity_first);
    int hullMax = i32(ship + FIELD_ShipManager__ship_hullIntegrity_second);
    bool paused = (rt_guest_call1(c, FN_CommandGui_IsPaused, gui) & 0xff) != 0;
    float bar = w - 132 - 92;
    p.text(x + 4, 36, 14, kDim, 'l', "HULL");
    p.rect(x + 48, 17, bar, 24, kEmpty);
    p.rect(x + 48, 17, bar * fraction((float)hull, (float)hullMax), 24, hull * 3 <= hullMax ? kBad : kGood);
    p.text(x + 56 + bar, 37, 18, kText, 'l', "%d/%d", hull, hullMax);
    p.button("pause", x + w - 128, 8, 128, 42, paused ? kGood : kWarn, kDark, 18, paused ? "RESUME" : "PAUSE");
}

/* Out of combat: the whole ship. */
void describe_ship(Ctx* c, uint64_t gui, uint64_t ship) {
    DsPanel p(W, H, kBg);
    char v[32];
    header(c, p, gui, ship, 6, W - 12);

    snprintf(v, sizeof v, "%d", i32(ship + FIELD_ShipManager__fuel_count));
    stat(p, 0, 60, "FUEL", kText, v);
    snprintf(v, sizeof v, "%d", (int32_t)rt_guest_call1(c, FN_ShipManager_GetMissileCount, ship));
    stat(p, 1, 60, "MISSILES", kText, v);
    snprintf(v, sizeof v, "%d", (int32_t)rt_guest_call1(c, FN_ShipManager_GetDroneCount, ship));
    stat(p, 2, 60, "DRONE PARTS", kText, v);
    snprintf(v, sizeof v, "%d", i32(ship + FIELD_ShipManager__currentScrap));
    stat(p, 3, 60, "SCRAP", kBonus, v);
    uint64_t shields = LD64(ship + FIELD_ShipManager__shieldSystem);
    if (shields) snprintf(v, sizeof v, "%d/%d", i32(shields + FIELD_Shields__shields_power_first),
                          i32(shields + FIELD_Shields__shields_power_second));
    else snprintf(v, sizeof v, "-");
    stat(p, 0, 110, "SHIELDS", kShield, v);
    snprintf(v, sizeof v, "%d%%", (int32_t)rt_guest_call1(c, FN_ShipManager_GetNetDodgeFactor, ship));
    stat(p, 1, 110, "EVASION", kText, v);
    int oxygen = (int32_t)rt_guest_call1(c, FN_ShipManager_GetOxygenPercentage, ship);
    snprintf(v, sizeof v, "%d%%", oxygen);
    stat(p, 2, 110, "OXYGEN", oxygen < 25 ? kBad : kText, v);
    // PowerManager::GetAvailablePower's pair: what is free, and the reactor.
    uint64_t power = rt_guest_call1(c, FN_ShipManager_GetAvailablePower, ship);
    snprintf(v, sizeof v, "%d/%d", (int32_t)(power & 0xffffffffu), (int32_t)(power >> 32));
    stat(p, 3, 110, "REACTOR FREE", kGood, v);

    // Left: systems, then subsystems. Right: weapons, drones, crew.
    p.text(10, 176, 11, kDim, 'l', "SYSTEMS");
    float y = system_rows(p, ship, 6, 316, 180, H, false);
    uint64_t sb = LD64(ship + FIELD_ShipManager__vSystemList), se = LD64(ship + FIELD_ShipManager__vSystemList + 8);
    int k = 0;
    for (uint64_t it = sb; it < se && it < sb + 8 * 32; it += 8) {
        uint64_t s = LD64(it);
        if (!s || !subsystem(i32(s + FIELD_ShipSystem__iSystemType))) continue;
        int type = i32(s + FIELD_ShipSystem__iSystemType), level = i32(s + FIELD_ShipSystem__powerState_second);
        int damage = i32(s + FIELD_ShipSystem__healthState_second) - i32(s + FIELD_ShipSystem__healthState_first);
        float x = 6 + (k % 2) * 162, yy = y + 4 + (k / 2) * 26;
        if (yy + 22 > H) break;
        p.rect(x, yy, 156, 22, kBox);
        if (damage > 0) p.text(x + 8, yy + 16, 13, kBad, 'l', "%s %d/%d", system_name(type), level - damage, level);
        else p.text(x + 8, yy + 16, 13, kText, 'l', "%s %d", system_name(type), level);
        k++;
    }

    y = armament_rows(c, p, gui, 334, 280, 166, H);
    if (y + 34 <= H) {
        p.text(338, y + 10, 11, kDim, 'l', "CREW");
        y += 14;
    }
    uint64_t cb = LD64(ship + FIELD_ShipManager__vCrewList), ce = LD64(ship + FIELD_ShipManager__vCrewList + 8);
    int shipId = i32(ship + FIELD_ShipManager__iShipId);
    for (uint64_t it = cb; it < ce && it < cb + 8 * 64 && y + 20 <= H; it += 8) {
        uint64_t m = LD64(it);
        if (!m || b8(m + FIELD_CrewMember__bDead) || i32(m + FIELD_CrewMember__iShipId) != shipId) continue;
        float hp = LDF(m + FIELD_CrewMember__health_first), hpMax = LDF(m + FIELD_CrewMember__health_second);
        p.text(338, y + 15, 14, kText, 'l', "%.16s", cstr(m + FIELD_CrewMember__blueprint_crewName_data));
        p.rect(494, y + 6, 120, 10, kEmpty);
        p.rect(494, y + 6, 120 * fraction(hp, hpMax), 10, hp * 3 <= hpMax ? kBad : kGood);
        y += 20;
    }
    p.publish();
}

/* In combat: the enemy's window (drawn by the game underneath), with touches
 * on it going to the game; controls in a column beside it. */
void describe_combat(Ctx* c, uint64_t gui, uint64_t ship) {
    DsPanel p(W, H, kClear);
    const Rect& e = kEnemyView;
    const Rect& s = g_target_src;
    p.pointer(e.x, e.y, e.w, e.h, s.x, s.y, s.w, s.h);
    float x = 4, w = e.x - 8;
    p.rect(0, 0, e.x, H, kBg);
    bool paused = (rt_guest_call1(c, FN_CommandGui_IsPaused, gui) & 0xff) != 0;
    p.button("pause", x, 6, w, 40, paused ? kGood : kWarn, kDark, 17, paused ? "RESUME" : "PAUSE");
    float y = armament_rows(c, p, gui, x, w, 52, H);
    p.text(x + 4, y + 10, 11, kDim, 'l', "SYSTEMS");
    system_rows(p, ship, x, w, y + 14, H, true);
    p.publish();
}

void describe_idle() {
    DsPanel p(W, H, kBg);
    p.text(W / 2, H / 2 - 12, 44, kText, 'c', "FTL");
    p.text(W / 2, H / 2 + 28, 16, kDim, 'c', "Your ship's systems appear here during a run.");
    p.publish();
}

/* ── the enemy's window, drawn by the game on the second screen ──────────── */

/* The enemy's window on the game's screen (CombatControl::RenderTarget draws
 * its box at position + boxPosition), widened to the shape it is shown in. */
Rect target_source(Ctx* c, uint64_t cc) {
    float x = (float)(i32(cc + FIELD_CombatControl__position_x) + i32(cc + FIELD_CombatControl__boxPosition_x));
    float y = (float)(i32(cc + FIELD_CombatControl__position_y) + i32(cc + FIELD_CombatControl__boxPosition_y));
    uint64_t size = rt_guest_call1(c, FN_CombatControl_GetHostileBoxSize, cc);   // Point: x low, y high
    Rect r = {x - 10, y - 10, (float)(int32_t)(size & 0xffffffffu) + 20, (float)(int32_t)(size >> 32) + 20};
    float aspect = kEnemyView.w / kEnemyView.h;
    if (r.w / r.h < aspect) { float w = r.h * aspect; r.x -= (w - r.w) / 2; r.w = w; }
    else { float h = r.w / aspect; r.y -= (h - r.h) / 2; r.h = h; }
    return r;
}

void draw_target_below(Ctx* c, uint64_t cc) {
    Rect src = target_source(c, cc);
    static bool logged;
    if (!logged) {
        logged = true;
        rt_log("ftl: the enemy's window, %.0f,%.0f %.0fx%.0f of the game's screen, goes to the second screen",
               src.x, src.y, src.w, src.h);
    }
    g_target_src = src;
    g_target_seen = true;
    int w, h;
    if (!ds_render_begin(&w, &h)) return;
    DsFit fit = ds_fit(W, H, w, h);
    const Rect& e = kEnemyView;
    int vx = (int)(fit.x + e.x * fit.scale), vy = (int)(fit.y + e.y * fit.scale);
    int vw = (int)(e.w * fit.scale), vh = (int)(e.h * fit.scale);
    uint64_t none[4] = {0, 0, 0, 0};
    rt_guest_call(c, FN_CSurface_SetScissor, 4, none);   // no clipping
    // The viewport over the enemy's place on the panel; GL counts rows from the bottom.
    uint64_t vp[4] = {(uint64_t)vx, (uint64_t)(h - (vy + vh)), (uint64_t)vw, (uint64_t)vh};
    rt_guest_call(c, FN_CSurface_SetViewPort, 4, vp);
    // GL_OrthoProjection(left, right, bottom, top, near, far), as CApp::OnRender calls it.
    float ortho[6] = {src.x, src.x + src.w, src.y + src.h, src.y, -50, 50};
    for (int i = 0; i < 6; i++) {
        memset(&c->xmm[i], 0, sizeof c->xmm[i]);
        c->xmm[i].f32[0] = ortho[i];
    }
    rt_guest_call0(c, FN_CSurface_OrthoProjection);
    rt_guest_call0(c, FN_CSurface_LoadIdentity);
    g_drawing_bottom = true;
    rt_guest_call1(c, FN_CombatControl_RenderTarget, cc);
    g_drawing_bottom = false;
    ds_render_end();
}

} // namespace

REPLACEMENT(ftl_app_loop, "_ZN4CApp6OnLoopEv") {
    static RecompFn original = rt_original("_ZN4CApp6OnLoopEv");
    static unsigned frame;
    uint64_t app = A0;
    uint64_t gui = LD64(app + FIELD_CApp__gui);
    bool menu = b8(app + FIELD_CApp__menu_bOpen);
    uint64_t ship = gui && !menu ? LD64(gui + FIELD_CommandGui__shipStatus_ship) : 0;
    char id[64];
    while (ds_next_tap(id, sizeof id))
        if (ship) act(c, gui, id);

    c->rdi = app;
    original(c);

    // A few times a second is enough for the description; the game's frame is not.
    if (!ds_wanted() || frame++ % 4) return;
    gui = LD64(app + FIELD_CApp__gui);
    menu = b8(app + FIELD_CApp__menu_bOpen);
    ship = gui && !menu ? LD64(gui + FIELD_CommandGui__shipStatus_ship) : 0;
    if (!ship) describe_idle();
    else if (g_target_seen && g_frame - g_target_frame < 8) describe_combat(c, gui, ship);
    else describe_ship(c, gui, ship);
}

REPLACEMENT(ftl_app_render, "_ZN4CApp8OnRenderEv") {
    static RecompFn original = rt_original("_ZN4CApp8OnRenderEv");
    g_bottom_live = ds_wanted() && ds_render_available();
    g_target = 0;
    g_frame++;
    original(c);   // the frame; RenderTarget leaves the enemy's window for below
    if (g_target) draw_target_below(c, g_target);
}

REPLACEMENT(ftl_render_target, "_ZN13CombatControl12RenderTargetEv") {
    static RecompFn original = rt_original("_ZN13CombatControl12RenderTargetEv");
    if (g_drawing_bottom || !g_bottom_live) {
        original(c);
        return;
    }
    g_target = A0;
    g_target_frame = g_frame;
    c->rsp += 8;   // return, having drawn nothing on the main screen
}

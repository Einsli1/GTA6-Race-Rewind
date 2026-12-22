// Race Rewind - a VISE native plugin for GTA VI 1.0.2.1 (Xbox Series build on VODKA).
//
// While a race is active, hold Y on an Xbox controller to rewind the race:
// the race field is frozen in slow motion, the player's vehicle and every
// opponent vehicle are moved back through a short rolling recording, then A
// resumes from that point. B cancels back to where the rewind started.
//
// The race is recognised from the game's own race entry points:
//   - MISC::_SET_GLOBAL_RACE_MODE (0x04A8FAA0) / VEHICLE::SET_ENABLE_VEHICLE_SLIPSTREAMING
//     (0x04A8F420): true marks the start of a race, false marks its end.
//   - VEHICLE::_SET_RUBBER_BANDING_PARAMS (0x04A910E0) with the race block
//     (the block's invariant fields are checked, as in Honest Races) gives the
//     opponent vehicle handles.
//
// Race builds 1.0.2.1: every hooked location is byte-checked, so a different
// build simply leaves the plugin disabled instead of patching the wrong code.

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <share.h>
#include <string>
#include <string_view>

namespace {

using namespace vise;
using namespace vise::game;

constexpr char kPluginName[] = "race-rewind";
constexpr char kPluginVersion[] = "1.0.0";
constexpr char kPluginAuthor[] = "Race Rewind";
constexpr wchar_t kIniSection[] = L"race_rewind";
constexpr uint32_t kBuildTimestamp = 0x6AF783D4u; // game_scarlett_master.exe 1.0.2.1

// ---- Hook sites (RVAs from the title image base) --------------------------------------------

constexpr uint64_t kRaceModeRva = 0x04A8FAA0u;
constexpr uint8_t kRaceModeStart[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79,
                                      0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x2B, 0x48};

constexpr uint64_t kSlipstreamRva = 0x04A8F420u;
constexpr uint8_t kSlipstreamStart[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x79,
                                        0x10, 0x00, 0x48, 0x89, 0xCE, 0x78, 0x2B, 0x48};

constexpr uint64_t kRubberRva = 0x04A910E0u;
constexpr uint8_t kRubberStart[] = {0x56, 0x57, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00,
                                    0x00, 0x83, 0x79, 0x10, 0x00, 0x48, 0x89, 0xCE};

// Engine functions that disable every game control action for a short time.
constexpr uint64_t kPlayerControlsRva = 0x00A335F0u;
constexpr uint8_t kPlayerControlsStart[] = {0x48, 0x83, 0xEC, 0x28, 0x89, 0xCA, 0x48, 0x8B,
                                            0x0D, 0x3B, 0x38, 0x12, 0x0A};
constexpr uint64_t kDisableAllControlsRva = 0x02233910u;
constexpr uint8_t kDisableAllControlsStart[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x83,
                                                0xB9, 0x1C, 0x38, 0x00, 0x00, 0x00};
constexpr uint64_t kControlSourcesRva = 0x0A9B3F54u;

// Engine time-scale setter used only for shutdown cleanup (native MISC::SET_TIME_SCALE is
// used during normal play).
constexpr uint64_t kTimeScaleEngineRva = 0x03E957B0u;
constexpr uint8_t kTimeScaleEngineStart[] = {0x48, 0x83, 0xEC, 0x18, 0xC5, 0xF8, 0x29, 0x34,
                                             0x24, 0x80, 0x3D, 0xB8, 0x2A, 0xA6, 0x05, 0x00};

// Script clock natives used to roll the race timer back with the vehicles. Both handlers write a
// sign-extended 32-bit millisecond value into the native call's 64-bit result cell.
constexpr uint64_t kGameTimerRva = 0x03E85810u;
constexpr uint8_t kGameTimerStart[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x48,
                                       0x89, 0xCE, 0x78, 0x14, 0xE8, 0xCD, 0xD6, 0x76, 0xFC, 0x48};
constexpr uint64_t kGameTimerUnscaledRva = 0x03E857D0u;
constexpr uint8_t kGameTimerUnscaledStart[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x10, 0x00, 0x48,
                                                0x89, 0xCE, 0x78, 0x14, 0xE8, 0xED, 0xB0, 0x1E, 0xFC, 0x48};

// The 96-byte race rubber-banding block func_114EB0 builds. These fields are the same in every
// race mode it emits. (The same native is used by non-race chases with their own blocks.)
bool is_race_block(const uint8_t *p) noexcept
{
    if (!p)
        return false;
    const auto f = [p](size_t off) {
        float v;
        std::memcpy(&v, p + off, sizeof v);
        return v;
    };
    const auto eq = [](float a, float b) { return std::isfinite(a) && std::fabs(a - b) < 1e-6f; };
    return eq(f(0x04), -20.0f) && eq(f(0x08), 25.0f) && eq(f(0x50), 0.5f) && eq(f(0x54), 0.8f) &&
           eq(f(0x58), 1.2f) && eq(f(0x5C), 12.0f);
}

struct NativeCtx {
    uint64_t *args;
    uint64_t *result;
    int32_t arg_count;
    int32_t reserved;
};
using NativeHandler = void(void *);

// ---- Configuration -------------------------------------------------------------------------

struct Config {
    bool enabled = true;
    bool test_mode = false;          // for development: allow rewind outside a race
    bool require_confirm = true;     // false = releasing Y resumes instead of waiting for A
    bool rewind_opponents = true;
    bool rewind_race_timer = true;
    bool disable_vehicle_damage = true;
    bool freeze_world = true;
    bool disable_controls = true;
    bool hud = true;
    bool log = true;
    bool restore_angular_velocity = true;
    float max_seconds = 12.0f;
    float rewind_speed = 2.0f;       // seconds of recording rewound per real second
    float start_delay_ms = 150.0f;
    float min_rewind_seconds = 0.35f;
    float capture_hz = 20.0f;
    WORD rewind_button = 0x8000;     // XInput Y
    WORD resume_button = 0x1000;     // XInput A
    WORD cancel_button = 0x2000;     // XInput B
    bool keyboard_fallback = true;
    int key_rewind = VK_BACK;
    int key_resume = VK_RETURN;
    int key_cancel = VK_ESCAPE;
};

Config g_cfg;
std::wstring g_ini_path;
std::wstring g_log_path;
std::wstring g_test_y_path;
std::wstring g_test_a_path;
std::wstring g_test_b_path;
FILE *g_log_file = nullptr;
std::mutex g_log_mutex;
Host g_host{nullptr};
vise_handle_t g_tick_handle{};
vise_handle_t g_hud_handle{};
vise_handle_t g_race_mode_hook{};
vise_handle_t g_slipstream_hook{};
vise_handle_t g_rubber_hook{};
vise_handle_t g_game_timer_hook{};
vise_handle_t g_game_timer_unscaled_hook{};
NativeHandler *g_orig_race_mode = nullptr;
NativeHandler *g_orig_slipstream = nullptr;
NativeHandler *g_orig_rubber = nullptr;
NativeHandler *g_orig_game_timer = nullptr;
NativeHandler *g_orig_game_timer_unscaled = nullptr;
bool g_have_race_mode_hook = false;
bool g_have_slipstream_hook = false;
bool g_have_rubber_hook = false;
bool g_have_game_timer_hook = false;
bool g_have_game_timer_unscaled_hook = false;
bool g_native_ready = false;
bool g_direct_controls_ok = false;
bool g_time_scale_engine_ok = false;
uint64_t g_game_base = 0;
uint64_t g_game_size = 0;
uint32_t g_control_sources = 0xFFFFFFFFu;
std::atomic<bool> g_race_mode_flag{false};
std::atomic<bool> g_slipstream_flag{false};
std::atomic<bool> g_race_active{false};
std::atomic<uint32_t> g_race_generation{0};
std::atomic<bool> g_game_frozen{false};
std::atomic<int64_t> g_scaled_time_offset_ms{0};
std::atomic<int64_t> g_unscaled_time_offset_ms{0};
std::atomic<bool> g_scaled_clock_override{false};
std::atomic<int64_t> g_scaled_clock_display_ms{0};
int64_t g_scaled_time_base_ms = 0;
int64_t g_unscaled_time_base_ms = 0;
uint32_t g_freeze_raw_scaled = 0;
bool g_scaled_clock_frozen = false;
thread_local bool g_timer_bypass = false;
bool g_race_timer_reset_pending = false;
double g_race_end_reset_ms = 0.0;

// ---- Logging -------------------------------------------------------------------------------

void file_log(const char *line) noexcept
{
    try {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (!g_log_file)
            return;
        std::fputs(line, g_log_file);
        std::fputc('\n', g_log_file);
        std::fflush(g_log_file);
    } catch (...) {
    }
}

void log_line(vise_log_level_t level, const char *fmt, ...) noexcept
{
    if (!g_cfg.log)
        return;
    char buf[768];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    file_log(buf);
    if (g_host)
        g_host.log(level, std::string_view(buf));
}

// ---- Direct engine helpers -----------------------------------------------------------------

void *call_player_controls() noexcept
{
    if (!g_direct_controls_ok || !g_game_base)
        return nullptr;
    using Fn = void *(*)(uint32_t);
    const auto fn = reinterpret_cast<Fn>(g_game_base + kPlayerControlsRva);
    return fn(0);
}

void block_player_controls(uint32_t ms) noexcept
{
    if (!g_cfg.disable_controls || !g_direct_controls_ok)
        return;
    void *controls = call_player_controls();
    if (!controls)
        return;
    using Fn = void (*)(void *, uint32_t, uint32_t);
    const auto fn = reinterpret_cast<Fn>(g_game_base + kDisableAllControlsRva);
    fn(controls, ms, g_control_sources);
}

void force_game_time_scale_engine(float value) noexcept
{
    if (!g_time_scale_engine_ok || !g_game_base)
        return;
    using Fn = void (*)(float);
    const auto fn = reinterpret_cast<Fn>(g_game_base + kTimeScaleEngineRva);
    fn(value);
}

// ---- Input ---------------------------------------------------------------------------------

struct XInputGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct XInputState {
    DWORD dwPacketNumber;
    XInputGamepad Gamepad;
};
using XInputGetStateFn = DWORD(WINAPI *)(DWORD, XInputState *);
XInputGetStateFn g_xinput_get_state = nullptr;
DWORD g_pad_index = 0;

void load_xinput() noexcept
{
    HMODULE module = GetModuleHandleW(L"xinput1_4.dll");
    if (!module)
        module = LoadLibraryW(L"xinput1_4.dll");
    if (module)
        g_xinput_get_state = reinterpret_cast<XInputGetStateFn>(
            GetProcAddress(module, "XInputGetState"));
}

struct Buttons {
    bool y = false;
    bool a = false;
    bool b = false;
};

bool file_exists(const std::wstring &path) noexcept
{
    if (path.empty())
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES;
}

Buttons poll_buttons() noexcept
{
    Buttons buttons;
    // Development-only virtual buttons: creating these files holds the matching button. Used by
    // the author's background test harness; they have no effect unless test_mode is on.
    if (g_cfg.test_mode) {
        buttons.y = file_exists(g_test_y_path);
        buttons.a = file_exists(g_test_a_path);
        buttons.b = file_exists(g_test_b_path);
    }
    if (g_xinput_get_state) {
        XInputState state{};
        bool got = false;
        for (DWORD i = 0; i < 4; ++i) {
            const DWORD idx = (g_pad_index + i) % 4;
            if (g_xinput_get_state(idx, &state) == 0) {
                g_pad_index = idx;
                got = true;
                break;
            }
        }
        if (got) {
            const WORD b = state.Gamepad.wButtons;
            buttons.y = buttons.y || (g_cfg.rewind_button && (b & g_cfg.rewind_button));
            buttons.a = buttons.a || (g_cfg.resume_button && (b & g_cfg.resume_button));
            buttons.b = buttons.b || (g_cfg.cancel_button && (b & g_cfg.cancel_button));
        }
    }
    if (g_cfg.keyboard_fallback) {
        buttons.y = buttons.y || ((GetAsyncKeyState(g_cfg.key_rewind) & 0x8000) != 0);
        buttons.a = buttons.a || ((GetAsyncKeyState(g_cfg.key_resume) & 0x8000) != 0);
        buttons.b = buttons.b || ((GetAsyncKeyState(g_cfg.key_cancel) & 0x8000) != 0);
    }
    return buttons;
}

bool game_is_foreground() noexcept
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// ---- Recorded vehicle snapshots ------------------------------------------------------------

constexpr int kMaxVehicles = 40;   // player plus up to 39 opponents
constexpr int kMaxSnapshots = 900; // enough for the documented 30 s at 30 Hz maximum

struct VehicleSnap {
    NativeHandle handle{};
    Vec3 pos{};
    Vec3 rot{};
    Vec3 vel{};
    Vec3 ang_vel{};
    float engine_health = 1.0f;
    float body_health = 1.0f;
};

struct Snapshot {
    double time_ms = 0.0;
    int count = 0;
    VehicleSnap vehicles[kMaxVehicles]{};
};

Snapshot g_ring[kMaxSnapshots];
uint32_t g_next_slot = 0;
uint32_t g_snap_count = 0;
NativeHandle g_recorded_player{};
double g_last_capture_ms = 0.0;
double g_rewind_target_ms = 0.0;
double g_rewind_begin_ms = 0.0;
double g_rewind_oldest_ms = 0.0;
double g_freeze_start_ms = 0.0;
bool g_frozen = false;
bool g_rewind_confirmed = false;
bool g_rewind_paused = false;
bool g_wait_y_release = false;
bool g_prev_y = false;
bool g_prev_a = false;
bool g_prev_b = false;
bool g_prev_test_active = false;
bool g_prev_race_active = false;
bool g_hud_registered = false;
uint32_t g_seen_race_generation = 0;
double g_last_rewind_tick_ms = 0.0;
double g_last_ready_log_ms = -10000.0;
int g_last_opponent_count = -1;
double g_last_opponent_log_ms = -10000.0;
int g_opponent_count = 0;
int g_opponent_next = 0;
NativeHandle g_opponents[kMaxVehicles]{};
std::mutex g_opponent_mutex;

struct DamageProtectedVehicle {
    NativeHandle handle{};
    bool can_be_damaged_before = true;
    bool tyres_can_burst_before = true;
    bool wheels_can_break_before = true;
};
DamageProtectedVehicle g_damage_protected[kMaxVehicles]{};
int g_damage_protected_count = 0;
double g_last_damage_protect_ms = -1.0e9;

LARGE_INTEGER g_qpc_freq{};
double now_ms() noexcept
{
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(g_qpc_freq.QuadPart);
}

uint32_t ring_index(uint32_t back) noexcept
{
    return (g_next_slot + kMaxSnapshots - 1u - (back % kMaxSnapshots)) % kMaxSnapshots;
}
Snapshot &newest_snapshot() noexcept { return g_ring[ring_index(0)]; }
Snapshot &snapshot_back(uint32_t back) noexcept { return g_ring[ring_index(back)]; }

Snapshot &append_snapshot(double t) noexcept
{
    Snapshot &s = g_ring[g_next_slot];
    g_next_slot = (g_next_slot + 1u) % kMaxSnapshots;
    if (g_snap_count < kMaxSnapshots)
        ++g_snap_count;
    s.time_ms = t;
    s.count = 0;
    return s;
}

void clear_buffer() noexcept
{
    g_snap_count = 0;
    g_next_slot = 0;
    g_last_capture_ms = 0.0;
    g_recorded_player = {};
}

void trim_old_snapshots() noexcept
{
    const double max_ms = static_cast<double>(g_cfg.max_seconds) * 1000.0;
    while (g_snap_count > 1u && newest_snapshot().time_ms - snapshot_back(g_snap_count - 1u).time_ms > max_ms)
        --g_snap_count;
}

NativeHandle current_player_vehicle() noexcept
{
    if (!g_native_ready)
        return {};
    const NativeInvoker inv(g_host);
    const Player player = Player::local(inv);
    const Vehicle veh = player.current_vehicle(false);
    if (!veh.valid() || !veh.exists())
        return {};
    return veh.handle();
}

bool finite_vec(const Vec3 &v) noexcept
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool read_vehicle_snapshot(const NativeInvoker &inv, NativeHandle handle, VehicleSnap &out,
                           bool player) noexcept
{
    if (!handle.valid())
        return false;
    Entity e(inv, handle);
    if (!e.exists())
        return false;
    out.handle = handle;
    out.pos = e.coords(true);
    out.rot = e.rotation_rad(2);
    out.vel = e.get_velocity(-1);
    out.ang_vel = {};
    if (g_cfg.restore_angular_velocity) {
        const auto av = inv.try_call<Vec3>(vise::natives::ENTITY::GET_ENTITY_ROTATION_VELOCITY, handle);
        if (av)
            out.ang_vel = *av;
    }
    if (!finite_vec(out.pos) || !finite_vec(out.rot) || !finite_vec(out.vel) ||
        !finite_vec(out.ang_vel))
        return false;
    out.engine_health = inv.call<float>(vise::natives::VEHICLE::GET_VEHICLE_ENGINE_HEALTH, handle);
    out.body_health = inv.call<float>(vise::natives::VEHICLE::GET_VEHICLE_BODY_HEALTH, handle);
    if (!std::isfinite(out.engine_health))
        out.engine_health = 1.0f;
    if (!std::isfinite(out.body_health))
        out.body_health = 1.0f;
    out.engine_health = std::clamp(out.engine_health, 0.0f, 1.0f);
    out.body_health = std::clamp(out.body_health, 0.0f, 1.0f);
    (void)player;
    return true;
}

void copy_opponents(NativeHandle *out, int &count)
{
    count = 0;
    std::lock_guard<std::mutex> lock(g_opponent_mutex);
    for (int i = 0; i < g_opponent_count && count < kMaxVehicles - 1; ++i)
        out[count++] = g_opponents[i];
}

bool capture_now(bool final_capture) noexcept
{
    if (!g_native_ready)
        return false;
    NativeHandle player_handle = current_player_vehicle();
    if (!player_handle.valid()) {
        if (!final_capture)
            clear_buffer();
        return false;
    }
    if (g_recorded_player.valid() && !(g_recorded_player == player_handle))
        clear_buffer();
    g_recorded_player = player_handle;

    NativeHandle opponents[kMaxVehicles]{};
    int opp_count = 0;
    if (g_cfg.rewind_opponents)
        copy_opponents(opponents, opp_count);

    const NativeInvoker inv(g_host);
    Snapshot &s = append_snapshot(now_ms());
    if (read_vehicle_snapshot(inv, player_handle, s.vehicles[s.count], true)) {
        ++s.count;
    } else {
        // Roll the slot back: a failed read must not leave an empty snapshot behind.
        g_next_slot = (g_next_slot + kMaxSnapshots - 1u) % kMaxSnapshots;
        if (g_snap_count > 0u)
            --g_snap_count;
        return false;
    }
    for (int i = 0; i < opp_count && s.count < kMaxVehicles; ++i) {
        if (!opponents[i].valid() || (opponents[i] == player_handle))
            continue;
        bool duplicate = false;
        for (int k = 0; k < s.count; ++k)
            if (s.vehicles[k].handle == opponents[i]) {
                duplicate = true;
                break;
            }
        if (duplicate)
            continue;
        if (read_vehicle_snapshot(inv, opponents[i], s.vehicles[s.count], false))
            ++s.count;
    }
    trim_old_snapshots();
    return true;
}

Vec3 lerp_vec(const Vec3 &a, const Vec3 &b, float t) noexcept
{
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

float lerp_angle(float a, float b, float t) noexcept
{
    constexpr float kAnglePi = 3.14159265358979323846f;
    constexpr float kAngleTwoPi = 6.28318530717958647692f;
    float d = std::fmod(b - a + kAnglePi, kAngleTwoPi);
    if (d < 0.0f)
        d += kAngleTwoPi;
    d -= kAnglePi;
    return a + d * t;
}

Vec3 lerp_ang(const Vec3 &a, const Vec3 &b, float t) noexcept
{
    return {lerp_angle(a.x, b.x, t), lerp_angle(a.y, b.y, t), lerp_angle(a.z, b.z, t)};
}

bool find_pair(double target_ms, const Snapshot *&a, const Snapshot *&b, float &alpha) noexcept
{
    if (g_snap_count == 0u)
        return false;
    a = &snapshot_back(g_snap_count - 1u);
    b = a;
    alpha = 0.0f;
    if (target_ms <= a->time_ms)
        return true;
    b = &newest_snapshot();
    if (target_ms >= b->time_ms) {
        a = b;
        return true;
    }
    for (uint32_t back = g_snap_count - 1u; back > 0u; --back) {
        const Snapshot &older = snapshot_back(back);
        const Snapshot &newer = snapshot_back(back - 1u);
        if (target_ms >= older.time_ms && target_ms <= newer.time_ms) {
            a = &older;
            b = &newer;
            const double span = newer.time_ms - older.time_ms;
            alpha = span > 1e-6 ? static_cast<float>((target_ms - older.time_ms) / span) : 0.0f;
            return true;
        }
    }
    return true;
}

const VehicleSnap *find_vehicle(const Snapshot &s, NativeHandle h) noexcept
{
    for (int i = 0; i < s.count; ++i)
        if (s.vehicles[i].handle == h)
            return &s.vehicles[i];
    return nullptr;
}

bool player_position_at(double target_ms, Vec3 &out) noexcept
{
    const Snapshot *a = nullptr;
    const Snapshot *b = nullptr;
    float alpha = 0.0f;
    if (!find_pair(target_ms, a, b, alpha))
        return false;
    const Snapshot &s = alpha < 0.5f ? *a : *b;
    const VehicleSnap *v = find_vehicle(s, g_recorded_player);
    if (!v)
        return false;
    out = v->pos;
    return finite_vec(out);
}

void apply_vehicle(const NativeInvoker &inv, NativeHandle h, const Vec3 &pos, const Vec3 &rot,
                   const Vec3 &vel, const Vec3 &ang_vel) noexcept
{
    if (!h.valid())
        return;
    Entity e(inv, h);
    if (!e.exists())
        return;
    // Keep the vehicle's tasks (opponent waypoint playback) and do not clear nearby area.
    e.set_coords_and_heading(pos, rot.z, false, true, 0.0f);
    e.set_rotation_rad(rot, 2, false);
    e.set_velocity(vel);
    if (g_cfg.restore_angular_velocity)
        (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_ANGULAR_VELOCITY, h, ang_vel);
}

void apply_at_time(double target_ms) noexcept
{
    const Snapshot *a = nullptr;
    const Snapshot *b = nullptr;
    float alpha = 0.0f;
    if (!find_pair(target_ms, a, b, alpha))
        return;
    if (a == b || alpha <= 0.0f) {
        for (int i = 0; i < a->count; ++i) {
            const VehicleSnap &v = a->vehicles[i];
            apply_vehicle(NativeInvoker(g_host), v.handle, v.pos, v.rot, v.vel, v.ang_vel);
        }
        return;
    }
    const NativeInvoker inv(g_host);
    for (int i = 0; i < a->count; ++i) {
        const VehicleSnap &va = a->vehicles[i];
        const VehicleSnap *vb = find_vehicle(*b, va.handle);
        if (!vb) {
            apply_vehicle(inv, va.handle, va.pos, va.rot, va.vel, va.ang_vel);
            continue;
        }
        apply_vehicle(inv, va.handle, lerp_vec(va.pos, vb->pos, alpha), lerp_ang(va.rot, vb->rot, alpha),
                      lerp_vec(va.vel, vb->vel, alpha), lerp_vec(va.ang_vel, vb->ang_vel, alpha));
    }
    for (int i = 0; i < b->count; ++i) {
        const VehicleSnap &vb = b->vehicles[i];
        if (find_vehicle(*a, vb.handle))
            continue;
        apply_vehicle(inv, vb.handle, vb.pos, vb.rot, vb.vel, vb.ang_vel);
    }
}

void restore_health_at_time(double target_ms) noexcept
{
    const Snapshot *a = nullptr;
    const Snapshot *b = nullptr;
    float alpha = 0.0f;
    if (!find_pair(target_ms, a, b, alpha))
        return;
    const Snapshot &s = (alpha < 0.5f) ? *a : *b;
    const NativeInvoker inv(g_host);
    for (int i = 0; i < s.count; ++i) {
        const VehicleSnap &v = s.vehicles[i];
        if (!v.handle.valid())
            continue;
        Entity e(inv, v.handle);
        if (!e.exists())
            continue;
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_ENGINE_HEALTH, v.handle, v.engine_health);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_BODY_HEALTH, v.handle, v.body_health);
    }
}

// Remove recordings after resume_ms and shift the remaining ones so the newest one is now.
void truncate_and_rebase(double resume_ms, double shift_ms) noexcept
{
    while (g_snap_count > 0u && newest_snapshot().time_ms > resume_ms + 0.5) {
        // The newest entry is at g_next_slot - 1; removing it must move the write cursor back.
        g_next_slot = (g_next_slot + kMaxSnapshots - 1u) % kMaxSnapshots;
        --g_snap_count;
    }
    if (g_snap_count == 0u)
        return;
    for (uint32_t back = 0; back < g_snap_count; ++back)
        snapshot_back(back).time_ms += shift_ms;
    g_last_capture_ms = now_ms();
}

enum HudFlags : int { kHudPaused = 1, kHudConfirmed = 2 };
std::atomic<bool> g_hud_active{false};
std::atomic<float> g_hud_back_seconds{0.0f};
std::atomic<float> g_hud_max_seconds{1.0f};
std::atomic<int> g_hud_flags{0};

void set_hud_state(bool active, float back_seconds, float max_seconds, int flags) noexcept
{
    g_hud_active.store(active, std::memory_order_relaxed);
    g_hud_back_seconds.store(back_seconds, std::memory_order_relaxed);
    g_hud_max_seconds.store(max_seconds, std::memory_order_relaxed);
    g_hud_flags.store(flags, std::memory_order_relaxed);
}

void update_hud() noexcept
{
    if (!g_frozen) {
        set_hud_state(false, 0.0f, 1.0f, 0);
        return;
    }
    const float max_s = std::max(0.1f, static_cast<float>((g_rewind_begin_ms - g_rewind_oldest_ms) / 1000.0));
    const float back_s = std::max(0.0f, static_cast<float>((g_rewind_begin_ms - g_rewind_target_ms) / 1000.0f));
    int flags = 0;
    if (g_rewind_confirmed)
        flags |= kHudConfirmed;
    if (g_rewind_paused)
        flags |= kHudPaused;
    set_hud_state(true, back_s, max_s, flags);
}

void hud_impl(const vise_draw_api_v1 *draw)
{
    if (!draw || !g_cfg.hud || !g_hud_active.load(std::memory_order_relaxed))
        return;
    const float w = draw->viewport_width;
    const float h = draw->viewport_height;
    if (!(w > 0.0f) || !(h > 0.0f))
        return;
    const float ui = std::clamp(h / 1080.0f, 0.65f, 2.4f);
    const float panel_w = 520.0f * ui;
    const float panel_h = 118.0f * ui;
    const float x = (w - panel_w) * 0.5f;
    const float y = h * 0.085f;
    const bool has_px = draw->size >= offsetof(vise_draw_api_v1, measure_text_px) + sizeof(void *) &&
                        draw->draw_text_px && draw->measure_text_px;
    const auto text = [&](float tx, float ty, const char *s, float px, int weight, float r, float g,
                          float b, float a, int align) {
        const vise_str_view_t v{ s, std::strlen(s) };
        if (has_px)
            draw->draw_text_px(draw->ctx, tx, ty, v, px, weight, r, g, b, a, align);
        else
            draw->draw_text(draw->ctx, tx, ty, v, px / 28.0f, r, g, b, a, align);
    };
    const int flags = g_hud_flags.load(std::memory_order_relaxed);
    const bool confirmed = (flags & kHudConfirmed) != 0;
    const bool paused = (flags & kHudPaused) != 0;
    const float max_s = g_hud_max_seconds.load(std::memory_order_relaxed);
    const float back_s = g_hud_back_seconds.load(std::memory_order_relaxed);

    draw->draw_rect(draw->ctx, x, y, panel_w, panel_h, 0.035f, 0.040f, 0.050f, 0.86f, 12.0f * ui);
    draw->draw_rect_outline(draw->ctx, x, y, panel_w, panel_h, 1.0f, 0.48f, 0.12f, 0.95f, 12.0f * ui,
                            2.0f * ui);

    char title[64];
    std::snprintf(title, sizeof title, "REWIND  -%.1fs", static_cast<double>(back_s));
    text(x + 24.0f * ui, y + 16.0f * ui, title, 34.0f * ui, VISE_TEXT_WEIGHT_BOLD, 1.0f, 0.62f, 0.25f,
         1.0f, VISE_TEXT_ALIGN_LEFT);
    const char *right = !confirmed ? "HOLD Y" : paused ? "PAUSED" : "REWINDING";
    text(x + panel_w - 24.0f * ui, y + 22.0f * ui, right, 22.0f * ui, VISE_TEXT_WEIGHT_SEMIBOLD, 0.95f,
         0.94f, 0.92f, 1.0f, VISE_TEXT_ALIGN_RIGHT);

    const float bar_x = x + 24.0f * ui;
    const float bar_w = panel_w - 48.0f * ui;
    const float bar_y = y + 62.0f * ui;
    const float bar_h = 10.0f * ui;
    draw->draw_rect(draw->ctx, bar_x, bar_y, bar_w, bar_h, 0.16f, 0.17f, 0.20f, 0.95f, 5.0f * ui);
    const float marker = std::clamp(1.0f - (max_s > 0.0f ? back_s / max_s : 0.0f), 0.0f, 1.0f);
    if (marker > 0.0f)
        draw->draw_rect(draw->ctx, bar_x, bar_y, bar_w * marker, bar_h, 1.0f, 0.48f, 0.12f, 0.95f,
                        5.0f * ui);
    draw->draw_rect(draw->ctx, bar_x + bar_w * marker - 2.0f * ui, bar_y - 4.0f * ui, 4.0f * ui,
                    bar_h + 8.0f * ui, 1.0f, 0.92f, 0.80f, 1.0f, 1.5f * ui);

    if (!confirmed)
        text(x + 24.0f * ui, y + 84.0f * ui, "Keep holding Y to rewind, or release to cancel",
             19.0f * ui, VISE_TEXT_WEIGHT_REGULAR, 0.86f, 0.88f, 0.90f, 0.95f, VISE_TEXT_ALIGN_LEFT);
    else
        text(x + 24.0f * ui, y + 84.0f * ui, "A / Cross: resume here     B / Circle: cancel", 19.0f * ui,
             VISE_TEXT_WEIGHT_REGULAR, 0.86f, 0.88f, 0.90f, 0.95f, VISE_TEXT_ALIGN_LEFT);
}

void VISE_CALL on_hud(void *, const vise_draw_api_v1 *draw) noexcept
{
    try {
        hud_impl(draw);
    } catch (...) {
    }
}

// ---- Race hooks ----------------------------------------------------------------------------

void clear_opponents()
{
    std::lock_guard<std::mutex> lock(g_opponent_mutex);
    g_opponent_count = 0;
    g_opponent_next = 0;
}

void add_opponent(NativeHandle h)
{
    if (!h.valid())
        return;
    std::lock_guard<std::mutex> lock(g_opponent_mutex);
    for (int i = 0; i < g_opponent_count; ++i)
        if (g_opponents[i] == h)
            return;
    constexpr int kOpponentCap = kMaxVehicles - 1;
    if (g_opponent_count < kOpponentCap) {
        g_opponents[g_opponent_count++] = h;
    } else {
        // Never silently drop a new opponent once stale handles have filled the array.
        g_opponents[g_opponent_next % kOpponentCap] = h;
        g_opponent_next = (g_opponent_next + 1) % kOpponentCap;
    }
}

// Race-only damage protection. The game's own race damage quickly ruins engines after a couple of
// collisions and forces a DNF. Every vehicle in the grid gets its damage flags disabled while the
// race is active; the flags we can query are restored exactly when the race ends.
void protect_race_vehicle(NativeHandle h, const NativeInvoker &inv)
{
    if (!h.valid() || !Entity(inv, h).exists())
        return;
    for (int i = 0; i < g_damage_protected_count; ++i)
        if (g_damage_protected[i].handle == h)
            return;
    if (g_damage_protected_count >= kMaxVehicles)
        return;
    DamageProtectedVehicle &p = g_damage_protected[g_damage_protected_count++];
    p.handle = h;
    p.can_be_damaged_before = inv.call<bool>(vise::natives::ENTITY::GET_ENTITY_CAN_BE_DAMAGED, h);
    p.tyres_can_burst_before =
        inv.call<bool>(vise::natives::VEHICLE::GET_VEHICLE_TYRES_CAN_BURST, h);
    p.wheels_can_break_before =
        inv.call<bool>(vise::natives::VEHICLE::_GET_VEHICLE_WHEELS_CAN_BREAK, h);
    (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_CAN_BE_DAMAGED, h, false);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED, h, false);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_CAN_BREAK, h, false);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_TYRES_CAN_BURST, h, false);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_WHEELS_CAN_BREAK, h, false);
}

void restore_damage_protection()
{
    if (g_damage_protected_count <= 0)
        return;
    const NativeInvoker inv(g_host);
    for (int i = 0; i < g_damage_protected_count; ++i) {
        const DamageProtectedVehicle &p = g_damage_protected[i];
        if (!p.handle.valid() || !Entity(inv, p.handle).exists())
            continue;
        (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_CAN_BE_DAMAGED, p.handle,
                              p.can_be_damaged_before);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED, p.handle, true);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_CAN_BREAK, p.handle, true);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_TYRES_CAN_BURST, p.handle,
                              p.tyres_can_burst_before);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_WHEELS_CAN_BREAK, p.handle,
                              p.wheels_can_break_before);
    }
    g_damage_protected_count = 0;
    log_line(VISE_LOG_INFO, "race-rewind: race vehicle damage restored");
}

void update_damage_protection(double t)
{
    if (!g_cfg.disable_vehicle_damage) {
        if (g_damage_protected_count > 0)
            restore_damage_protection();
        return;
    }
    const bool active = g_cfg.enabled && g_race_active.load(std::memory_order_relaxed);
    if (!active) {
        if (g_damage_protected_count > 0)
            restore_damage_protection();
        return;
    }
    if (t - g_last_damage_protect_ms < 1000.0)
        return;
    g_last_damage_protect_ms = t;
    const int before = g_damage_protected_count;
    const NativeInvoker inv(g_host);
    const NativeHandle player = current_player_vehicle();
    if (player.valid())
        protect_race_vehicle(player, inv);
    NativeHandle opponents[kMaxVehicles]{};
    int opponent_count = 0;
    copy_opponents(opponents, opponent_count);
    for (int i = 0; i < opponent_count; ++i)
        protect_race_vehicle(opponents[i], inv);
    if (before == 0 && g_damage_protected_count > 0)
        log_line(VISE_LOG_INFO, "race-rewind: vehicle damage disabled for %d race vehicle(s)",
                 g_damage_protected_count);
}

void refresh_race_active()
{
    const bool active = g_race_mode_flag.load(std::memory_order_relaxed) ||
                        g_slipstream_flag.load(std::memory_order_relaxed);
    const bool was = g_race_active.exchange(active, std::memory_order_relaxed);
    if (active && !was) {
        // Start of a race: the next tick drops the previous race's recording. Do not touch the
        // snapshot ring from this game thread; the tick thread owns it.
        //
        // Opponent handles are deliberately NOT cleared here. The title can call the race
        // rubber-banding native for the new grid before our race-mode flag is observed; wiping
        // the list at this point then loses every car whose parameters do not happen to change
        // again. The list is cleared when the race ends instead.
        g_race_generation.fetch_add(1u, std::memory_order_relaxed);
    } else if (!active && was) {
        clear_opponents();
    }
}

void on_race_mode(void *call)
{
    try {
        const auto *ctx = static_cast<const NativeCtx *>(call);
        g_race_mode_flag.store(ctx && ctx->args && ctx->args[0] != 0, std::memory_order_relaxed);
        refresh_race_active();
    } catch (...) {
    }
    if (g_orig_race_mode)
        g_orig_race_mode(call);
}

void on_slipstream(void *call)
{
    try {
        const auto *ctx = static_cast<const NativeCtx *>(call);
        g_slipstream_flag.store(ctx && ctx->args && ctx->args[0] != 0, std::memory_order_relaxed);
        refresh_race_active();
    } catch (...) {
    }
    if (g_orig_slipstream)
        g_orig_slipstream(call);
}

void on_rubber(void *call)
{
    try {
        const auto *ctx = static_cast<const NativeCtx *>(call);
        if (ctx && ctx->args && is_race_block(reinterpret_cast<const uint8_t *>(ctx->args + 2))) {
            NativeHandle h{ctx->args[0], ctx->args[1]};
            add_opponent(h);
        }
    } catch (...) {
    }
    if (g_orig_rubber)
        g_orig_rubber(call);
}

// ---- Script clock offset (race timer rollback) ---------------------------------------------
//
// The race HUD timer is computed by the race script as GET_GAME_TIMER() - startTime and pushed to
// the HUD every frame. We freeze that scaled clock at the rewind target while the player is in the
// rewind UI, and keep a persistent offset after resume. The unscaled clock gets the rewind amount
// as an offset (but is not frozen during the pause), so script timers that use it stay roughly in
// step without changing their real-time pause behavior.

int64_t timer_back_ms() noexcept
{
    const double back = g_rewind_begin_ms - g_rewind_target_ms;
    return back > 0.0 ? static_cast<int64_t>(back + 0.5) : 0;
}

void adjust_timer_result(void *call, bool unscaled) noexcept
{
    if (g_timer_bypass)
        return;
    const auto *ctx = static_cast<const NativeCtx *>(call);
    if (!ctx || !ctx->result)
        return;
    if (!unscaled && g_scaled_clock_override.load(std::memory_order_relaxed)) {
        const uint32_t value = static_cast<uint32_t>(g_scaled_clock_display_ms.load(std::memory_order_relaxed));
        *ctx->result = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value)));
        return;
    }
    const int64_t offset = unscaled
        ? g_unscaled_time_offset_ms.load(std::memory_order_relaxed)
        : g_scaled_time_offset_ms.load(std::memory_order_relaxed);
    if (offset == 0)
        return;
    const uint32_t raw = static_cast<uint32_t>(*ctx->result) - static_cast<uint32_t>(offset);
    *ctx->result = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(raw)));
}

void on_game_timer(void *call)
{
    try {
        if (g_orig_game_timer) {
            g_orig_game_timer(call);
            adjust_timer_result(call, false);
        }
    } catch (...) {
    }
}

void on_game_timer_unscaled(void *call)
{
    try {
        if (g_orig_game_timer_unscaled) {
            g_orig_game_timer_unscaled(call);
            adjust_timer_result(call, true);
        }
    } catch (...) {
    }
}

bool read_raw_scaled_clock(uint32_t &out) noexcept
{
    if (!g_native_ready || !g_have_game_timer_hook)
        return false;
    const bool previous_bypass = g_timer_bypass;
    g_timer_bypass = true;
    const NativeInvoker inv(g_host);
    const auto value = inv.try_call<int64_t>(vise::natives::MISC::GET_GAME_TIMER);
    g_timer_bypass = previous_bypass;
    if (!value)
        return false;
    out = static_cast<uint32_t>(static_cast<uint64_t>(*value));
    return true;
}

void update_scaled_clock_display() noexcept
{
    if (!g_scaled_clock_frozen)
        return;
    const uint32_t value = g_freeze_raw_scaled - static_cast<uint32_t>(g_scaled_time_base_ms) -
                           static_cast<uint32_t>(timer_back_ms());
    g_scaled_clock_display_ms.store(static_cast<int64_t>(value), std::memory_order_relaxed);
}

// Freeze the scaled clock at its current effective value for the duration of a rewind session.
bool begin_scaled_clock_freeze() noexcept
{
    if (!g_cfg.rewind_race_timer || !g_race_active.load(std::memory_order_relaxed))
        return false;
    uint32_t raw = 0;
    if (!read_raw_scaled_clock(raw))
        return false;
    g_freeze_raw_scaled = raw;
    const uint32_t display = raw - static_cast<uint32_t>(g_scaled_time_base_ms);
    g_scaled_clock_display_ms.store(static_cast<int64_t>(display), std::memory_order_relaxed);
    g_scaled_clock_frozen = true;
    g_scaled_clock_override.store(true, std::memory_order_relaxed);
    log_line(VISE_LOG_DEBUG, "race-rewind: scaled clock frozen: raw=%u base=%lld display=%u", raw,
             static_cast<long long>(g_scaled_time_base_ms), display);
    return true;
}

// Release the scaled clock at the target time. The raw clock kept advancing while we overrode it;
// add that advance so the effective clock resumes exactly where the rewind left it. Committing a
// rewind (A) also subtracts the rewind amount. The same adjustment makes the pause time not count
// when the rewind is cancelled (B).
void end_scaled_clock_freeze(bool commit) noexcept
{
    if (!g_scaled_clock_frozen)
        return;
    const int64_t back = commit ? timer_back_ms() : 0;
    uint32_t raw_now = 0;
    if (read_raw_scaled_clock(raw_now)) {
        const uint32_t advance = raw_now - g_freeze_raw_scaled;
        g_scaled_time_base_ms += static_cast<int64_t>(advance) + back;
        log_line(VISE_LOG_DEBUG,
                 "race-rewind: scaled clock thawed: raw advanced %u ms while frozen, commit back %lld ms, new "
                 "base %lld ms",
                 advance, static_cast<long long>(back), static_cast<long long>(g_scaled_time_base_ms));
    } else {
        g_scaled_time_base_ms += back;
        log_line(VISE_LOG_WARN, "race-rewind: could not read the raw game clock; timer rollback is approximate");
    }
    g_scaled_time_offset_ms.store(g_scaled_time_base_ms, std::memory_order_relaxed);
    g_scaled_clock_override.store(false, std::memory_order_relaxed);
    g_scaled_clock_frozen = false;
}

// ---- Rewind state machine ------------------------------------------------------------------

void freeze_now() noexcept
{
    g_game_frozen.store(true);
    g_frozen = true;
    g_rewind_confirmed = false;
    g_rewind_paused = false;
    g_freeze_start_ms = now_ms();
    g_last_rewind_tick_ms = g_freeze_start_ms;
    g_rewind_begin_ms = newest_snapshot().time_ms;
    g_rewind_oldest_ms = snapshot_back(g_snap_count - 1u).time_ms;
    g_rewind_target_ms = g_rewind_begin_ms;
    begin_scaled_clock_freeze();
    if (g_cfg.freeze_world && g_native_ready) {
        World(g_host).set_time_scale(0.01f);
    }
    if (g_cfg.disable_controls)
        block_player_controls(120);
    Vec3 frozen_at{};
    const bool have_pos = player_position_at(g_rewind_begin_ms, frozen_at);
    log_line(VISE_LOG_INFO, "race-rewind: freeze at (%.2f, %.2f, %.2f), %d vehicle(s), %.1fs of history",
             have_pos ? frozen_at.x : 0.0f, have_pos ? frozen_at.y : 0.0f, have_pos ? frozen_at.z : 0.0f,
             newest_snapshot().count, (g_rewind_begin_ms - g_rewind_oldest_ms) / 1000.0);
    {
        NativeHandle listed[kMaxVehicles]{};
        int listed_count = 0;
        copy_opponents(listed, listed_count);
        int alive = 0;
        const NativeInvoker inv(g_host);
        for (int i = 0; i < listed_count; ++i)
            if (listed[i].valid() && Entity(inv, listed[i]).exists())
                ++alive;
        log_line(VISE_LOG_DEBUG,
                 "race-rewind: freeze detail: %d opponent handle(s) known, %d still exist, %d captured "
                 "besides the player",
                 listed_count, alive, newest_snapshot().count - 1);
    }
    {
        const Snapshot &s = newest_snapshot();
        float engine_min = 1.0f, engine_max = 0.0f, body_min = 1.0f, body_max = 0.0f;
        const VehicleSnap *player = find_vehicle(s, g_recorded_player);
        for (int i = 0; i < s.count; ++i) {
            engine_min = std::min(engine_min, s.vehicles[i].engine_health);
            engine_max = std::max(engine_max, s.vehicles[i].engine_health);
            body_min = std::min(body_min, s.vehicles[i].body_health);
            body_max = std::max(body_max, s.vehicles[i].body_health);
        }
        log_line(VISE_LOG_DEBUG,
                 "race-rewind: freeze health: engine %.2f..%.2f body %.2f..%.2f; player engine %.2f "
                 "body %.2f",
                 engine_min, engine_max, body_min, body_max,
                 player ? player->engine_health : -1.0f, player ? player->body_health : -1.0f);
    }
    update_hud();
}

void resume_now(bool cancel, bool y_still_down) noexcept
{
    if (!g_frozen)
        return;
    const double resume_time = cancel ? g_rewind_begin_ms : g_rewind_target_ms;
    const double back_ms = g_rewind_begin_ms - resume_time;
    apply_at_time(resume_time);
    restore_health_at_time(resume_time);
    if (g_cfg.freeze_world && g_native_ready)
        World(g_host).set_time_scale(1.0f);
    truncate_and_rebase(resume_time, now_ms() - resume_time);
    g_wait_y_release = y_still_down;
    g_frozen = false;
    g_last_rewind_tick_ms = 0.0;
    g_game_frozen.store(false);
    g_rewind_confirmed = false;
    g_rewind_paused = false;
    end_scaled_clock_freeze(!cancel);
    if (!cancel && g_cfg.rewind_race_timer && g_race_active.load(std::memory_order_relaxed) &&
        back_ms > 0.5) {
        g_unscaled_time_base_ms += static_cast<int64_t>(back_ms + 0.5);
        g_unscaled_time_offset_ms.store(g_unscaled_time_base_ms, std::memory_order_relaxed);
    }
    update_hud();
    Vec3 restored_at{};
    const NativeHandle current = current_player_vehicle();
    if (current.valid()) {
        const NativeInvoker inv(g_host);
        restored_at = Entity(inv, current).coords(true);
        const Vehicle v(inv, current);
        log_line(VISE_LOG_DEBUG, "race-rewind: resume health: player engine %.2f body %.2f",
                 v.engine_health(), v.body_health());
    }
    log_line(VISE_LOG_INFO, "race-rewind: %s at (%.2f, %.2f, %.2f), %.1fs behind the live point",
             cancel ? "cancelled" : "resumed", restored_at.x, restored_at.y, restored_at.z,
             (g_rewind_begin_ms - resume_time) / 1000.0);
    if (!cancel && back_ms > 0.5) {
        if (g_have_game_timer_hook)
            log_line(VISE_LOG_INFO, "race-rewind: race timer rolled back by %.1fs (total %.1fs offset this race)",
                     back_ms / 1000.0, g_scaled_time_base_ms / 1000.0);
        else
            log_line(VISE_LOG_WARN,
                     "race-rewind: race timer rollback skipped: the scaled timer hook is not active");
    }
}

// ---- Per-frame tick ------------------------------------------------------------------------

void tick_impl()
{
    if (!g_native_ready) {
        // Offline SDK host: nothing to drive. Keep the plugin loadable and quiet.
        return;
    }

    const double t = now_ms();
    const Buttons buttons = poll_buttons();
    const bool y_pressed = buttons.y && !g_prev_y;
    const bool a_pressed = buttons.a && !g_prev_a;
    const bool b_pressed = buttons.b && !g_prev_b;

    int32_t menu_open = 0;
    if (g_host.is_menu_open(&menu_open) != VISE_OK)
        menu_open = 0;
    const bool foreground = game_is_foreground();
    const bool test_active = g_cfg.test_mode;
    const bool race_active = g_cfg.enabled && (test_active || g_race_active.load(std::memory_order_relaxed));
    // Test mode also works while the game window is minimized so background tests can drive it.
    const bool live_ok = race_active && !menu_open && (foreground || test_active);
    const bool race_flag_now = g_race_active.load(std::memory_order_relaxed);
    if (race_flag_now != g_prev_race_active) {
        g_prev_race_active = race_flag_now;
        log_line(VISE_LOG_INFO, "race-rewind: race %s detected by the title hooks",
                 g_prev_race_active ? "start" : "end");
        if (race_flag_now) {
            // A new race started before the previous race's post-finish grace elapsed. Keep the
            // current offset: race timers are differences, so they stay consistent.
            g_race_timer_reset_pending = false;
            g_last_damage_protect_ms = -1.0e9;
        } else if (g_cfg.rewind_race_timer &&
                   (g_scaled_time_base_ms != 0 || g_unscaled_time_base_ms != 0)) {
            g_race_timer_reset_pending = true;
            g_race_end_reset_ms = t;
        }
    }
    update_damage_protection(t);

    const uint32_t race_generation = g_race_generation.load(std::memory_order_relaxed);
    if (race_generation != g_seen_race_generation) {
        g_seen_race_generation = race_generation;
        const bool was_frozen = g_frozen;
        if (was_frozen) {
            resume_now(true, buttons.y);
            g_prev_y = buttons.y;
            g_prev_a = buttons.a;
            g_prev_b = buttons.b;
        }
        clear_buffer();
        g_wait_y_release = false;
        if (was_frozen)
            return;
    }

    if (g_frozen) {
        const auto sync_input_edges = [&] {
            g_prev_y = buttons.y;
            g_prev_a = buttons.a;
            g_prev_b = buttons.b;
        };
        if (!live_ok) {
            resume_now(true, buttons.y);
            sync_input_edges();
            return;
        }
        if (g_cfg.freeze_world)
            World(g_host).set_time_scale(0.01f);
        if (g_cfg.disable_controls)
            block_player_controls(80);

        // The vehicle may have been removed or the player pulled out of it.
        const NativeHandle current = current_player_vehicle();
        if (!current.valid() || !(current == g_recorded_player)) {
            resume_now(true, buttons.y);
            sync_input_edges();
            return;
        }

        if (!g_rewind_confirmed) {
            if (!buttons.y) {
                // Released during the short hold window: treat as an accidental tap.
                resume_now(true, buttons.y);
                sync_input_edges();
                return;
            }
            if (a_pressed || b_pressed) {
                resume_now(true, buttons.y);
                sync_input_edges();
                return;
            }
            if (t - g_freeze_start_ms >= static_cast<double>(g_cfg.start_delay_ms)) {
                g_rewind_confirmed = true;
                log_line(VISE_LOG_INFO, "race-rewind: rewind started (%d recorded vehicles, %.1fs buffer)",
                         newest_snapshot().count, (g_rewind_begin_ms - g_rewind_oldest_ms) / 1000.0);
            }
        }

        if (g_rewind_confirmed) {
            if (b_pressed) {
                resume_now(true, buttons.y);
                sync_input_edges();
                return;
            }
            if (a_pressed) {
                resume_now(false, buttons.y);
                sync_input_edges();
                return;
            }
            if (g_rewind_paused) {
                if (y_pressed)
                    g_rewind_paused = false;
            } else if (!buttons.y) {
                if (!g_cfg.require_confirm) {
                    // Release-to-resume mode: no A press is needed.
                    resume_now(false, buttons.y);
                    sync_input_edges();
                    return;
                }
                g_rewind_paused = true;
            }
            if (!g_rewind_paused && buttons.y) {
                double step_ms = g_last_rewind_tick_ms > 0.0 ? t - g_last_rewind_tick_ms : 16.0;
                if (step_ms < 0.0 || step_ms > 250.0)
                    step_ms = 16.0;
                g_rewind_target_ms -= step_ms * static_cast<double>(g_cfg.rewind_speed);
                if (g_rewind_target_ms < g_rewind_oldest_ms)
                    g_rewind_target_ms = g_rewind_oldest_ms;
            }
            if (g_rewind_target_ms < g_rewind_oldest_ms)
                g_rewind_target_ms = g_rewind_oldest_ms;
        }
        update_scaled_clock_display();
        apply_at_time(g_rewind_target_ms);
        update_hud();
        g_last_rewind_tick_ms = t;
        sync_input_edges();
        return;
    }

    // Not frozen.
    if (g_cfg.enabled && live_ok) {
        if (g_wait_y_release) {
            if (buttons.y) {
                block_player_controls(80);
            } else {
                g_wait_y_release = false;
            }
        }
        const NativeHandle current = current_player_vehicle();
        if (current.valid()) {
            if (g_recorded_player.valid() && !(current == g_recorded_player))
                clear_buffer();
            if (g_last_capture_ms <= 0.0 || t - g_last_capture_ms >= 1000.0 / g_cfg.capture_hz) {
                if (capture_now(false))
                    g_last_capture_ms = t;
            }
            const bool have_history = g_snap_count >= 3u &&
                (newest_snapshot().time_ms - snapshot_back(g_snap_count - 1u).time_ms) >=
                    static_cast<double>(g_cfg.min_rewind_seconds) * 1000.0;
            if (y_pressed && have_history && !g_wait_y_release) {
                if (capture_now(true)) {
                    trim_old_snapshots();
                    freeze_now();
                    g_wait_y_release = false;
                }
            }
        } else {
            clear_buffer();
        }
    } else {
        if (g_snap_count)
            clear_buffer();
        g_recorded_player = {};
    }

    // One-shot diagnostics, not per-frame chatter.
    if (g_cfg.enabled && g_cfg.test_mode && !g_prev_test_active)
        log_line(VISE_LOG_INFO, "race-rewind: TEST MODE is on (rewind allowed outside races)");
    g_prev_test_active = g_cfg.test_mode;

    const int opp_count = [&] {
        std::lock_guard<std::mutex> lock(g_opponent_mutex);
        return g_opponent_count;
    }();
    if (opp_count != g_last_opponent_count && t - g_last_opponent_log_ms > 1000.0) {
        g_last_opponent_count = opp_count;
        g_last_opponent_log_ms = t;
        if (opp_count > 0)
            log_line(VISE_LOG_DEBUG, "race-rewind: %d race opponent(s) known", opp_count);
    }

    // Keep the script clock shifted for a short grace period after the finish so results and
    // post-race UI can finish reading the rolled-back race time. Then restore the normal clock.
    if (g_race_timer_reset_pending && !g_frozen &&
        !g_race_active.load(std::memory_order_relaxed) && t - g_race_end_reset_ms >= 3000.0) {
        g_race_timer_reset_pending = false;
        g_scaled_time_base_ms = 0;
        g_unscaled_time_base_ms = 0;
        g_scaled_time_offset_ms.store(0, std::memory_order_relaxed);
        g_unscaled_time_offset_ms.store(0, std::memory_order_relaxed);
        g_scaled_clock_override.store(false, std::memory_order_relaxed);
        g_scaled_clock_frozen = false;
        log_line(VISE_LOG_INFO, "race-rewind: script clock offsets restored after race end");
    }

    g_prev_y = buttons.y;
    g_prev_a = buttons.a;
    g_prev_b = buttons.b;
}

void VISE_CALL on_tick(void *, double) noexcept
{
    // No C++ exception may cross the host's tick-callback boundary.
    try {
        tick_impl();
    } catch (...) {
    }
}

// ---- Config --------------------------------------------------------------------------------

std::wstring module_path()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&module_path), &self);
    wchar_t path[MAX_PATH * 2]{};
    const DWORD n = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
    return std::wstring(path, n);
}

std::wstring replace_extension(std::wstring path, const wchar_t *ext)
{
    const size_t slash = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
        path.resize(dot);
    path += ext;
    return path;
}

std::wstring ini_string(const wchar_t *key, const wchar_t *fallback)
{
    wchar_t buf[512]{};
    GetPrivateProfileStringW(kIniSection, key, fallback, buf, static_cast<DWORD>(std::size(buf)), g_ini_path.c_str());
    return buf;
}

bool ini_bool(const wchar_t *key, bool fallback)
{
    const std::wstring s = ini_string(key, fallback ? L"1" : L"0");
    return !(s == L"0" || s == L"false" || s == L"off" || s == L"no" || s.empty());
}

float ini_float(const wchar_t *key, float fallback)
{
    const std::wstring s = ini_string(key, L"");
    if (s.empty())
        return fallback;
    wchar_t *end = nullptr;
    const float v = static_cast<float>(wcstod(s.c_str(), &end));
    return (end == s.c_str() || !std::isfinite(v)) ? fallback : v;
}

int ini_int(const wchar_t *key, int fallback)
{
    const std::wstring s = ini_string(key, L"");
    if (s.empty())
        return fallback;
    wchar_t *end = nullptr;
    const long v = wcstol(s.c_str(), &end, 0);
    return (end == s.c_str()) ? fallback : static_cast<int>(v);
}

bool env_get(const wchar_t *name, std::wstring &out)
{
    wchar_t buf[512]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf))
        return false;
    out.assign(buf, n);
    return true;
}

bool env_bool(const wchar_t *name, bool fallback)
{
    std::wstring s;
    if (!env_get(name, s))
        return fallback;
    return !(s == L"0" || s == L"false" || s == L"off" || s == L"no" || s.empty());
}

float env_float(const wchar_t *name, float fallback)
{
    std::wstring s;
    if (!env_get(name, s))
        return fallback;
    wchar_t *end = nullptr;
    const float v = static_cast<float>(wcstod(s.c_str(), &end));
    return (end == s.c_str() || !std::isfinite(v)) ? fallback : v;
}

std::wstring config_string(const wchar_t *ini_key, const wchar_t *env_name, const wchar_t *fallback)
{
    std::wstring s;
    if (env_get(env_name, s))
        return s;
    return ini_string(ini_key, fallback);
}

WORD xinput_button(const wchar_t *name, WORD fallback)
{
    if (name[0] == 0)
        return fallback;
    if (_wcsicmp(name, L"off") == 0 || _wcsicmp(name, L"none") == 0)
        return 0;
    if (_wcsicmp(name, L"A") == 0)
        return 0x1000;
    if (_wcsicmp(name, L"B") == 0)
        return 0x2000;
    if (_wcsicmp(name, L"X") == 0)
        return 0x4000;
    if (_wcsicmp(name, L"Y") == 0)
        return 0x8000;
    if (_wcsicmp(name, L"LB") == 0)
        return 0x0100;
    if (_wcsicmp(name, L"RB") == 0)
        return 0x0200;
    if (_wcsicmp(name, L"BACK") == 0)
        return 0x0020;
    if (_wcsicmp(name, L"START") == 0)
        return 0x0010;
    if (_wcsicmp(name, L"LS") == 0)
        return 0x0040;
    if (_wcsicmp(name, L"RS") == 0)
        return 0x0080;
    if (_wcsicmp(name, L"DPAD_UP") == 0)
        return 0x0001;
    if (_wcsicmp(name, L"DPAD_DOWN") == 0)
        return 0x0002;
    if (_wcsicmp(name, L"DPAD_LEFT") == 0)
        return 0x0004;
    if (_wcsicmp(name, L"DPAD_RIGHT") == 0)
        return 0x0008;
    return fallback;
}

int vk_key(const wchar_t *name, int fallback)
{
    if (name[0] == 0)
        return fallback;
    if (_wcsicmp(name, L"off") == 0 || _wcsicmp(name, L"none") == 0)
        return 0;
    if (_wcsicmp(name, L"backspace") == 0)
        return VK_BACK;
    if (_wcsicmp(name, L"enter") == 0)
        return VK_RETURN;
    if (_wcsicmp(name, L"escape") == 0 || _wcsicmp(name, L"esc") == 0)
        return VK_ESCAPE;
    if (_wcsicmp(name, L"space") == 0)
        return VK_SPACE;
    if (_wcsicmp(name, L"tab") == 0)
        return VK_TAB;
    if (name[0] == L'F' || name[0] == L'f') {
        const int fn = _wtoi(name + 1);
        if (fn >= 1 && fn <= 12)
            return VK_F1 + fn - 1;
    }
    if (name[1] == 0)
        return static_cast<int>(towupper(name[0]));
    // 0x.. virtual key.
    wchar_t *end = nullptr;
    const long v = wcstol(name, &end, 0);
    return (end != name && v > 0 && v < 256) ? static_cast<int>(v) : fallback;
}

void load_config()
{
    g_ini_path = replace_extension(module_path(), L".ini");
    g_log_path = replace_extension(module_path(), L".log");
    {
        std::wstring dir = g_ini_path;
        const size_t slash = dir.find_last_of(L"\\/");
        dir.resize(slash == std::wstring::npos ? 0 : slash + 1);
        g_test_y_path = dir + L"race-rewind-test.y";
        g_test_a_path = dir + L"race-rewind-test.a";
        g_test_b_path = dir + L"race-rewind-test.b";
    }
    g_cfg = Config{};
    g_cfg.enabled = env_bool(L"RACE_REWIND_ENABLED", ini_bool(L"enabled", true));
    g_cfg.test_mode = env_bool(L"RACE_REWIND_TEST", ini_bool(L"test_mode", false));
    g_cfg.require_confirm = env_bool(L"RACE_REWIND_REQUIRE_CONFIRM", ini_bool(L"require_confirm", true));
    g_cfg.rewind_opponents = env_bool(L"RACE_REWIND_OPPONENTS", ini_bool(L"rewind_opponents", true));
    g_cfg.rewind_race_timer = env_bool(L"RACE_REWIND_RACE_TIMER", ini_bool(L"rewind_race_timer", true));
    g_cfg.disable_vehicle_damage =
        env_bool(L"RACE_REWIND_DISABLE_DAMAGE", ini_bool(L"disable_vehicle_damage", true));
    g_cfg.freeze_world = env_bool(L"RACE_REWIND_FREEZE_WORLD", ini_bool(L"freeze_world", true));
    g_cfg.disable_controls = env_bool(L"RACE_REWIND_DISABLE_CONTROLS", ini_bool(L"disable_controls", true));
    g_cfg.hud = env_bool(L"RACE_REWIND_HUD", ini_bool(L"hud", true));
    g_cfg.log = env_bool(L"RACE_REWIND_LOG", ini_bool(L"log", true));
    g_cfg.restore_angular_velocity = env_bool(L"RACE_REWIND_ANGULAR", ini_bool(L"restore_angular_velocity", true));
    g_cfg.max_seconds = std::clamp(env_float(L"RACE_REWIND_MAX_SECONDS", ini_float(L"max_seconds", 12.0f)), 2.0f, 30.0f);
    g_cfg.rewind_speed = std::clamp(env_float(L"RACE_REWIND_SPEED", ini_float(L"rewind_speed", 2.0f)), 0.25f, 8.0f);
    g_cfg.start_delay_ms = std::clamp(env_float(L"RACE_REWIND_START_DELAY_MS", ini_float(L"start_delay_ms", 150.0f)), 0.0f, 1500.0f);
    g_cfg.min_rewind_seconds = std::clamp(env_float(L"RACE_REWIND_MIN_SECONDS", ini_float(L"min_rewind_seconds", 0.35f)), 0.05f, 5.0f);
    g_cfg.capture_hz = std::clamp(env_float(L"RACE_REWIND_CAPTURE_HZ", ini_float(L"capture_hz", 20.0f)), 5.0f, 30.0f);
    const std::wstring rb = config_string(L"rewind_button", L"RACE_REWIND_REWIND_BUTTON", L"Y");
    const std::wstring ab = config_string(L"resume_button", L"RACE_REWIND_RESUME_BUTTON", L"A");
    const std::wstring bb = config_string(L"cancel_button", L"RACE_REWIND_CANCEL_BUTTON", L"B");
    g_cfg.rewind_button = xinput_button(rb.c_str(), 0x8000);
    g_cfg.resume_button = xinput_button(ab.c_str(), 0x1000);
    g_cfg.cancel_button = xinput_button(bb.c_str(), 0x2000);
    g_cfg.keyboard_fallback = env_bool(L"RACE_REWIND_KEYBOARD_FALLBACK", ini_bool(L"keyboard_fallback", true));
    const std::wstring kr = config_string(L"key_rewind", L"RACE_REWIND_KEY_REWIND", L"Backspace");
    const std::wstring ka = config_string(L"key_resume", L"RACE_REWIND_KEY_RESUME", L"Enter");
    const std::wstring kb = config_string(L"key_cancel", L"RACE_REWIND_KEY_CANCEL", L"Escape");
    g_cfg.key_rewind = vk_key(kr.c_str(), VK_BACK);
    g_cfg.key_resume = vk_key(ka.c_str(), VK_RETURN);
    g_cfg.key_cancel = vk_key(kb.c_str(), VK_ESCAPE);
}

bool memory_has(uint64_t rva, const uint8_t *bytes, size_t n) noexcept
{
    if (!g_game_base || rva + n > g_game_size)
        return false;
    return std::memcmp(reinterpret_cast<const void *>(g_game_base + rva), bytes, n) == 0;
}

void open_log_file(bool truncate)
{
    if (!g_cfg.log)
        return;
    FILE *f = _wfsopen(g_log_path.c_str(), truncate ? L"wb" : L"ab", _SH_DENYNO);
    if (f)
        g_log_file = f;
}

const char *hook_status(vise_status_t s) noexcept
{
    switch (s) {
    case VISE_ERR_NOT_FOUND:
        return "the function starts with other bytes (wrong game build)";
    case VISE_ERR_NOT_SUPPORTED:
        return "this host cannot hook that function";
    case VISE_ERR_ALREADY_REGISTERED:
        return "another plugin already hooks it";
    case VISE_ERR_UNAVAILABLE:
        return "the function is busy or could not be patched";
    case VISE_ERR_OUT_OF_MEMORY:
        return "out of hook memory";
    default:
        return "unknown error";
    }
}

// Reset every piece of per-session runtime state. A fresh VISE load has zeroed globals already;
// this also makes an in-place re-init (a reload that reuses the module) safe.
void reset_for_init()
{
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_log_file) {
            std::fclose(g_log_file);
            g_log_file = nullptr;
        }
    }
    g_tick_handle = {};
    g_hud_handle = {};
    g_race_mode_hook = {};
    g_slipstream_hook = {};
    g_rubber_hook = {};
    g_game_timer_hook = {};
    g_game_timer_unscaled_hook = {};
    g_orig_race_mode = nullptr;
    g_orig_slipstream = nullptr;
    g_orig_rubber = nullptr;
    g_orig_game_timer = nullptr;
    g_orig_game_timer_unscaled = nullptr;
    g_have_race_mode_hook = false;
    g_have_slipstream_hook = false;
    g_have_rubber_hook = false;
    g_have_game_timer_hook = false;
    g_have_game_timer_unscaled_hook = false;
    g_native_ready = false;
    g_direct_controls_ok = false;
    g_time_scale_engine_ok = false;
    g_game_base = 0;
    g_game_size = 0;
    g_control_sources = 0xFFFFFFFFu;
    g_race_mode_flag = false;
    g_slipstream_flag = false;
    g_race_active = false;
    g_race_generation = 0;
    g_game_frozen = false;
    g_scaled_time_offset_ms = 0;
    g_unscaled_time_offset_ms = 0;
    g_scaled_clock_override = false;
    g_scaled_clock_display_ms = 0;
    g_scaled_time_base_ms = 0;
    g_unscaled_time_base_ms = 0;
    g_freeze_raw_scaled = 0;
    g_scaled_clock_frozen = false;
    g_timer_bypass = false;
    g_race_timer_reset_pending = false;
    g_race_end_reset_ms = 0.0;
    g_seen_race_generation = 0;
    g_prev_race_active = false;
    g_hud_registered = false;
    g_snap_count = 0;
    g_next_slot = 0;
    g_recorded_player = {};
    g_last_capture_ms = 0.0;
    g_rewind_target_ms = 0.0;
    g_rewind_begin_ms = 0.0;
    g_rewind_oldest_ms = 0.0;
    g_freeze_start_ms = 0.0;
    g_frozen = false;
    g_rewind_confirmed = false;
    g_rewind_paused = false;
    g_wait_y_release = false;
    g_prev_y = false;
    g_prev_a = false;
    g_prev_b = false;
    g_prev_test_active = false;
    g_last_rewind_tick_ms = 0.0;
    g_last_ready_log_ms = -10000.0;
    g_last_opponent_count = -1;
    g_last_opponent_log_ms = -10000.0;
    g_opponent_count = 0;
    g_opponent_next = 0;
    g_damage_protected_count = 0;
    std::memset(g_damage_protected, 0, sizeof g_damage_protected);
    g_last_damage_protect_ms = -1.0e9;
    g_hud_active = false;
    g_hud_back_seconds = 0.0f;
    g_hud_max_seconds = 1.0f;
    g_hud_flags = 0;
    g_pad_index = 0;
    g_xinput_get_state = nullptr;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
  try {
    const Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (g_host)
        return VISE_ERR_ALREADY_REGISTERED;
    reset_for_init();
    if (const auto st = vise::fill_info(info, kPluginName, kPluginVersion, kPluginAuthor); st != VISE_OK)
        return st;
    g_host = api;
    QueryPerformanceFrequency(&g_qpc_freq);

    load_config();
    open_log_file(true);
    log_line(VISE_LOG_INFO, "race-rewind %s: loading (enabled=%d, test_mode=%d)", kPluginVersion,
             g_cfg.enabled ? 1 : 0, g_cfg.test_mode ? 1 : 0);
    load_xinput();

    vise_target_image_info_v1 image{};
    image.size = sizeof(image);
    if (api.target_image(&image) == VISE_OK) {
        g_game_base = image.base_address;
        g_game_size = image.image_size;
        const bool build_ok = image.coff_timestamp == kBuildTimestamp;
        log_line(VISE_LOG_INFO, "race-rewind: target image base=0x%llx size=0x%llx timestamp=0x%08x build=%s",
                 static_cast<unsigned long long>(g_game_base), static_cast<unsigned long long>(g_game_size),
                 image.coff_timestamp, build_ok ? "1.0.2.1" : "UNKNOWN");
        if (build_ok) {
            if (memory_has(kPlayerControlsRva, kPlayerControlsStart, sizeof kPlayerControlsStart) &&
                memory_has(kDisableAllControlsRva, kDisableAllControlsStart, sizeof kDisableAllControlsStart)) {
                g_direct_controls_ok = true;
                if (g_game_size > kControlSourcesRva + 4)
                    std::memcpy(&g_control_sources, reinterpret_cast<const void *>(g_game_base + kControlSourcesRva), 4);
                if (g_control_sources == 0)
                    g_control_sources = 0xFFFFFFFFu;
            } else {
                log_line(VISE_LOG_WARN, "race-rewind: control-disable functions do not match; Y is not blocked");
            }
            g_time_scale_engine_ok =
                memory_has(kTimeScaleEngineRva, kTimeScaleEngineStart, sizeof kTimeScaleEngineStart);
            g_native_ready = true;
        }
    } else {
        log_line(VISE_LOG_WARN, "race-rewind: no target image (offline host?); running disabled");
    }

    if (g_native_ready && api.has_hooks()) {
        if (const auto st = api.register_hook(kRaceModeRva, &on_race_mode, &g_orig_race_mode,
                                              &g_race_mode_hook, kRaceModeStart);
            st == VISE_OK) {
            g_have_race_mode_hook = true;
        } else {
            log_line(VISE_LOG_WARN, "race-rewind: race-mode hook failed: %s", hook_status(st));
        }
        if (const auto st = api.register_hook(kSlipstreamRva, &on_slipstream, &g_orig_slipstream,
                                              &g_slipstream_hook, kSlipstreamStart);
            st == VISE_OK) {
            g_have_slipstream_hook = true;
        } else {
            log_line(VISE_LOG_WARN, "race-rewind: slipstream hook failed: %s", hook_status(st));
        }
        if (const auto st = api.register_hook(kRubberRva, &on_rubber, &g_orig_rubber,
                                              &g_rubber_hook, kRubberStart);
            st == VISE_OK) {
            g_have_rubber_hook = true;
        } else {
            log_line(VISE_LOG_WARN, "race-rewind: opponent hook failed: %s", hook_status(st));
        }
        if (g_cfg.rewind_race_timer) {
            if (const auto st = api.register_hook(kGameTimerRva, &on_game_timer, &g_orig_game_timer,
                                                  &g_game_timer_hook, kGameTimerStart);
                st == VISE_OK) {
                g_have_game_timer_hook = true;
            } else {
                log_line(VISE_LOG_WARN, "race-rewind: scaled timer hook failed: %s", hook_status(st));
            }
            if (const auto st = api.register_hook(kGameTimerUnscaledRva, &on_game_timer_unscaled,
                                                  &g_orig_game_timer_unscaled, &g_game_timer_unscaled_hook,
                                                  kGameTimerUnscaledStart);
                st == VISE_OK) {
                g_have_game_timer_unscaled_hook = true;
            } else {
                log_line(VISE_LOG_WARN, "race-rewind: unscaled timer hook failed: %s", hook_status(st));
            }
            log_line(VISE_LOG_INFO, "race-rewind: race timer hooks scaled=%s unscaled=%s",
                     g_have_game_timer_hook ? "on" : "off",
                     g_have_game_timer_unscaled_hook ? "on" : "off");
        }
    } else if (g_native_ready) {
        log_line(VISE_LOG_WARN, "race-rewind: this host has no function hooks");
    }

    if (const auto st = api.register_tick(&on_tick, nullptr, &g_tick_handle); st != VISE_OK)
        log_line(VISE_LOG_WARN, "race-rewind: tick registration failed: %s", hook_status(st));
    if (g_cfg.hud) {
        if (const auto st = api.register_hud(&on_hud, nullptr, &g_hud_handle); st == VISE_OK)
            g_hud_registered = true;
        else
            log_line(VISE_LOG_DEBUG, "race-rewind: HUD overlay unavailable: %s", vise_status_name(st));
    }

    log_line(VISE_LOG_INFO,
             "race-rewind %s ready: race_mode=%s slipstream=%s opponents=%s controls=%s hud=%s test_mode=%s",
             kPluginVersion, g_have_race_mode_hook ? "on" : "off", g_have_slipstream_hook ? "on" : "off",
             g_have_rubber_hook ? "on" : "off", g_direct_controls_ok ? "on" : "off",
             g_hud_registered ? "on" : "off", g_cfg.test_mode ? "on" : "off");
    return VISE_OK;
  } catch (...) {
    // Never let a C++ exception cross the plugin's C ABI entry.
    return VISE_ERR_INTERNAL;
  }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host) noexcept
{
    try {
        if (!g_host || g_host.get() != host)
            return;
        restore_damage_protection();
        if (g_frozen) {
            if (g_cfg.freeze_world && g_native_ready) {
                bool restored = false;
                if (g_time_scale_engine_ok) {
                    // Shutdown may not be on a script thread, so prefer the engine's float setter.
                    force_game_time_scale_engine(1.0f);
                    restored = true;
                } else {
                    // Last resort: the normal native path. If VISE refuses it off the script
                    // thread, at least try; a warning below records the outcome.
                    restored = World(g_host).set_time_scale(1.0f);
                }
                if (!restored)
                    log_line(VISE_LOG_WARN, "race-rewind: could not restore the time scale on shutdown");
            }
            g_frozen = false;
            g_game_frozen.store(false);
            update_hud();
        }
        // The timer hooks are removed with the module; make the script clock normal immediately.
        g_scaled_time_offset_ms.store(0, std::memory_order_relaxed);
        g_unscaled_time_offset_ms.store(0, std::memory_order_relaxed);
        g_scaled_clock_override.store(false, std::memory_order_relaxed);
        g_scaled_time_base_ms = 0;
        g_unscaled_time_base_ms = 0;
        g_scaled_clock_frozen = false;
        g_race_timer_reset_pending = false;
        if (g_tick_handle.id)
            (void)g_host.unregister_tick(g_tick_handle);
        if (g_hud_handle.id)
            (void)g_host.unregister_hud(g_hud_handle);
        log_line(VISE_LOG_INFO, "race-rewind: shutdown");
        {
            std::lock_guard<std::mutex> lock(g_log_mutex);
            if (g_log_file) {
                std::fclose(g_log_file);
                g_log_file = nullptr;
            }
        }
        g_tick_handle = {};
        g_hud_handle = {};
        g_game_timer_hook = {};
        g_game_timer_unscaled_hook = {};
        g_host = Host(nullptr);
    } catch (...) {
    }
}

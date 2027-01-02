// Input recording and replay for reproducing a bug (see input_replay.h).
#include "input_replay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "guest_addr.h"
#include "interp.h"
#include "platform/host.h"
#include "runtime.h"
#include "savestate.h"

namespace input_replay {
namespace {

constexpr char kMagic[8] = {'W', 'W', 'H', 'D', 'R', 'E', 'P', '1'};
constexpr uint32_t kVersion = 1;
struct FileHeader {
    char magic[8];
    uint32_t version;
    uint32_t reserved;
};
static_assert(sizeof(FileHeader) == 16, "input file header");

// Same fields as crashrec::Record: the PadState the game received, plus the pad it came from.
struct Record {
    uint32_t seq;
    uint8_t pad, touch, virt, unused;
    uint32_t buttons;
    float lx, ly, rx, ry, tx, ty;
};
static_assert(sizeof(Record) == 36, "record layout");

const uint32_t kSaveInfoPtr = GD(0x101F84DC);
constexpr uint32_t kStatusB = 0x20 + 0x18;  // dSv_player_status_b_c inside the save area

// Camera process (camera_class) -> dCamera_c body and public view fields (d_camera.h / d_camera_proc.h).
constexpr uint32_t kCamBodyOff = 0x248, kCamBodySize = 0x8E0;
constexpr uint32_t kCamViewOff = 0xCC, kCamViewSize = 0x34;
constexpr char kCamMagic[8] = {'W', 'W', 'H', 'D', 'C', 'A', 'M', '1'};
constexpr uint32_t kCamVersion = 1;
struct CamFileHeader {
    char magic[8];
    uint32_t version, body_off, view_off, body_size, view_size;
};
bool camera_ok(uint32_t cam) {
    return cam >= mem::kMem2Start && cam < mem::kMem2End &&
           cam + kCamBodyOff + kCamBodySize <= mem::kMem2End;
}
std::string camera_path(const std::string& name) { return replays_dir() + "/" + name + ".camera"; }

enum class PlayState { kIdle, kLoading, kPlaying, kDone, kFailed };

std::mutex g_mu;
std::condition_variable g_cv;
std::atomic<bool> g_recording{false};
FILE* g_rec = nullptr;
std::string g_recName, g_recInput, g_recState, g_recInfo;
uint64_t g_recCount = 0, g_recStep0 = 0;
std::chrono::steady_clock::time_point g_recStart{};

PlayState g_playState = PlayState::kIdle;
std::string g_playName, g_playStatePath, g_playInputPath, g_playError;
std::vector<Record> g_playPad[2];
size_t g_playIdx[2] = {0, 0};
uint64_t g_playConsumed = 0, g_playTotal = 0;
float g_playStartTime = -1.0f;
int g_playStartDate = -1;

std::string trim(std::string s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Reads a text value from a portable state file (the file is kept small and line-oriented).
std::string state_value(const std::string& path, const char* key) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string out;
    char line[16384];
    const size_t keyLen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        std::string s = trim(line);
        if (s.size() <= keyLen || s.compare(0, keyLen, key) != 0) continue;
        size_t i = keyLen;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= s.size() || s[i] != '=') continue;
        out = trim(s.substr(i + 1));
        break;
    }
    fclose(f);
    return out;
}

float state_float(const std::string& path, const char* key, float fallback = -1.0f) {
    const std::string v = state_value(path, key);
    if (v.empty()) return fallback;
    char* end = nullptr;
    const float f = strtof(v.c_str(), &end);
    return end && end != v.c_str() ? f : fallback;
}

int state_int(const std::string& path, const char* key, int fallback = -1) {
    const std::string v = state_value(path, key);
    if (v.empty()) return fallback;
    char* end = nullptr;
    const long n = strtol(v.c_str(), &end, 10);
    return end && end != v.c_str() ? int(n) : fallback;
}

bool state_vec3(const std::string& path, const char* key, float out[3]) {
    const std::string v = state_value(path, key);
    if (v.empty()) return false;
    return sscanf(v.c_str(), "%f %f %f", &out[0], &out[1], &out[2]) == 3;
}

void write_info(const std::string& name, const std::string& statePath, const std::string& inputPath) {
    // Camera at the capture frame, for the record; the portable state itself restores place and time.
    double eye[3] = {0, 0, 0}, center[3] = {0, 0, 0}, up[3] = {0, 0, 0};
    float fov = 0, nearZ = 0, farZ = 0;
    bool haveCam = false;
    const uint32_t cam = interp::last_camera();
    if (cam >= 0x10000000u && cam < 0x50000000u - 0x7D0u) {
        haveCam = true;
        nearZ = float(ldf32(cam + 0xCC));
        farZ = float(ldf32(cam + 0xD0));
        fov = float(ldf32(cam + 0xD4));
        for (int i = 0; i < 3; i++) {
            eye[i] = ldf32(cam + 0xDC + 4 * i);
            center[i] = ldf32(cam + 0xE8 + 4 * i);
            up[i] = ldf32(cam + 0xF4 + 4 * i);
        }
    }
    const std::string info = info_path(name);
    FILE* f = fopen(info.c_str(), "wb");
    if (!f) return;
    fprintf(f, "# Wind Waker HD replay recording (portable state + controller input)\n");
    fprintf(f, "name = %s\n", name.c_str());
    fprintf(f, "state = %s\n", statePath.c_str());
    fprintf(f, "input = %s\n", inputPath.c_str());
    for (const char* key : {"created", "stage", "room", "layer", "link_pos", "link_angle_y", "link_proc",
                            "on_ship", "file_slot", "time_of_day", "date", "runtime", "title_id"}) {
        const std::string v = state_value(statePath, key);
        if (!v.empty()) fprintf(f, "%s = %s\n", key, v.c_str());
    }
    if (haveCam) {
        fprintf(f, "camera_eye = %.6f %.6f %.6f\n", eye[0], eye[1], eye[2]);
        fprintf(f, "camera_center = %.6f %.6f %.6f\n", center[0], center[1], center[2]);
        fprintf(f, "camera_up = %.6f %.6f %.6f\n", up[0], up[1], up[2]);
        fprintf(f, "camera_fov = %.6f\n", fov);
        fprintf(f, "camera_near = %.6f\n", nearZ);
        fprintf(f, "camera_far = %.6f\n", farZ);
    }
    fclose(f);
}

// The portable state restores Link's place and progress but not the camera process. Save the camera's
// view and dCamera_c state at record start so a replay starts with the same camera pose and mode.
bool write_camera_snapshot(const std::string& name) {
    const uint32_t cam = interp::last_camera();
    if (!camera_ok(cam)) {
        LOG("[replay] camera snapshot: no valid camera (%08X)", cam);
        return false;
    }
    const std::string path = camera_path(name);
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        LOG("[replay] camera snapshot: cannot write %s", path.c_str());
        return false;
    }
    CamFileHeader h{};
    memcpy(h.magic, kCamMagic, sizeof kCamMagic);
    h.version = kCamVersion;
    h.body_off = kCamBodyOff;
    h.view_off = kCamViewOff;
    h.body_size = kCamBodySize;
    h.view_size = kCamViewSize;
    bool ok = fwrite(&h, 1, sizeof h, f) == sizeof h &&
              fwrite(mem::ptr(cam + kCamViewOff), 1, kCamViewSize, f) == kCamViewSize &&
              fwrite(mem::ptr(cam + kCamBodyOff), 1, kCamBodySize, f) == kCamBodySize;
    fclose(f);
    if (!ok) {
        LOG("[replay] camera snapshot: short write %s", path.c_str());
        return false;
    }
    const uint32_t body = cam + kCamBodyOff;
    LOG("[replay] camera snapshot %s saved: mode=%d type=%d style=%d work=%08X eye=%.1f,%.1f,%.1f "
        "center=%.1f,%.1f,%.1f fov=%.1f",
        name.c_str(), int(int32_t(ld32(body + 0x13C))), int(int32_t(ld32(body + 0x51C))),
        int(int32_t(ld32(body + 0x514))), ld32(body + 0x37C), ldf32(body + 0x1C), ldf32(body + 0x20),
        ldf32(body + 0x24), ldf32(body + 0x10), ldf32(body + 0x14), ldf32(body + 0x18), ldf32(body + 0x38));
    return true;
}

// dCamera_c ranges carrying view/mode/work state; pointers, mBG ground checks and event data are left
// to the freshly built camera (mWork is skipped for the pointer-holding tornado/ride works).
struct BodyRange { uint16_t off, len; };
constexpr BodyRange kBodyRanges[] = {
    {0x008, 0x118},  // mDirection .. mCurStyleTimer
    {0x138, 0x128},  // mForceLockTimer .. mSeRequestLast
    {0x318, 0x028},  // mInSeaArea .. mMoveBgLastAngle
    {0x344, 0x038},  // m340 .. mBushTopPos
    {0x37C, 0x080},  // mWork
    {0x510, 0x01C},  // mEventFlags .. mForceType
    {0x530, 0x0E4},  // m52C .. mHD610
    {0x730, 0x00C},  // HD zoom scale/target
    {0x8A4, 0x03C},  // mCamParam .. mIsKazeBMap
};
bool apply_camera_body(uint32_t cam, const uint8_t* bodyBytes, std::string& how) {
    const uint32_t body = cam + kCamBodyOff;
    const uint32_t workTag = uint32_t(bodyBytes[0x37C]) << 24 | uint32_t(bodyBytes[0x37D]) << 16 |
                             uint32_t(bodyBytes[0x37E]) << 8 | bodyBytes[0x37F];
    const bool workSafe = workTag != 0x54524E44u && workTag != 0x52494445u;  // 'TRND', 'RIDE'
    int copied = 0;
    for (const BodyRange& r : kBodyRanges) {
        if (r.off == 0x37C && !workSafe) continue;
        memcpy(mem::ptr(body + r.off), bodyBytes + r.off, r.len);
        copied++;
    }
    char text[160];
    snprintf(text, sizeof text, "%d ranges, work %08X%s", copied, workTag, workSafe ? "" : " skipped");
    how = text;
    return true;
}

// Applies NAME.camera (exact state from the recording). Without one, the camera pose recorded in
// NAME.info still replaces the portable load's default behind-Link view.
bool restore_camera(const std::string& name, std::string& how) {
    const uint32_t cam = interp::last_camera();
    if (!camera_ok(cam)) {
        how = "no valid camera";
        return false;
    }
    const std::string path = camera_path(name);
    FILE* f = fopen(path.c_str(), "rb");
    if (f) {
        CamFileHeader h{};
        std::vector<uint8_t> view(kCamViewSize), body(kCamBodySize);
        const bool ok = fread(&h, 1, sizeof h, f) == sizeof h &&
                        memcmp(h.magic, kCamMagic, sizeof kCamMagic) == 0 && h.version == kCamVersion &&
                        h.body_off == kCamBodyOff && h.view_off == kCamViewOff &&
                        h.body_size == kCamBodySize && h.view_size == kCamViewSize &&
                        fread(view.data(), 1, view.size(), f) == view.size() &&
                        fread(body.data(), 1, body.size(), f) == body.size();
        fclose(f);
        if (ok) {
            memcpy(mem::ptr(cam + kCamViewOff), view.data(), view.size());
            std::string detail;
            apply_camera_body(cam, body.data(), detail);
            const uint32_t b = cam + kCamBodyOff;
            char t[256];
            snprintf(t, sizeof t, "snapshot: mode=%d style=%d %s eye=%.1f,%.1f,%.1f center=%.1f,%.1f,%.1f",
                     int(int32_t(ld32(b + 0x13C))), int(int32_t(ld32(b + 0x514))), detail.c_str(),
                     ldf32(cam + 0xDC), ldf32(cam + 0xE0), ldf32(cam + 0xE4),
                     ldf32(cam + 0xE8), ldf32(cam + 0xEC), ldf32(cam + 0xF0));
            how = t;
            return true;
        }
        LOG("[replay] camera snapshot %s is invalid; using info pose", path.c_str());
    }
    const std::string info = info_path(name);
    float eye[3], center[3], up[3];
    if (!state_vec3(info, "camera_eye", eye) || !state_vec3(info, "camera_center", center) ||
        !state_vec3(info, "camera_up", up)) {
        how = "no camera snapshot or info pose";
        return false;
    }
    const float fov = state_float(info, "camera_fov", 60.0f);
    const float nearZ = state_float(info, "camera_near", 3.0f);
    const float farZ = state_float(info, "camera_far", 400000.0f);
    const double dx = double(eye[0]) - double(center[0]);
    const double dy = double(eye[1]) - double(center[1]);
    const double dz = double(eye[2]) - double(center[2]);
    const double r = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(r > 0.0)) {
        how = "bad info camera pose";
        return false;
    }
    const double k = 32768.0 / 3.14159265358979323846;
    const int16_t v = int16_t(std::lround(std::asin(std::max(-1.0, std::min(1.0, dy / r))) * k));
    const int16_t u = int16_t(std::lround(std::atan2(dx, dz) * k));
    const uint32_t body = cam + kCamBodyOff;
    auto put_globe = [&](uint32_t off) {
        stf32(body + off, r);
        st16(body + off + 4, uint16_t(v));
        st16(body + off + 6, uint16_t(u));
    };
    put_globe(0x008);
    for (int i = 0; i < 3; i++) {
        stf32(body + 0x010 + 4 * i, center[i]);
        stf32(body + 0x01C + 4 * i, eye[i]);
        stf32(body + 0x028 + 4 * i, up[i]);
    }
    st16(body + 0x034, 0);
    stf32(body + 0x038, fov);
    put_globe(0x03C);
    for (int i = 0; i < 3; i++) {
        stf32(body + 0x044 + 4 * i, center[i]);
        stf32(body + 0x050 + 4 * i, eye[i]);
    }
    st16(body + 0x05C, 0);
    stf32(body + 0x060, fov);
    st16(body + 0x06C, uint16_t(int16_t(u - 0x8000)));  // mAngleY = inverse view yaw
    if (ld32(body + 0x37C) == 0x464C4C57u) {  // follow work: start its smoothed centre/eye at the recorded pose
        for (int i = 0; i < 3; i++) {
            stf32(body + 0x37C + 0x48 + 4 * i, center[i]);
            stf32(body + 0x37C + 0x54 + 4 * i, eye[i]);
        }
    }
    stf32(cam + 0xCC, nearZ);
    stf32(cam + 0xD0, farZ);
    stf32(cam + 0xD4, fov);
    for (int i = 0; i < 3; i++) {
        stf32(cam + 0xDC + 4 * i, eye[i]);
        stf32(cam + 0xE8 + 4 * i, center[i]);
        stf32(cam + 0xF4 + 4 * i, up[i]);
    }
    st16(cam + 0x100, 0);
    char t[192];
    snprintf(t, sizeof t, "info pose: r=%.1f V=%d U=%d eye=%.1f,%.1f,%.1f center=%.1f,%.1f,%.1f", r,
             int(v), int(u), double(eye[0]), double(eye[1]), double(eye[2]), double(center[0]),
             double(center[1]), double(center[2]));
    how = t;
    return true;
}

void finish_replay_locked(const char* why) {
    if (g_playState != PlayState::kPlaying && g_playState != PlayState::kLoading) return;
    g_playState = PlayState::kDone;
    LOG("[replay] %s done: consumed %llu/%llu input reads, %.2f s since arrival", g_playName.c_str(), why,
        (unsigned long long)g_playConsumed, (unsigned long long)g_playTotal,
        std::chrono::duration<double>(std::chrono::steady_clock::now() - g_recStart).count());
    g_cv.notify_all();
}

}  // namespace

std::string replays_dir() {
    const std::string d = host::config_dir() + "/replays";
    std::error_code ec;
    std::filesystem::create_directories(d, ec);
    return d;
}
bool valid_name(const std::string& n) {
    if (n.empty() || n.size() > 40) return false;
    for (char ch : n)
        if (!(isalnum((unsigned char)ch) || ch == '_' || ch == '-')) return false;
    return true;
}
std::string state_path(const std::string& name) { return replays_dir() + "/" + name + ".wwstate"; }
std::string input_path(const std::string& name) { return replays_dir() + "/" + name + ".input"; }
std::string info_path(const std::string& name) { return replays_dir() + "/" + name + ".info"; }

bool recording() { return g_recording.load(std::memory_order_relaxed); }

bool start_recording(const std::string& name, const std::string& statePath, std::string& why) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_rec) {
        why = "a recording is already running";
        return false;
    }
    if (g_playState == PlayState::kLoading || g_playState == PlayState::kPlaying) {
        why = "a replay is running";
        return false;
    }
    const std::string inPath = input_path(name);
    FILE* f = fopen(inPath.c_str(), "wb");
    if (!f) {
        why = "cannot write " + inPath;
        return false;
    }
    FileHeader h{};
    memcpy(h.magic, kMagic, sizeof kMagic);
    h.version = kVersion;
    fwrite(&h, 1, sizeof h, f);
    g_rec = f;
    g_recName = name;
    g_recInput = inPath;
    g_recState = statePath;
    g_recInfo = info_path(name);
    g_recCount = 0;
    g_recStep0 = interp::logic_steps();
    g_recStart = std::chrono::steady_clock::now();
    write_camera_snapshot(name);
    write_info(name, statePath, inPath);
    g_recording.store(true, std::memory_order_release);
    LOG("[replay] record %s started: state=%s input=%s stage=%s pos=%s time=%s date=%s step=%llu",
        name.c_str(), statePath.c_str(), inPath.c_str(), state_value(statePath, "stage").c_str(),
        state_value(statePath, "link_pos").c_str(), state_value(statePath, "time_of_day").c_str(),
        state_value(statePath, "date").c_str(), (unsigned long long)g_recStep0);
    return true;
}

std::string stop_recording() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_rec) return "recording off";
    fflush(g_rec);
    fclose(g_rec);
    g_rec = nullptr;
    g_recording.store(false, std::memory_order_release);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_recStart).count();
    LOG("[replay] record %s stopped: %llu input reads, %.2f s, %s", g_recName.c_str(),
        (unsigned long long)g_recCount, secs, g_recInput.c_str());
    if (FILE* f = fopen(g_recInfo.c_str(), "ab")) {
        fprintf(f, "input_reads = %llu\nrecording_seconds = %.3f\nend_step = %llu\n",
                (unsigned long long)g_recCount, secs, (unsigned long long)interp::logic_steps());
        fclose(f);
    }
    char b[512];
    snprintf(b, sizeof b, "recorded %s: %llu input reads, %.2f s\nstate %s\ninput %s\ninfo %s",
             g_recName.c_str(), (unsigned long long)g_recCount, secs, g_recState.c_str(), g_recInput.c_str(),
             g_recInfo.c_str());
    return b;
}

void record_read(int pad, const input::PadState& p) {
    if (!g_recording.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_rec) return;
    Record r{};
    r.seq = uint32_t(g_recCount);
    r.pad = uint8_t(pad);
    r.touch = p.touch ? 1 : 0;
    r.virt = uint8_t(p.virt);
    r.buttons = p.buttons;
    r.lx = p.lx; r.ly = p.ly; r.rx = p.rx; r.ry = p.ry;
    r.tx = p.tx; r.ty = p.ty;
    fwrite(&r, sizeof r, 1, g_rec);
    g_recCount++;
    if ((g_recCount % 16) == 0) fflush(g_rec);
}

bool replay_busy() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_playState == PlayState::kLoading || g_playState == PlayState::kPlaying;
}

bool arm_replay(const std::string& name, std::string& why) {
    std::string statePath, inPath;
    float startTime = -1.0f;
    int startDate = -1;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_rec) { why = "a recording is running; stop it first"; return false; }
        if (g_playState == PlayState::kLoading || g_playState == PlayState::kPlaying) {
            why = "a replay is already running";
            return false;
        }
        statePath = state_path(name);
        inPath = input_path(name);
    }
    FILE* f = fopen(statePath.c_str(), "rb");
    if (!f) { why = "no " + statePath; return false; }
    fclose(f);
    f = fopen(inPath.c_str(), "rb");
    if (!f) { why = "no " + inPath; return false; }
    FileHeader h{};
    if (fread(&h, 1, sizeof h, f) != sizeof h || memcmp(h.magic, kMagic, sizeof kMagic) != 0 || h.version != kVersion) {
        fclose(f);
        why = "not a replay input file: " + inPath;
        return false;
    }
    std::vector<Record> records;
    Record r{};
    while (fread(&r, sizeof r, 1, f) == 1) {
        if (r.pad > 1) { fclose(f); why = "bad pad in " + inPath; return false; }
        records.push_back(r);
    }
    fclose(f);
    if (records.empty()) { why = "no input records in " + inPath; return false; }
    // Keep each pad's stream in its original order; the two pads can be read in either order on replay.
    std::vector<Record> pad[2];
    for (const Record& rec : records) pad[rec.pad].push_back(rec);
    startTime = state_float(statePath, "time_of_day", -1.0f);
    {
        char* end = nullptr;
        const std::string dv = state_value(statePath, "date");
        if (!dv.empty()) startDate = int(strtol(dv.c_str(), &end, 10));
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_playName = name;
        g_playStatePath = statePath;
        g_playInputPath = inPath;
        g_playError.clear();
        g_playPad[0] = std::move(pad[0]);
        g_playPad[1] = std::move(pad[1]);
        g_playIdx[0] = g_playIdx[1] = 0;
        g_playConsumed = 0;
        g_playTotal = records.size();
        g_playStartTime = startTime;
        g_playStartDate = startDate;
        g_playState = PlayState::kLoading;
        g_recStart = std::chrono::steady_clock::now();
    }
    LOG("[replay] play %s armed: state=%s input=%s reads=%llu (pad0 %zu, pad1 %zu), start time=%.3f date=%d",
        name.c_str(), statePath.c_str(), inPath.c_str(), (unsigned long long)records.size(),
        g_playPad[0].size(), g_playPad[1].size(), double(startTime), startDate);
    ss::request_load_portable_file(statePath, [](bool ok, const std::string& err) {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_playState != PlayState::kLoading) return;  // cancelled or superseded
        if (!ok) {
            g_playState = PlayState::kFailed;
            g_playError = err;
            LOG("[replay] play %s FAILED: %s", g_playName.c_str(), err.c_str());
            g_cv.notify_all();
            return;
        }
        // The portable load took ~30 settle frames; put the recorded start time back so the sun and
        // the clock match the recording's first input.
        const uint32_t sv = ld32(kSaveInfoPtr);
        if (sv >= 0x10000000u && sv < 0x4FFF0000u && g_playStartTime >= 0.0f && g_playStartTime < 360.0f) {
            stf32(sv + kStatusB + 0xC, g_playStartTime);
            if (g_playStartDate >= 0 && g_playStartDate <= 0xFFFF) st16(sv + kStatusB + 0x10, uint16_t(g_playStartDate));
        }
        std::string camHow;
        const bool camRestored = restore_camera(g_playName, camHow);
        LOG("[replay] play %s: camera %s (%s)", g_playName.c_str(), camRestored ? "restored" : "not restored",
            camHow.c_str());
        g_playState = PlayState::kPlaying;
        g_recStart = std::chrono::steady_clock::now();
        LOG("[replay] play %s: state arrived, feeding %llu input reads (logic step %llu)", g_playName.c_str(),
            (unsigned long long)g_playTotal, (unsigned long long)interp::logic_steps());
        g_cv.notify_all();
    }, true);
    return true;
}

void cancel_replay() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_playState == PlayState::kLoading || g_playState == PlayState::kPlaying) {
        LOG("[replay] play %s cancelled at %llu/%llu", g_playName.c_str(),
            (unsigned long long)g_playConsumed, (unsigned long long)g_playTotal);
        g_playState = PlayState::kIdle;
        g_cv.notify_all();
    }
}

bool wait_replay(int timeout_ms) {
    std::unique_lock<std::mutex> lk(g_mu);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    g_cv.wait_until(lk, until, [] {
        return g_playState == PlayState::kIdle || g_playState == PlayState::kDone || g_playState == PlayState::kFailed;
    });
    return g_playState == PlayState::kDone;
}

std::string status_text() {
    std::lock_guard<std::mutex> lk(g_mu);
    char b[512];
    if (g_rec) {
        snprintf(b, sizeof b, "recording %s: %llu input reads (state %s, input %s)", g_recName.c_str(),
                 (unsigned long long)g_recCount, g_recState.c_str(), g_recInput.c_str());
        return b;
    }
    if (g_playState == PlayState::kLoading || g_playState == PlayState::kPlaying ||
        g_playState == PlayState::kDone || g_playState == PlayState::kFailed) {
        const char* st = g_playState == PlayState::kLoading ? "loading" :
                         g_playState == PlayState::kPlaying ? "playing" :
                         g_playState == PlayState::kDone ? "done" : "failed";
        snprintf(b, sizeof b, "replay %s: %s, %llu/%llu input reads%s%s", g_playName.c_str(), st,
                 (unsigned long long)g_playConsumed, (unsigned long long)g_playTotal,
                 g_playError.empty() ? "" : ", error: ", g_playError.c_str());
        return b;
    }
    return "recording off, replay idle";
}

bool consume_read(int pad, input::PadState& out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_playState == PlayState::kLoading) {
        out = input::PadState{};
        return true;
    }
    if (g_playState != PlayState::kPlaying) return false;
    if (pad >= 0 && pad < 2 && g_playIdx[pad] < g_playPad[pad].size()) {
        const Record& r = g_playPad[pad][g_playIdx[pad]++];
        out = input::PadState{};
        out.buttons = r.buttons;
        out.lx = r.lx; out.ly = r.ly; out.rx = r.rx; out.ry = r.ry;
        out.touch = r.touch != 0;
        out.virt = r.virt;
        out.tx = r.tx; out.ty = r.ty;
        g_playConsumed++;
        if (g_playConsumed >= g_playTotal) {
            g_playState = PlayState::kDone;
            LOG("[replay] play %s done: consumed %llu input reads, %.2f s since arrival", g_playName.c_str(),
                (unsigned long long)g_playConsumed,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - g_recStart).count());
            g_cv.notify_all();
        }
        return true;
    }
    if (g_playConsumed >= g_playTotal) {
        g_playState = PlayState::kDone;
        LOG("[replay] play %s done: consumed %llu input reads", g_playName.c_str(),
            (unsigned long long)g_playConsumed);
        g_cv.notify_all();
        return false;
    }
    out = input::PadState{};
    return true;
}

}  // namespace input_replay

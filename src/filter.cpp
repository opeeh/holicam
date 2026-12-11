// "Holicam" filter: added to a Video Capture Device source. It does not touch
// the image (render is skipped); it keeps the camera's own settings in the
// filter settings, so they live in the scene collection, and writes them back
// to the camera whenever the camera may have lost them.

#include "advisor.hpp"
#include "camera.hpp"
#include "updates.hpp"
#include "worker.hpp"

#include <obs-module.h>

#include <windows.h> // Sleep

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace holiccam {

namespace {

constexpr const char *kBound = "bound_device";
constexpr const char *kUndo = "wizard_undo";     // object: settings before the wizard ran
constexpr const char *kReport = "wizard_report"; // text shown after the wizard ran
// Source (win-dshow) format settings the wizard may change; "resolution" is text.
constexpr const char *kParentInts[] = {"res_type", "frame_interval", "video_format"};
constexpr DWORD kReopenWait = 2500; // ms for OBS to reopen the camera in a new format
constexpr DWORD kSettleWait = 3000; // ms for the camera's automatic modes to settle
constexpr float kCheckInterval = 1.0f;  // seconds between cheap parent checks
constexpr float kArrivalDelay = 2.0f;   // let OBS reopen a re-plugged camera first

struct Filter {
    obs_source_t *self = nullptr;
    obs_weak_source_t *weak = nullptr;
    std::mutex mtx;
    std::string deviceId; // parent's current "video_device_id"
    uint32_t width = 0, height = 0;
    float sinceCheck = kCheckInterval;
    unsigned arrivalsSeen = 0;
    float arrivalCountdown = -1.0f;
    std::vector<Control> lastControls; // from the last properties query
    std::vector<VideoMode> modes;      // capture modes, from the last properties query
    // Dragging a slider fires many updates; only the newest one is written.
    std::shared_ptr<std::atomic<unsigned>> applyGen = std::make_shared<std::atomic<unsigned>>(0);

    // Preset transition in progress (guarded by mtx).
    struct Step {
        std::string key;
        long from, to;
    };
    std::vector<Step> steps;
    obs_data_t *target = nullptr; // full preset, applied when the transition ends
    float transElapsed = 0, transDuration = 0, sinceStep = 0;

    obs_hotkey_id hotkeys[3] = {OBS_INVALID_HOTKEY_ID, OBS_INVALID_HOTKEY_ID, OBS_INVALID_HOTKEY_ID};
    bool hotkeyParentDone = false;       // preset hotkeys registered on the parent source
    bool hotkeyDefaultsPending = false; // give unbound preset hotkeys Ctrl+Alt+1..3 once
    int lastMinute = -1; // schedule: local minute of the last check, -1 before the first
    float sinceSchedule = 5.0f;
};

void tickTransition(Filter *f, float seconds);
void tickSchedule(Filter *f, float seconds);
void presetHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *, bool pressed);
void refreshHotkeyNames(Filter *f, obs_data_t *s);

constexpr int kPresetSlots = 3;

constexpr float kStepInterval = 0.25f; // seconds between transition writes
constexpr float kScheduleInterval = 5.0f;

// Rarely needed controls go into a collapsed "Advanced" group.
bool isAdvanced(const char *key)
{
    static const char *advanced[] = {"hue", "gamma", "sharpness", "backlight", "pan", "tilt"};
    for (const char *a : advanced)
        if (strcmp(a, key) == 0)
            return true;
    return false;
}

// Tooltip text "<Text>.Desc" from the locale, if present.
void describe(obs_property_t *p, const char *text)
{
    std::string key = std::string(text) + ".Desc";
    const char *desc = nullptr;
    if (obs_module_get_string(key.c_str(), &desc) && desc)
        obs_property_set_long_description(p, desc);
}

std::string autoKey(const char *key)
{
    return std::string(key) + "_auto";
}

std::string parentDeviceId(obs_source_t *self)
{
    obs_source_t *parent = obs_filter_get_parent(self);
    if (!parent || strcmp(obs_source_get_unversioned_id(parent), "dshow_input") != 0)
        return {};
    obs_data_t *ps = obs_source_get_settings(parent);
    std::string id = obs_data_get_string(ps, "video_device_id");
    obs_data_release(ps);
    return id;
}

std::vector<Setting> collect(obs_data_t *s)
{
    std::vector<Setting> out;
    for (const auto &def : allControls()) {
        if (!obs_data_has_user_value(s, def.key))
            continue;
        Setting st{def.group, def.id, (long)obs_data_get_int(s, def.key), false};
        std::string ak = autoKey(def.key);
        if (obs_data_has_user_value(s, ak.c_str()))
            st.isAuto = obs_data_get_bool(s, ak.c_str());
        out.push_back(st);
    }
    return out;
}

void writeControls(obs_data_t *data, const std::vector<Control> &controls)
{
    for (const auto &c : controls) {
        obs_data_set_int(data, c.def.key, c.value);
        if (c.canAuto)
            obs_data_set_bool(data, autoKey(c.def.key).c_str(), c.isAuto);
    }
}

void fillStarterPresets(obs_source_t *src, obs_data_t *out, const std::vector<Control> &controls);
void logCameraReport(obs_source_t *src, const DeviceInfo &info);

// First time this filter sees a camera: adopt what the camera has now, so
// adding the filter never changes the picture. Empty preset slots get the
// starter presets, worked out for this camera.
void postAdopt(Filter *f, const std::string &id)
{
    std::wstring name, path;
    if (!parseObsDeviceId(id.c_str(), name, path))
        return;
    obs_weak_source_t *weak = f->weak;
    obs_weak_source_addref(weak);
    workerPost([weak, id, name, path] {
        DeviceInfo info = query(name, path);
        obs_source_t *src = obs_weak_source_get_source(weak);
        obs_weak_source_release(weak);
        if (!src)
            return;
        if (info.found) {
            obs_data_t *data = obs_data_create();
            writeControls(data, info.controls);
            obs_data_set_string(data, kBound, id.c_str());
            fillStarterPresets(src, data, info.controls);
            obs_source_update(src, data);
            obs_data_release(data);
            blog(LOG_INFO, "[holiccam] '%s': adopted %zu camera settings", obs_source_get_name(src),
                 info.controls.size());
            logCameraReport(src, info);
        }
        obs_source_release(src);
    });
}

void postApply(Filter *f, const char *why)
{
    std::string id;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        id = f->deviceId;
    }
    if (id.empty())
        return;
    obs_data_t *s = obs_source_get_settings(f->self);
    std::string bound = obs_data_get_string(s, kBound);
    std::vector<Setting> settings = collect(s);
    obs_data_release(s);

    // Settings belong to another camera (or none yet): adopt this one's values.
    if (bound != id) {
        postAdopt(f, id);
        return;
    }
    std::wstring name, path;
    if (settings.empty() || !parseObsDeviceId(id.c_str(), name, path))
        return;
    std::string label = obs_source_get_name(f->self);
    std::string reason = why;
    auto gen = f->applyGen;
    unsigned mine = ++*gen;
    workerPost([name, path, settings, label, reason, gen, mine] {
        if (gen->load() != mine)
            return; // a newer write is queued
        std::string failedKeys;
        int failed = apply(name, path, settings, &failedKeys);
        if (failed)
            blog(LOG_WARNING, "[holiccam] '%s': %d of %zu settings rejected by the camera (%s): %s", label.c_str(),
                 failed, settings.size(), reason.c_str(), failedKeys.c_str());
        else
            blog(LOG_DEBUG, "[holiccam] '%s': applied %zu settings (%s)", label.c_str(), settings.size(),
                 reason.c_str());
    });
}

const char *getName(void *)
{
    return obs_module_text("FilterName");
}

// Live filters, so an update check that finishes can refresh open dialogs.
std::mutex liveMtx;
std::set<Filter *> live;

void *create(obs_data_t *settings, obs_source_t *source)
{
    auto *f = new Filter;
    {
        std::lock_guard<std::mutex> lock(liveMtx);
        live.insert(f);
    }
    f->self = source;
    f->weak = obs_source_get_weak_source(source);
    f->arrivalsSeen = deviceArrivals.load();
    // Hotkeys are registered on the first tick, on the parent (see registerHotkeys).
    f->hotkeyDefaultsPending = !obs_data_get_bool(settings, "hotkey_defaults_done");
    return f;
}

// Once per filter, after OBS has loaded its saved bindings (so the first
// tick, not create): preset N gets Ctrl+Alt+N if it has no key yet. Games
// rarely use Ctrl+Alt+digit, and every keyboard has it. A key the user set,
// or removed later, is never touched again.
// OBS makes every filter a private source and refuses hotkeys on private
// sources, so the preset hotkeys live on the camera source the filter sits on.
// OBS saves them with that source and lists them under its name in
// Settings > Hotkeys. Fixed names per slot keep the bindings (and Stream Deck
// buttons) across restarts.
void registerHotkeys(Filter *f)
{
    obs_source_t *parent = obs_filter_get_parent(f->self);
    if (!parent)
        return;
    f->hotkeyParentDone = true;
    for (int i = 0; i < kPresetSlots; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "holiccam_preset_%d", i + 1);
        f->hotkeys[i] = obs_hotkey_register_source(parent, name, name, presetHotkey, f);
    }
    obs_data_t *s = obs_source_get_settings(f->self);
    refreshHotkeyNames(f, s);
    obs_data_release(s);
    if (f->hotkeys[0] == OBS_INVALID_HOTKEY_ID)
        blog(LOG_WARNING, "[holiccam] '%s': OBS refused the preset hotkeys", obs_source_get_name(parent));
}

void applyHotkeyDefaults(Filter *f)
{
    f->hotkeyDefaultsPending = false;
    for (int i = 0; i < kPresetSlots; ++i) {
        if (f->hotkeys[i] == OBS_INVALID_HOTKEY_ID)
            continue;
        obs_data_array_t *current = obs_hotkey_save(f->hotkeys[i]);
        size_t bound = current ? obs_data_array_count(current) : 0;
        obs_data_array_release(current);
        if (bound)
            continue;
        obs_data_t *key = obs_data_create();
        char name[16];
        snprintf(name, sizeof(name), "OBS_KEY_%d", i + 1);
        obs_data_set_string(key, "key", name);
        obs_data_set_bool(key, "control", true);
        obs_data_set_bool(key, "alt", true);
        obs_data_array_t *keys = obs_data_array_create();
        obs_data_array_push_back(keys, key);
        obs_hotkey_load(f->hotkeys[i], keys);
        obs_data_array_release(keys);
        obs_data_release(key);
    }
    obs_data_t *s = obs_source_get_settings(f->self);
    obs_data_set_bool(s, "hotkey_defaults_done", true);
    obs_data_release(s);
}

void destroy(void *data)
{
    auto *f = static_cast<Filter *>(data);
    {
        std::lock_guard<std::mutex> lock(liveMtx);
        live.erase(f);
    }
    for (obs_hotkey_id id : f->hotkeys)
        if (id != OBS_INVALID_HOTKEY_ID)
            obs_hotkey_unregister(id);
    if (f->target)
        obs_data_release(f->target);
    obs_weak_source_release(f->weak);
    delete f;
}

void update(void *data, obs_data_t *settings)
{
    auto *f = static_cast<Filter *>(data);
    refreshHotkeyNames(f, settings);
    postApply(f, "settings changed");
}

void activate(void *data)
{
    postApply(static_cast<Filter *>(data), "source shown");
}

void videoTick(void *data, float seconds)
{
    auto *f = static_cast<Filter *>(data);
    if (!f->hotkeyParentDone)
        registerHotkeys(f);
    if (f->hotkeyDefaultsPending && f->hotkeyParentDone)
        applyHotkeyDefaults(f);
    tickTransition(f, seconds);
    tickSchedule(f, seconds);

    unsigned arrivals = deviceArrivals.load();
    if (arrivals != f->arrivalsSeen) {
        f->arrivalsSeen = arrivals;
        f->arrivalCountdown = kArrivalDelay;
    }
    if (f->arrivalCountdown >= 0.0f) {
        f->arrivalCountdown -= seconds;
        if (f->arrivalCountdown < 0.0f)
            postApply(f, "camera reconnected");
    }

    f->sinceCheck += seconds;
    if (f->sinceCheck < kCheckInterval)
        return;
    f->sinceCheck = 0.0f;

    // Cheap check, no USB traffic: did the source switch camera or resolution?
    std::string id = parentDeviceId(f->self);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    uint32_t w = parent ? obs_source_get_width(parent) : 0;
    uint32_t h = parent ? obs_source_get_height(parent) : 0;

    bool deviceChanged;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        deviceChanged = id != f->deviceId;
        f->deviceId = id;
    }
    bool sizeChanged = w && h && f->width && f->height && (w != f->width || h != f->height);
    if (w && h) {
        f->width = w;
        f->height = h;
    }
    if (deviceChanged)
        postApply(f, "camera selected");
    else if (sizeChanged)
        postApply(f, "resolution changed");
}

void videoRender(void *data, gs_effect_t *)
{
    obs_source_skip_video_filter(static_cast<Filter *>(data)->self);
}

bool autoToggled(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
    std::string key = obs_property_name(p);
    key.resize(key.size() - strlen("_auto"));
    if (obs_property_t *slider = obs_properties_get(props, key.c_str()))
        obs_property_set_enabled(slider, !obs_data_get_bool(s, obs_property_name(p)));
    return true;
}

bool readCamera(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    std::string id = parentDeviceId(f->self);
    std::wstring name, path;
    if (!parseObsDeviceId(id.c_str(), name, path))
        return false;
    DeviceInfo info = query(name, path);
    if (!info.found)
        return false;
    obs_data_t *d = obs_data_create();
    writeControls(d, info.controls);
    obs_data_set_string(d, kBound, id.c_str());
    obs_source_update(f->self, d);
    obs_data_release(d);
    return true;
}

bool resetDefaults(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    std::vector<Control> controls;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        controls = f->lastControls;
    }
    obs_data_t *d = obs_data_create();
    for (auto c : controls) {
        if (c.def.group == Group::PowerLine)
            continue; // no reliable factory value; keep what the user chose
        c.value = c.deflt;
        c.isAuto = c.canAuto; // factory state: automatic wherever the camera can
        writeControls(d, {c});
    }
    obs_source_update(f->self, d);
    obs_data_release(d);
    return true;
}

// ---- 0.2: format advice and the setup wizard --------------------------------

struct CanvasInfo {
    double fps = 30;
    int height = 1080;
};

CanvasInfo canvas()
{
    CanvasInfo c;
    obs_video_info ovi;
    if (obs_get_video_info(&ovi) && ovi.fps_den) {
        c.fps = (double)ovi.fps_num / ovi.fps_den;
        c.height = (int)ovi.base_height;
    }
    return c;
}

// Frame rate the camera runs at: the one chosen in the source, else the usual 30.
double sourceFps(obs_source_t *parent)
{
    obs_data_t *ps = obs_source_get_settings(parent);
    long long interval = obs_data_get_int(ps, "frame_interval");
    bool custom = obs_data_get_int(ps, "res_type") == 1;
    obs_data_release(ps);
    return custom && interval > 0 ? 1e7 / (double)interval : 30.0;
}

// A better mode than the one the source shows now, if the camera has one.
ModeChoice betterMode(obs_source_t *parent, const std::vector<VideoMode> &modes)
{
    CanvasInfo cv = canvas();
    ModeChoice rec = recommendMode(modes, cv.fps, cv.height);
    uint32_t w = obs_source_get_width(parent), h = obs_source_get_height(parent);
    if (!rec.found || !w || !h)
        return {};
    long long nowArea = (long long)w * h, recArea = (long long)rec.mode.width * rec.mode.height;
    bool slowNow = sourceFps(parent) + 0.5 < rec.fps;
    if (recArea > nowArea || (recArea == nowArea && slowNow))
        return rec;
    return {};
}

std::string formatText(const char *key, ...)
{
    char buf[512];
    va_list args;
    va_start(args, key);
    vsnprintf(buf, sizeof(buf), obs_module_text(key), args);
    va_end(args);
    return buf;
}

// Saves the source's format settings into `undo` and switches it to `rec`.
// Any format lets OBS pick the one that delivers this size and rate (MJPEG on
// cameras whose raw format is too slow), the same choice as picking it by hand.
void applyMode(obs_source_t *parent, const ModeChoice &rec, obs_data_t *undo)
{
    obs_data_t *ps = obs_source_get_settings(parent);
    obs_data_t *prev = obs_data_create();
    for (const char *k : kParentInts)
        if (obs_data_has_user_value(ps, k))
            obs_data_set_int(prev, k, obs_data_get_int(ps, k));
    if (obs_data_has_user_value(ps, "resolution"))
        obs_data_set_string(prev, "resolution", obs_data_get_string(ps, "resolution"));
    obs_data_set_obj(undo, "parent", prev);
    obs_data_release(prev);
    obs_data_release(ps);

    char res[32];
    snprintf(res, sizeof(res), "%dx%d", rec.mode.width, rec.mode.height);
    obs_data_t *d = obs_data_create();
    obs_data_set_int(d, "res_type", 1);
    obs_data_set_string(d, "resolution", res);
    obs_data_set_int(d, "frame_interval", (long long)std::llround(1e7 / rec.fps));
    obs_data_set_int(d, "video_format", 0);
    obs_source_update(parent, d);
    obs_data_release(d);
}

bool applyFormat(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    std::wstring name, path;
    if (!parent || !parseObsDeviceId(parentDeviceId(f->self).c_str(), name, path))
        return false;
    ModeChoice rec = betterMode(parent, listModes(name, path));
    if (!rec.found)
        return false;
    obs_data_t *undo = obs_data_create();
    applyMode(parent, rec, undo);
    obs_data_t *d = obs_data_create();
    obs_data_set_obj(d, kUndo, undo);
    obs_data_set_string(d, kReport,
                        formatText("Wizard.Item.Format", rec.mode.width, rec.mode.height, rec.fps, rec.mode.format.c_str())
                            .c_str());
    obs_source_update(f->self, d);
    obs_data_release(d);
    obs_data_release(undo);
    blog(LOG_INFO, "[holiccam] '%s': format set to %dx%d at %.2f fps (camera offers %s)", obs_source_get_name(f->self),
         rec.mode.width, rec.mode.height, rec.fps, rec.mode.format.c_str());
    return true;
}

const Control *findControl(const std::vector<Control> &cs, const char *key)
{
    for (const auto &c : cs)
        if (strcmp(c.def.key, key) == 0)
            return &c;
    return nullptr;
}

Setting toSetting(const Control &c, long value, bool isAuto)
{
    return Setting{c.def.group, c.def.id, value, isAuto};
}

// One click: best format, anti-flicker for the region, then let the camera's
// automatic modes settle on this room's light and lock what they found, with
// exposure kept short enough for the frame rate. Everything it changes is kept
// in `wizard_undo`, so "Undo wizard" restores the state from before.
bool runWizard(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    std::string id = parentDeviceId(f->self);
    std::wstring name, path;
    if (!parent || !parseObsDeviceId(id.c_str(), name, path))
        return false;

    obs_data_t *undo = obs_data_create();
    std::vector<std::string> lines;
    ModeChoice rec = betterMode(parent, listModes(name, path));
    double fps = sourceFps(parent);
    if (rec.found) {
        applyMode(parent, rec, undo);
        fps = rec.fps;
        lines.push_back(
            formatText("Wizard.Item.Format", rec.mode.width, rec.mode.height, rec.fps, rec.mode.format.c_str()));
    }

    obs_data_t *d = obs_data_create();
    obs_data_set_string(d, kReport, obs_module_text("Wizard.Running"));
    obs_source_update(f->self, d);
    obs_data_release(d);

    obs_weak_source_t *weak = f->weak;
    obs_weak_source_addref(weak);
    bool reopened = rec.found;
    int hz = mainsHz();
    workerPost([weak, id, name, path, undo, lines, fps, reopened, hz]() mutable {
        if (reopened)
            Sleep(kReopenWait);
        DeviceInfo before = query(name, path);
        if (before.found) {
            obs_data_t *cam = obs_data_create();
            writeControls(cam, before.controls);
            obs_data_set_obj(undo, "camera", cam);
            obs_data_release(cam);

            // 1. Let the automatic modes measure the room.
            std::vector<Setting> settle;
            const Control *pl = findControl(before.controls, "powerline");
            if (pl)
                settle.push_back(toSetting(*pl, hz == 60 ? 2 : 1, false));
            for (const char *k : {"exposure", "white_balance", "gain", "focus"})
                if (const Control *c = findControl(before.controls, k); c && c->canAuto)
                    settle.push_back(toSetting(*c, c->value, true));
            apply(name, path, settle);
            Sleep(kSettleWait);

            // 2. Lock what they found.
            DeviceInfo now = query(name, path);
            std::vector<Setting> lock;
            if (pl)
                lines.push_back(formatText("Wizard.Item.PowerLine", hz));
            long limit = exposureLimit(fps);
            if (const Control *c = findControl(now.controls, "exposure"); c && c->canManual) {
                // Many cheap cameras report their default while in auto, not the
                // real value; then use the longest time that fits a frame: most
                // light, least noise.
                long found = c->value == c->deflt ? limit : c->value;
                long v = std::clamp(std::min(found, limit), c->min, c->max);
                lock.push_back(toSetting(*c, v, false));
                lines.push_back(formatText("Wizard.Item.Exposure", v, (int)std::lround(std::pow(2.0, -v)),
                                           (int)std::lround(fps)));
            }
            if (const Control *c = findControl(now.controls, "white_balance"); c && c->canAuto && c->canManual) {
                lock.push_back(toSetting(*c, c->value, false));
                lines.push_back(formatText("Wizard.Item.WhiteBalance", c->value));
            }
            if (const Control *c = findControl(now.controls, "gain"); c && c->canAuto && c->canManual) {
                lock.push_back(toSetting(*c, c->value, false));
                lines.push_back(formatText("Wizard.Item.Gain", c->value, c->min, c->max));
            }
            if (const Control *c = findControl(now.controls, "focus"); c && c->canAuto && c->canManual) {
                lock.push_back(toSetting(*c, c->value, false));
                lines.push_back(obs_module_text("Wizard.Item.Focus"));
            }
            if (const Control *c = findControl(now.controls, "backlight"); c && c->canManual && c->value != c->min) {
                lock.push_back(toSetting(*c, c->min, false));
                lines.push_back(obs_module_text("Wizard.Item.Backlight"));
            }
            // Digital processing back to factory values: raised brightness and
            // sharpening are the usual source of grain.
            bool resetAny = false;
            for (const char *k : {"brightness", "contrast", "saturation", "hue", "sharpness", "gamma"})
                if (const Control *c = findControl(now.controls, k); c && c->canManual && c->value != c->deflt) {
                    lock.push_back(toSetting(*c, c->deflt, false));
                    resetAny = true;
                }
            if (resetAny)
                lines.push_back(obs_module_text("Wizard.Item.Processing"));
            std::string failedKeys;
            apply(name, path, lock, &failedKeys);
            if (!failedKeys.empty())
                lines.push_back(formatText("Wizard.Item.Rejected", failedKeys.c_str()));
            lines.push_back(obs_module_text("Wizard.Tip"));
        } else {
            lines.push_back(obs_module_text("CameraNotFound"));
        }

        obs_source_t *src = obs_weak_source_get_source(weak);
        obs_weak_source_release(weak);
        if (src) {
            std::string report = obs_module_text("Wizard.Done");
            for (const auto &l : lines)
                report += "\n• " + l;
            obs_data_t *out = obs_data_create();
            DeviceInfo after = query(name, path);
            if (after.found) {
                writeControls(out, after.controls);
                obs_data_set_string(out, kBound, id.c_str());
            }
            obs_data_set_obj(out, kUndo, undo);
            obs_data_set_string(out, kReport, report.c_str());
            obs_source_update(src, out);
            obs_data_release(out);
            obs_source_update_properties(src);
            blog(LOG_INFO, "[holiccam] '%s': wizard done (%zu steps)", obs_source_get_name(src), lines.size());
            obs_source_release(src);
        }
        obs_data_release(undo);
    });
    return true;
}

bool undoWizard(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    obs_data_t *s = obs_source_get_settings(f->self);
    obs_data_t *undo = obs_data_get_obj(s, kUndo);
    if (undo) {
        obs_data_t *prev = obs_data_get_obj(undo, "parent");
        obs_source_t *parent = obs_filter_get_parent(f->self);
        if (prev && parent) {
            obs_data_t *ps = obs_source_get_settings(parent);
            for (const char *k : kParentInts)
                obs_data_unset_user_value(ps, k); // keys not saved before were at their defaults
            obs_data_unset_user_value(ps, "resolution");
            obs_data_apply(ps, prev);
            obs_data_release(ps);
            obs_source_update(parent, nullptr);
        }
        obs_data_release(prev);
        obs_data_t *cam = obs_data_get_obj(undo, "camera");
        if (cam) {
            obs_data_apply(s, cam);
            obs_data_release(cam);
        }
        obs_data_release(undo);
    }
    obs_data_erase(s, kUndo);
    obs_data_erase(s, kReport);
    obs_data_release(s);
    obs_source_update(f->self, nullptr);
    return true;
}

void addWarning(obs_properties_t *props, const char *name, const std::string &text, enum obs_text_info_type type)
{
    obs_property_t *p = obs_properties_add_text(props, name, text.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_type(p, type);
    obs_property_text_set_info_word_wrap(p, true);
}

// ---- "Picture" group: the source's own format settings, edited from here ----
//
// These values belong to the Video Capture Device source and OBS saves them
// there. The filter only shows them ("img_*" keys mirror the source each time
// the properties open) and writes a change back to the source, so the two
// windows can never disagree.

struct Resolution {
    int width = 0, height = 0;
    double minFps = 0, maxFps = 0;
};

std::vector<Resolution> resolutions(const std::vector<VideoMode> &modes)
{
    std::vector<Resolution> out;
    for (const auto &m : modes) {
        if (m.format == "?" || m.format == "H264" || m.format == "HEVC" || m.format == "h264" || m.format == "hevc")
            continue; // compressed video OBS must decode; MJPEG and raw sizes only
        auto it = std::find_if(out.begin(), out.end(),
                               [&](const Resolution &r) { return r.width == m.width && r.height == m.height; });
        if (it == out.end())
            out.push_back({m.width, m.height, m.minFps, m.maxFps});
        else {
            it->minFps = std::min(it->minFps, m.minFps);
            it->maxFps = std::max(it->maxFps, m.maxFps);
        }
    }
    std::sort(out.begin(), out.end(), [](const Resolution &a, const Resolution &b) {
        return (long long)a.width * a.height > (long long)b.width * b.height;
    });
    return out;
}

// Common frame rates the camera can give at this size, fastest first.
std::vector<double> ratesFor(const Resolution &r)
{
    static const double common[] = {60, 50, 30, 25, 20, 15, 10, 5};
    std::vector<double> out;
    for (double fps : common)
        if (fps <= r.maxFps + 0.5 && fps >= r.minFps - 0.5)
            out.push_back(fps);
    if (out.empty() && r.maxFps > 0)
        out.push_back(std::round(r.maxFps));
    return out;
}

long long intervalOf(double fps)
{
    return std::llround(1e7 / fps);
}

std::string resText(int w, int h)
{
    char b[32];
    snprintf(b, sizeof(b), "%dx%d", w, h);
    return b;
}

// The rate to suggest for this size: the canvas rate, else half of it, else the fastest.
double suggestedRate(const std::vector<double> &rates)
{
    CanvasInfo cv = canvas();
    for (double want : {cv.fps, cv.fps / 2})
        for (double r : rates)
            if (std::fabs(r - want) < 0.5)
                return r;
    return rates.empty() ? 30 : rates.front();
}

const Resolution *findRes(const std::vector<Resolution> &rs, const std::string &text)
{
    for (const auto &r : rs)
        if (resText(r.width, r.height) == text)
            return &r;
    return nullptr;
}

void fillRates(obs_property_t *list, const Resolution *r)
{
    obs_property_list_clear(list);
    if (!r) {
        obs_property_set_enabled(list, false);
        return;
    }
    obs_property_set_enabled(list, true);
    auto rates = ratesFor(*r);
    double suggested = suggestedRate(rates);
    for (double fps : rates) {
        std::string label = formatText("Image.FpsItem", fps);
        if (fps == suggested)
            label += obs_module_text("Image.Suggested");
        obs_property_list_add_int(list, label.c_str(), intervalOf(fps));
    }
}

void updateParent(obs_source_t *parent, obs_data_t *d)
{
    obs_source_update(parent, d);
    blog(LOG_INFO, "[holiccam] '%s': picture settings changed from the filter", obs_source_get_name(parent));
}

bool resolutionChanged(void *priv, obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
    auto *f = static_cast<Filter *>(priv);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    if (!parent)
        return false;
    std::vector<Resolution> rs;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        rs = resolutions(f->modes);
    }
    std::string want = obs_data_get_string(s, "img_resolution");
    const Resolution *r = findRes(rs, want);
    fillRates(obs_properties_get(props, "img_fps"), r);

    obs_data_t *ps = obs_source_get_settings(parent);
    bool custom = obs_data_get_int(ps, "res_type") == 1;
    std::string now = custom ? obs_data_get_string(ps, "resolution") : "";
    long long nowInterval = obs_data_get_int(ps, "frame_interval");
    obs_data_release(ps);
    if (want == now)
        return true; // the dialog just opened: nothing to change

    obs_data_t *d = obs_data_create();
    if (!r) {
        obs_data_set_int(d, "res_type", 0); // the camera's own default
    } else {
        auto rates = ratesFor(*r);
        long long interval = intervalOf(suggestedRate(rates));
        for (double fps : rates) // keep the current rate when the new size allows it
            if (intervalOf(fps) == nowInterval)
                interval = nowInterval;
        obs_data_set_int(d, "res_type", 1);
        obs_data_set_string(d, "resolution", want.c_str());
        obs_data_set_int(d, "frame_interval", interval);
        obs_data_set_int(d, "video_format", 0); // let OBS pick the format that delivers it
        obs_data_set_int(s, "img_fps", interval);
    }
    updateParent(parent, d);
    obs_data_release(d);
    return true;
}

bool fpsChanged(void *priv, obs_properties_t *, obs_property_t *, obs_data_t *s)
{
    auto *f = static_cast<Filter *>(priv);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    long long want = obs_data_get_int(s, "img_fps");
    if (!parent || want <= 0)
        return false;
    obs_data_t *ps = obs_source_get_settings(parent);
    bool custom = obs_data_get_int(ps, "res_type") == 1;
    long long now = obs_data_get_int(ps, "frame_interval");
    obs_data_release(ps);
    if (!custom || want == now)
        return false;
    obs_data_t *d = obs_data_create();
    obs_data_set_int(d, "frame_interval", want);
    obs_data_set_int(d, "video_format", 0);
    updateParent(parent, d);
    obs_data_release(d);
    return false;
}

// Plain source settings shown as they are: copy a change straight to the source.
bool mirroredChanged(void *priv, obs_properties_t *, obs_property_t *p, obs_data_t *s)
{
    auto *f = static_cast<Filter *>(priv);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    if (!parent)
        return false;
    std::string key = obs_property_name(p);
    std::string target = key.substr(strlen("img_"));
    obs_data_t *ps = obs_source_get_settings(parent);
    bool changed = false;
    obs_data_t *d = obs_data_create();
    if (obs_property_get_type(p) == OBS_PROPERTY_BOOL) {
        bool v = obs_data_get_bool(s, key.c_str());
        changed = v != obs_data_get_bool(ps, target.c_str());
        obs_data_set_bool(d, target.c_str(), v);
    } else {
        std::string v = obs_data_get_string(s, key.c_str());
        changed = v != obs_data_get_string(ps, target.c_str());
        obs_data_set_string(d, target.c_str(), v.c_str());
    }
    obs_data_release(ps);
    if (changed)
        updateParent(parent, d);
    obs_data_release(d);
    return false;
}

bool deinterlaceChanged(void *priv, obs_properties_t *, obs_property_t *, obs_data_t *s)
{
    auto *f = static_cast<Filter *>(priv);
    obs_source_t *parent = obs_filter_get_parent(f->self);
    auto want = (enum obs_deinterlace_mode)obs_data_get_int(s, "img_deinterlace");
    if (parent && want != obs_source_get_deinterlace_mode(parent))
        obs_source_set_deinterlace_mode(parent, want);
    return false;
}

void addImageGroup(obs_properties_t *props, Filter *f, obs_source_t *parent, obs_data_t *s,
                   const std::vector<VideoMode> &modes)
{
    // Mirror the source's current values into this dialog.
    obs_data_t *ps = obs_source_get_settings(parent);
    bool custom = obs_data_get_int(ps, "res_type") == 1;
    std::string res = custom ? obs_data_get_string(ps, "resolution") : "";
    obs_data_set_string(s, "img_resolution", res.c_str());
    obs_data_set_int(s, "img_fps", obs_data_get_int(ps, "frame_interval"));
    obs_data_set_string(s, "img_color_range", obs_data_get_string(ps, "color_range"));
    obs_data_set_string(s, "img_color_space", obs_data_get_string(ps, "color_space"));
    obs_data_set_bool(s, "img_flip_vertically", obs_data_get_bool(ps, "flip_vertically"));
    obs_data_set_bool(s, "img_deactivate_when_not_showing", obs_data_get_bool(ps, "deactivate_when_not_showing"));
    obs_data_set_bool(s, "img_hw_decode", obs_data_get_bool(ps, "hw_decode"));
    obs_data_set_int(s, "img_deinterlace", obs_source_get_deinterlace_mode(parent));
    obs_data_release(ps);

    obs_properties_t *g = obs_properties_create();
    std::vector<Resolution> rs = resolutions(modes);
    ModeChoice rec = recommendMode(modes, canvas().fps, canvas().height);

    obs_property_t *p = obs_properties_add_list(g, "img_resolution", obs_module_text("Image.Resolution"),
                                                OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    uint32_t w = obs_source_get_width(parent), h = obs_source_get_height(parent);
    std::string def = obs_module_text("Image.CameraDefault");
    if (!custom && w && h)
        def += " (" + resText((int)w, (int)h) + ")";
    obs_property_list_add_string(p, def.c_str(), "");
    for (const auto &r : rs) {
        std::string label = formatText("Image.ResItem", r.width, r.height, r.maxFps);
        if (rec.found && rec.mode.width == r.width && rec.mode.height == r.height)
            label += obs_module_text("Image.Suggested");
        obs_property_list_add_string(p, label.c_str(), resText(r.width, r.height).c_str());
    }
    if (!res.empty() && !findRes(rs, res)) // a size typed by hand in the source
        obs_property_list_add_string(p, res.c_str(), res.c_str());
    describe(p, "Image.Resolution");
    obs_property_set_modified_callback2(p, resolutionChanged, f);

    p = obs_properties_add_list(g, "img_fps", obs_module_text("Image.Fps"), OBS_COMBO_TYPE_LIST,
                                OBS_COMBO_FORMAT_INT);
    fillRates(p, custom ? findRes(rs, res) : nullptr);
    describe(p, "Image.Fps");
    obs_property_set_modified_callback2(p, fpsChanged, f);

    p = obs_properties_add_list(g, "img_color_range", obs_module_text("Image.ColorRange"), OBS_COMBO_TYPE_LIST,
                                OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(p, obs_module_text("Image.Default"), "default");
    obs_property_list_add_string(p, obs_module_text("Image.Range.Partial"), "partial");
    obs_property_list_add_string(p, obs_module_text("Image.Range.Full"), "full");
    describe(p, "Image.ColorRange");
    obs_property_set_modified_callback2(p, mirroredChanged, f);

    p = obs_properties_add_list(g, "img_color_space", obs_module_text("Image.ColorSpace"), OBS_COMBO_TYPE_LIST,
                                OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(p, obs_module_text("Image.Default"), "default");
    obs_property_list_add_string(p, "Rec. 709", "709");
    obs_property_list_add_string(p, "Rec. 601", "601");
    obs_property_list_add_string(p, "Rec. 2100 (PQ)", "2100PQ");
    obs_property_list_add_string(p, "Rec. 2100 (HLG)", "2100HLG");
    describe(p, "Image.ColorSpace");
    obs_property_set_modified_callback2(p, mirroredChanged, f);

    p = obs_properties_add_list(g, "img_deinterlace", obs_module_text("Image.Deinterlace"), OBS_COMBO_TYPE_LIST,
                                OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(p, obs_module_text("Image.Deinterlace.Off"), OBS_DEINTERLACE_MODE_DISABLE);
    obs_property_list_add_int(p, "Yadif", OBS_DEINTERLACE_MODE_YADIF);
    obs_property_list_add_int(p, "Yadif 2x", OBS_DEINTERLACE_MODE_YADIF_2X);
    obs_property_list_add_int(p, "Linear", OBS_DEINTERLACE_MODE_LINEAR);
    obs_property_list_add_int(p, "Blend", OBS_DEINTERLACE_MODE_BLEND);
    obs_property_list_add_int(p, "Discard", OBS_DEINTERLACE_MODE_DISCARD);
    describe(p, "Image.Deinterlace");
    obs_property_set_modified_callback2(p, deinterlaceChanged, f);

    p = obs_properties_add_bool(g, "img_flip_vertically", obs_module_text("Image.Flip"));
    obs_property_set_modified_callback2(p, mirroredChanged, f);
    p = obs_properties_add_bool(g, "img_hw_decode", obs_module_text("Image.HwDecode"));
    describe(p, "Image.HwDecode");
    obs_property_set_modified_callback2(p, mirroredChanged, f);
    p = obs_properties_add_bool(g, "img_deactivate_when_not_showing", obs_module_text("Image.Deactivate"));
    describe(p, "Image.Deactivate");
    obs_property_set_modified_callback2(p, mirroredChanged, f);

    obs_properties_add_group(props, "image", obs_module_text("Group.Image"), OBS_GROUP_NORMAL, g);
}

// ---- Presets: three snapshots of the camera settings, one click each -------
//
// Slot N keeps "preset_N_name" and "preset_N_values" (the same keys as the
// filter's own settings). A transition walks every number from the current
// value to the preset's in small steps, so a change during a stream drifts
// instead of jumping. Auto modes and anti-flicker switch at the start (to
// manual) or at the end (to auto). Clicking a preset always works; the
// optional sun automation only acts when sunrise or sunset passes.

std::string slotKey(int slot, const char *what)
{
    char k[32];
    snprintf(k, sizeof(k), "preset_%d_%s", slot + 1, what);
    return k;
}

std::string presetName(obs_data_t *s, int slot)
{
    return obs_data_get_string(s, slotKey(slot, "name").c_str());
}

bool presetSaved(obs_data_t *s, int slot)
{
    return obs_data_has_user_value(s, slotKey(slot, "values").c_str());
}

void refreshHotkeyNames(Filter *f, obs_data_t *s)
{
    for (int i = 0; i < kPresetSlots; ++i)
        if (f->hotkeys[i] != OBS_INVALID_HOTKEY_ID)
            obs_hotkey_set_description(f->hotkeys[i],
                                       formatText("Hotkey.Preset", presetName(s, i).c_str()).c_str());
}

void startPreset(Filter *f, int slot, const char *why)
{
    obs_data_t *s = obs_source_get_settings(f->self);
    if (slot < 0 || slot >= kPresetSlots || !presetSaved(s, slot)) {
        obs_data_release(s);
        return;
    }
    obs_data_t *values = obs_data_get_obj(s, slotKey(slot, "values").c_str());
    std::string name = presetName(s, slot);
    float duration = (float)obs_data_get_int(s, "transition_s");

    std::vector<Filter::Step> steps;
    obs_data_t *now = obs_data_create(); // what changes at the start
    for (const auto &def : allControls()) {
        std::string ak = autoKey(def.key);
        bool hasAuto = obs_data_has_user_value(values, ak.c_str());
        bool targetAuto = hasAuto && obs_data_get_bool(values, ak.c_str());
        if (hasAuto && !targetAuto && obs_data_get_bool(s, ak.c_str()))
            obs_data_set_bool(now, ak.c_str(), false);
        if (!obs_data_has_user_value(values, def.key))
            continue;
        long to = (long)obs_data_get_int(values, def.key);
        long from = (long)obs_data_get_int(s, def.key);
        if (def.group == Group::PowerLine)
            obs_data_set_int(now, def.key, to);
        else if (!targetAuto && from != to)
            steps.push_back({def.key, from, to});
    }
    obs_data_release(s);

    // A click wants to see the change now; hotkeys and the sun drift smoothly.
    if (duration <= 0 || steps.empty() || strcmp(why, "button") == 0) {
        obs_source_update(f->self, values);
        obs_data_release(values);
        obs_data_release(now);
        std::lock_guard<std::mutex> lock(f->mtx);
        f->steps.clear();
        if (f->target) {
            obs_data_release(f->target);
            f->target = nullptr;
        }
    } else {
        obs_source_update(f->self, now);
        obs_data_release(now);
        std::lock_guard<std::mutex> lock(f->mtx);
        if (f->target)
            obs_data_release(f->target);
        f->target = values;
        f->steps = std::move(steps);
        f->transElapsed = 0;
        f->transDuration = duration;
        f->sinceStep = kStepInterval;
    }
    blog(LOG_INFO, "[holiccam] '%s': preset '%s' (%s, %.0f s)", obs_source_get_name(f->self), name.c_str(), why,
         duration);
}

// Called every frame: writes the next step of a running transition.
void tickTransition(Filter *f, float seconds)
{
    obs_data_t *d = nullptr;
    obs_data_t *finalValues = nullptr;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        if (!f->target)
            return;
        f->transElapsed += seconds;
        f->sinceStep += seconds;
        if (f->transElapsed >= f->transDuration) {
            finalValues = f->target;
            f->target = nullptr;
            f->steps.clear();
        } else if (f->sinceStep >= kStepInterval) {
            f->sinceStep = 0;
            float t = f->transElapsed / f->transDuration;
            d = obs_data_create();
            for (const auto &st : f->steps)
                obs_data_set_int(d, st.key.c_str(), std::lround(st.from + (st.to - st.from) * (double)t));
        }
    }
    if (d) {
        obs_source_update(f->self, d);
        obs_data_release(d);
    }
    if (finalValues) {
        obs_source_update(f->self, finalValues);
        obs_data_release(finalValues);
    }
}

void presetHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *, bool pressed)
{
    auto *f = static_cast<Filter *>(data);
    if (!pressed)
        return;
    for (int i = 0; i < kPresetSlots; ++i)
        if (f->hotkeys[i] == id)
            startPreset(f, i, "hotkey");
}

// Every few seconds, when the sun automation is on: once sunrise or sunset
// (plus its offset) passes, start that event's preset. The first check after
// OBS starts applies the event that passed last, so an evening start gets the
// evening preset. A preset clicked by hand stays until the next event.
// Coordinates pasted from a map: kept only to one decimal (about 10 km, under a
// minute of sun time), so the scene file never holds a home address.
bool coordsChanged(obs_properties_t *, obs_property_t *, obs_data_t *settings)
{
    double lat = 0, lon = 0;
    const char *text = obs_data_get_string(settings, "sun_coords");
    if (!parseCoords(text, lat, lon))
        return false;
    char rounded[48];
    snprintf(rounded, sizeof(rounded), "%.1f, %.1f", lat, lon);
    if (strcmp(rounded, text) != 0)
        obs_data_set_string(settings, "sun_coords", rounded);
    return true; // refresh the sunrise/sunset line
}

void tickSchedule(Filter *f, float seconds)
{
    f->sinceSchedule += seconds;
    if (f->sinceSchedule < kScheduleInterval)
        return;
    f->sinceSchedule = 0;

    obs_data_t *s = obs_source_get_settings(f->self);
    int rise = 0, set = 0;
    if (!obs_data_get_bool(s, "sun_auto") || !sunToday(rise, set, obs_data_get_string(s, "sun_coords"))) {
        f->lastMinute = -1;
        obs_data_release(s);
        return;
    }
    struct Event {
        int minute;
        int slot;
    } events[] = {
        {((rise + (int)obs_data_get_int(s, "sun_rise_offset")) % 1440 + 1440) % 1440,
         (int)obs_data_get_int(s, "sun_rise_preset")},
        {((set + (int)obs_data_get_int(s, "sun_set_offset")) % 1440 + 1440) % 1440,
         (int)obs_data_get_int(s, "sun_set_preset")},
    };
    obs_data_release(s);

    int now = nowMinute();
    int last = f->lastMinute;
    int fireSlot = -1, fireAge = 1441;
    for (const auto &e : events) {
        int age = ((now - e.minute) % 1440 + 1440) % 1440; // minutes since it last passed
        bool passed = last < 0 || (now != last && age < ((now - last) % 1440 + 1440) % 1440);
        if (passed && age < fireAge) {
            fireAge = age;
            fireSlot = e.slot;
        }
    }
    f->lastMinute = now;
    if (fireSlot >= 0)
        startPreset(f, fireSlot, "sun");
}

template <int Slot> bool presetApplyButton(obs_properties_t *, obs_property_t *, void *data)
{
    startPreset(static_cast<Filter *>(data), Slot, "button");
    return false;
}

template <int Slot> bool presetSaveButton(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    obs_data_t *s = obs_source_get_settings(f->self);
    obs_data_t *values = obs_data_create();
    for (const auto &def : allControls()) {
        if (obs_data_has_user_value(s, def.key))
            obs_data_set_int(values, def.key, obs_data_get_int(s, def.key));
        std::string ak = autoKey(def.key);
        if (obs_data_has_user_value(s, ak.c_str()))
            obs_data_set_bool(values, ak.c_str(), obs_data_get_bool(s, ak.c_str()));
    }
    obs_data_release(s);
    obs_data_t *d = obs_data_create();
    obs_data_set_obj(d, slotKey(Slot, "values").c_str(), values);
    obs_source_update(f->self, d);
    obs_data_release(d);
    obs_data_release(values);
    return true;
}

constexpr obs_property_clicked_t kApplyButtons[] = {presetApplyButton<0>, presetApplyButton<1>, presetApplyButton<2>};
constexpr obs_property_clicked_t kSaveButtons[] = {presetSaveButton<0>, presetSaveButton<1>, presetSaveButton<2>};
static_assert(sizeof(kApplyButtons) / sizeof(kApplyButtons[0]) == kPresetSlots, "one button per slot");

// OBS groups cannot fold; a ticked/unticked checkable group stays full size.
// Hiding the content of an unticked group gives a header-only, folded look.
void setGroupContentVisible(obs_property_t *group, bool visible)
{
    obs_properties_t *content = obs_property_group_content(group);
    for (obs_property_t *p = obs_properties_first(content); p; obs_property_next(&p))
        obs_property_set_visible(p, visible);
}

bool foldGroup(obs_properties_t *, obs_property_t *group, obs_data_t *s)
{
    setGroupContentVisible(group, obs_data_get_bool(s, obs_property_name(group)));
    return true;
}

// ---- Starter presets ----------------------------------------------------------
//
// Templates are rules, not numbers: every camera has its own slider ranges, so
// each rule is worked out for the camera at hand (Kelvin values are the same on
// every camera; exposure follows the frame rate; gain is a share of its range).
// Picture processing (brightness, contrast...) goes back to factory values.

enum Template { TDay, TEvening, TDark, TLed, TBacklit, TCount };
const char *const kTemplateText[TCount] = {"Template.Day", "Template.Evening", "Template.Dark", "Template.Led",
                                           "Template.Backlit"};
const char *const kTemplateName[TCount] = {"Template.Day.Name", "Template.Evening.Name", "Template.Dark.Name",
                                           "Template.Led.Name", "Template.Backlit.Name"};

obs_data_t *templateValues(int t, const std::vector<Control> &cs, double fps)
{
    obs_data_t *v = obs_data_create();
    auto set = [&](const char *key, long value, bool isAuto) {
        const Control *c = findControl(cs, key);
        if (!c)
            return;
        if (isAuto && !c->canAuto)
            isAuto = false;
        if (!isAuto && !c->canManual)
            return;
        long val = std::clamp(value, c->min, c->max);
        val = c->min + ((val - c->min) / c->step) * c->step;
        obs_data_set_int(v, key, val);
        if (c->canAuto)
            obs_data_set_bool(v, autoKey(key).c_str(), isAuto);
    };
    auto share = [&](const char *key, double p) -> long {
        const Control *c = findControl(cs, key);
        return c ? c->min + std::lround(p * (c->max - c->min)) : 0;
    };
    auto deflt = [&](const char *key) -> long {
        const Control *c = findControl(cs, key);
        return c ? c->deflt : 0;
    };
    auto gainAutoOr = [&](double p) {
        const Control *c = findControl(cs, "gain");
        if (c)
            set("gain", share("gain", p), c->canAuto);
    };

    if (findControl(cs, "powerline"))
        obs_data_set_int(v, "powerline", mainsHz() == 60 ? 2 : 1);
    for (const char *k : {"brightness", "contrast", "saturation", "hue", "sharpness", "gamma"})
        set(k, deflt(k), false);
    set("backlight", share("backlight", 0), false);
    long lim = exposureLimit(fps);

    switch (t) {
    case TDay: // daylight from a window: changes all day, so exposure and gain follow it
        set("exposure", lim, true);
        gainAutoOr(0);
        set("white_balance", 5500, false);
        break;
    case TEvening: // warm lamp: steady, so everything locked
        set("exposure", lim, false);
        gainAutoOr(0.25);
        set("white_balance", 3200, false);
        break;
    case TDark: // little light: longest exposure, more gain, lifted mid-tones, less sharpening (less grain)
        set("exposure", lim, false);
        gainAutoOr(0.5);
        set("white_balance", 3800, false);
        set("gamma", deflt("gamma") + std::lround(0.15 * (share("gamma", 1) - share("gamma", 0))), false);
        if (const Control *c = findControl(cs, "sharpness"))
            set("sharpness", deflt("sharpness") - std::max(c->step, (c->max - c->min) / 5), false);
        break;
    case TLed: // LED key light: plenty of light, so the cleanest picture
        set("exposure", lim - 1, false);
        set("gain", share("gain", 0), false);
        set("white_balance", 5000, false);
        break;
    case TBacklit: // bright window behind you: let the camera meter the face
        set("exposure", lim, true);
        gainAutoOr(0);
        set("white_balance", 5000, true);
        if (const Control *c = findControl(cs, "backlight"))
            set("backlight", c->max <= 1 ? c->max : c->min + (c->max - c->min) / 2, false);
        break;
    }
    return v;
}

void putTemplate(obs_data_t *out, int slot, int t, const std::vector<Control> &cs, double fps)
{
    obs_data_t *v = templateValues(t, cs, fps);
    obs_data_set_obj(out, slotKey(slot, "values").c_str(), v);
    obs_data_set_string(out, slotKey(slot, "name").c_str(), obs_module_text(kTemplateName[t]));
    obs_data_release(v);
}

void fillStarterPresets(obs_source_t *src, obs_data_t *out, const std::vector<Control> &controls)
{
    if (controls.empty())
        return;
    obs_data_t *s = obs_source_get_settings(src);
    bool any = false;
    for (int i = 0; i < kPresetSlots; ++i)
        any |= presetSaved(s, i);
    obs_data_release(s);
    if (any)
        return; // never overwrite presets the user already has
    obs_source_t *parent = obs_filter_get_parent(src);
    double fps = parent ? sourceFps(parent) : 30.0;
    const int starter[kPresetSlots] = {TDay, TEvening, TDark};
    for (int i = 0; i < kPresetSlots; ++i)
        putTemplate(out, i, starter[i], controls, fps);
}

bool insertTemplate(obs_properties_t *, obs_property_t *, void *data)
{
    auto *f = static_cast<Filter *>(data);
    std::vector<Control> controls;
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        controls = f->lastControls;
    }
    if (controls.empty())
        return false;
    obs_source_t *parent = obs_filter_get_parent(f->self);
    obs_data_t *s = obs_source_get_settings(f->self);
    int t = (int)obs_data_get_int(s, "template_pick");
    int slot = (int)obs_data_get_int(s, "template_slot");
    obs_data_release(s);
    if (t < 0 || t >= TCount || slot < 0 || slot >= kPresetSlots)
        return false;
    obs_data_t *d = obs_data_create();
    putTemplate(d, slot, t, controls, parent ? sourceFps(parent) : 30.0);
    obs_source_update(f->self, d);
    obs_data_release(d);
    return true;
}

// Everything needed to help someone remotely, written to the OBS log once per
// camera: the user sends the log link (Help -> Log Files -> Upload Current).
void logCameraReport(obs_source_t *src, const DeviceInfo &info)
{
    auto utf8 = [](const std::wstring &w) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        std::string out(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), n, nullptr, nullptr);
        return out;
    };
    std::string name = utf8(info.name);
    std::string vidpid = "?";
    std::wstring p = info.path;
    for (auto &c : p)
        c = (wchar_t)towlower(c);
    size_t v = p.find(L"vid_"), q = p.find(L"pid_");
    if (v != std::wstring::npos && q != std::wstring::npos && v + 8 <= p.size() && q + 8 <= p.size())
        vidpid = utf8(p.substr(v + 4, 4)) + ":" + utf8(p.substr(q + 4, 4));
    blog(LOG_INFO, "[holiccam] camera report for '%s': %s (%s), %zu controls", obs_source_get_name(src), name.c_str(),
         vidpid.c_str(), info.controls.size());
    for (const auto &c : info.controls)
        blog(LOG_INFO, "[holiccam]   %-14s %6ld  range %ld..%ld step %ld default %ld  %s%s", c.def.key, c.value, c.min,
             c.max, c.step, c.deflt, c.canAuto ? "auto+" : "", c.canManual ? "manual" : "");
    for (const auto &m : resolutions(listModes(info.name, info.path)))
        blog(LOG_INFO, "[holiccam]   mode %dx%d %.0f-%.0f fps", m.width, m.height, m.minFps, m.maxFps);
    for (const auto &app : vendorAppsRunning())
        blog(LOG_INFO, "[holiccam]   running: %s", app.c_str());
    if (behindExternalHub(info.path))
        blog(LOG_INFO, "[holiccam]   connected through a USB hub");
}

void addPresetGroups(obs_properties_t *props, Filter *f, obs_data_t *s)
{
    // Quick switching: one button per preset.
    obs_properties_t *g = obs_properties_create();
    for (int i = 0; i < kPresetSlots; ++i) {
        std::string label = presetSaved(s, i) ? formatText("Preset.Go", presetName(s, i).c_str())
                                              : formatText("Preset.Empty", presetName(s, i).c_str());
        obs_property_t *b = obs_properties_add_button2(g, slotKey(i, "go").c_str(), label.c_str(), kApplyButtons[i], f);
        obs_property_set_enabled(b, presetSaved(s, i));
    }
    obs_property_t *p = obs_properties_add_int_slider(g, "transition_s", obs_module_text("Preset.Transition"), 0, 600, 5);
    obs_property_int_set_suffix(p, " s");
    describe(p, "Preset.Transition");
    obs_property_t *info =
        obs_properties_add_text(g, "preset_hotkeys_info", obs_module_text("Preset.Hotkeys"), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(info, true);
    obs_properties_add_group(props, "presets_group", obs_module_text("Group.Presets"), OBS_GROUP_NORMAL, g);

    // Saving: name and "save current picture" per preset.
    obs_properties_t *sg = obs_properties_create();
    for (int i = 0; i < kPresetSlots; ++i) {
        std::string nameLabel = formatText("Preset.NameN", i + 1);
        obs_properties_add_text(sg, slotKey(i, "name").c_str(), nameLabel.c_str(), OBS_TEXT_DEFAULT);
        obs_properties_add_button2(sg, slotKey(i, "save").c_str(),
                                   formatText("Preset.SaveN", presetName(s, i).c_str()).c_str(), kSaveButtons[i], f);
    }
    obs_property_t *tl = obs_properties_add_list(sg, "template_pick", obs_module_text("Template.Pick"),
                                                 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    for (int t = 0; t < TCount; ++t)
        obs_property_list_add_int(tl, obs_module_text(kTemplateText[t]), t);
    describe(tl, "Template.Pick");
    obs_property_t *ts = obs_properties_add_list(sg, "template_slot", obs_module_text("Template.Slot"),
                                                 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
    for (int i = 0; i < kPresetSlots; ++i)
        obs_property_list_add_int(ts, formatText("Preset.Item", i + 1, presetName(s, i).c_str()).c_str(), i);
    obs_properties_add_button2(sg, "template_insert", obs_module_text("Template.Insert"), insertTemplate, f);
    obs_property_t *saveGroup = obs_properties_add_group(props, "presets_edit", obs_module_text("Group.PresetsSave"),
                                                         OBS_GROUP_CHECKABLE, sg);
    obs_property_set_modified_callback(saveGroup, foldGroup);
    setGroupContentVisible(saveGroup, obs_data_get_bool(s, "presets_edit"));

    // Optional: switch by the sun. Off unless the user ticks it.
    obs_properties_t *ag = obs_properties_create();
    obs_property_t *coords = obs_properties_add_text(ag, "sun_coords", obs_module_text("Sun.Coords"), OBS_TEXT_DEFAULT);
    describe(coords, "Sun.Coords");
    obs_property_set_modified_callback(coords, coordsChanged);
    obs_property_t *how = obs_properties_add_text(ag, "sun_coords_help", obs_module_text("Sun.CoordsHelp"), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(how, true);
    int rise = 0, set = 0;
    bool here = false;
    std::string sunText =
        sunToday(rise, set, obs_data_get_string(s, "sun_coords"), &here)
            ? formatText(here ? "Sun.TodayHere" : "Sun.Today", rise / 60, rise % 60, set / 60, set % 60)
            : std::string(obs_module_text("Sun.Unknown"));
    obs_property_t *sun = obs_properties_add_text(ag, "sun_info", sunText.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(sun, true);
    for (const char *which : {"rise", "set"}) {
        std::string key = std::string("sun_") + which + "_preset";
        obs_property_t *list = obs_properties_add_list(
            ag, key.c_str(), obs_module_text(strcmp(which, "rise") == 0 ? "Sun.AtRise" : "Sun.AtSet"),
            OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
        for (int i = 0; i < kPresetSlots; ++i)
            obs_property_list_add_int(list, presetName(s, i).c_str(), i);
        key = std::string("sun_") + which + "_offset";
        obs_property_t *o = obs_properties_add_int(ag, key.c_str(), obs_module_text("Sun.Offset"), -240, 240, 5);
        obs_property_int_set_suffix(o, " min");
        describe(o, "Sun.Offset");
    }
    obs_property_t *manual = obs_properties_add_text(ag, "sun_manual_info", obs_module_text("Sun.Manual"), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(manual, true);
    obs_property_t *sunGroup =
        obs_properties_add_group(props, "sun_auto", obs_module_text("Group.SunAuto"), OBS_GROUP_CHECKABLE, ag);
    obs_property_set_modified_callback(sunGroup, foldGroup);
    setGroupContentVisible(sunGroup, obs_data_get_bool(s, "sun_auto"));
}

bool noop(obs_properties_t *, obs_property_t *, void *)
{
    return false;
}

void addUrlButton(obs_properties_t *props, const char *name, const char *text, const std::string &url)
{
    obs_property_t *b = obs_properties_add_button2(props, name, text, noop, nullptr);
    obs_property_button_set_type(b, OBS_BUTTON_URL);
    obs_property_button_set_url(b, const_cast<char *>(url.c_str()));
}

// Family rule: no update news while the user is live or recording.
bool outputBusy()
{
    bool busy = false;
    obs_enum_outputs(
        [](void *param, obs_output_t *out) {
            if (obs_output_active(out) && strcmp(obs_output_get_id(out), "virtualcam_output") != 0)
                *static_cast<bool *>(param) = true;
            return true;
        },
        &busy);
    return busy;
}

bool dismissUpdate(obs_properties_t *, obs_property_t *, void *)
{
    updatesDismiss(updatesState().latest);
    return false; // the update module refreshes every open dialog
}

bool checkUpdatesNow(obs_properties_t *, obs_property_t *, void *)
{
    updatesCheckNow();
    return false;
}

bool dailyChanged(obs_properties_t *, obs_property_t *, obs_data_t *s)
{
    updatesSetDaily(obs_data_get_bool(s, "update_daily"));
    return false;
}

bool updateShown(const UpdateState &st)
{
    return !st.latest.empty() && st.latest != st.dismissed;
}

// A new version: a notice at the top of the dialog, never a popup.
void addUpdateNotice(obs_properties_t *props)
{
    UpdateState st = updatesState();
    if (!updateShown(st) || outputBusy())
        return;
    addWarning(props, "update_notice", formatText("Update.Available", st.latest.c_str()), OBS_TEXT_INFO_NORMAL);
    addUrlButton(props, "update_download", obs_module_text("Update.Download"), st.downloadUrl);
    addUrlButton(props, "update_whats_new", obs_module_text("Update.WhatsNew"), st.pageUrl);
    obs_properties_add_button2(props, "update_dismiss", obs_module_text("Update.Dismiss"), dismissUpdate, nullptr);
}

std::string checkTime(long long at)
{
    time_t t = (time_t)at;
    tm local = {};
    localtime_s(&local, &t);
    char buf[32];
    strftime(buf, sizeof(buf), "%d.%m.%Y %H:%M", &local);
    return buf;
}

// Footer: "Holicam <version> · by Opeh"; unfolds into About.
void addAbout(obs_properties_t *props, obs_source_t *self)
{
    UpdateState st = updatesState();
    obs_data_t *s = obs_source_get_settings(self);
    obs_data_set_bool(s, "update_daily", st.daily); // shared by all filters, kept in the plugin config

    obs_properties_t *g = obs_properties_create();
    obs_properties_add_text(g, "about_info", formatText("About.Info", HOLICCAM_VERSION).c_str(), OBS_TEXT_INFO);
    std::string status;
    if (st.checking)
        status = obs_module_text("About.Checking");
    else if (!st.latest.empty())
        status = formatText("About.Available", st.latest.c_str(), checkTime(st.checkedAt).c_str());
    else if (st.failed)
        status = obs_module_text("About.Failed");
    else if (st.checked)
        status = formatText("About.UpToDate", checkTime(st.checkedAt).c_str());
    else
        status = obs_module_text("About.Never");
    obs_property_t *sp = obs_properties_add_text(g, "about_status", status.c_str(), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(sp, true);
    obs_property_t *daily = obs_properties_add_bool(g, "update_daily", obs_module_text("About.Daily"));
    obs_property_set_modified_callback(daily, dailyChanged);
    obs_properties_add_button2(g, "update_check", obs_module_text("About.CheckNow"), checkUpdatesNow, nullptr);
    addUrlButton(g, "about_source", obs_module_text("About.Source"), kRepoUrl);
    obs_property_t *pv = obs_properties_add_text(g, "about_privacy", obs_module_text("About.Privacy"), OBS_TEXT_INFO);
    obs_property_text_set_info_word_wrap(pv, true);

    std::string title = st.latest.empty() ? formatText("About.Footer", HOLICCAM_VERSION)
                                          : formatText("About.FooterNew", HOLICCAM_VERSION, st.latest.c_str());
    obs_property_t *group = obs_properties_add_group(props, "about_open", title.c_str(), OBS_GROUP_CHECKABLE, g);
    obs_property_set_modified_callback(group, foldGroup);
    setGroupContentVisible(group, obs_data_get_bool(s, "about_open"));
    obs_data_release(s);
}

void addCameraProperties(obs_properties_t *props, Filter *f);

obs_properties_t *getProperties(void *data)
{
    auto *f = static_cast<Filter *>(data);
    obs_properties_t *props = obs_properties_create();
    addUpdateNotice(props);
    addCameraProperties(props, f);
    addAbout(props, f->self);
    return props;
}

void addCameraProperties(obs_properties_t *props, Filter *f)
{

    std::string id = parentDeviceId(f->self);
    std::wstring name, path;
    if (id.empty() || !parseObsDeviceId(id.c_str(), name, path)) {
        obs_properties_add_text(props, "info", obs_module_text("NotACamera"), OBS_TEXT_INFO);
        return;
    }

    DeviceInfo info = query(name, path);
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        f->lastControls = info.controls;
    }
    if (!info.found) {
        obs_properties_add_text(props, "info", obs_module_text("CameraNotFound"), OBS_TEXT_INFO);
        return;
    }
    obs_source_t *parent = obs_filter_get_parent(f->self);
    std::vector<VideoMode> modes = listModes(name, path);
    {
        std::lock_guard<std::mutex> lock(f->mtx);
        f->modes = modes;
    }
    bool hasControls = !info.controls.empty();
    if (hasControls) {
        // Filters added before starter presets existed: fill their empty slots now.
        obs_data_t *starter = obs_data_create();
        fillStarterPresets(f->self, starter, info.controls);
        obs_data_item_t *first = obs_data_first(starter);
        if (first) {
            obs_data_item_release(&first);
            obs_source_update(f->self, starter);
            blog(LOG_INFO, "[holiccam] '%s': starter presets added", obs_source_get_name(f->self));
        }
        obs_data_release(starter);
    }
    obs_data_t *s = obs_source_get_settings(f->self);

    // Wizard result and the checks that need the user's attention come first.
    std::string report = obs_data_get_string(s, kReport);
    if (!report.empty())
        addWarning(props, "wizard_report_text", report, OBS_TEXT_INFO_NORMAL); // name differs from the settings key, else OBS shows it twice in two columns
    for (const auto &app : vendorAppsRunning())
        addWarning(props, ("warn_app_" + app).c_str(), formatText("Warn.VendorApp", app.c_str()),
                   OBS_TEXT_INFO_WARNING);
    if (behindExternalHub(info.path))
        addWarning(props, "warn_hub", obs_module_text("Warn.Hub"), OBS_TEXT_INFO_WARNING);
    if (parent) {
        ModeChoice rec = betterMode(parent, modes);
        if (rec.found) {
            addWarning(props, "warn_format",
                       formatText("Warn.Format", obs_source_get_width(parent), obs_source_get_height(parent),
                                  rec.mode.width, rec.mode.height, rec.fps, rec.mode.format.c_str()),
                       OBS_TEXT_INFO_WARNING);
            obs_properties_add_button2(props, "apply_format", obs_module_text("Format.Apply"), applyFormat, f);
        }
        // Cameras on HDMI often send 1080i; a capture card shows it as combing.
        if (!hasControls && obs_source_get_height(parent) == 1080 &&
            obs_source_get_deinterlace_mode(parent) == OBS_DEINTERLACE_MODE_DISABLE)
            addWarning(props, "hint_interlace", obs_module_text("Hint.Interlace"), OBS_TEXT_INFO_NORMAL);
    }
    if (hasControls) {
        obs_property_t *wiz =
            obs_properties_add_button2(props, "wizard", obs_module_text("Wizard.Run"), runWizard, f);
        obs_property_set_long_description(wiz, obs_module_text("Wizard.Desc"));
    }
    if (obs_data_has_user_value(s, kUndo))
        obs_properties_add_button2(props, "wizard_undo", obs_module_text("Wizard.Undo"), undoWizard, f);

    if (parent)
        addImageGroup(props, f, parent, s, modes);

    if (!hasControls) {
        // HDMI capture and virtual cameras: picture settings live in the camera itself.
        obs_property_t *p = obs_properties_add_text(props, "info",
                                                    obs_module_text(isUsbCamera(info.path) ? "NoControlsHdmi"
                                                                                           : "NoControlsVirtual"),
                                                    OBS_TEXT_INFO);
        obs_property_text_set_info_word_wrap(p, true);
        obs_data_release(s);
        return;
    }

    obs_properties_t *basic = obs_properties_create();
    obs_properties_t *advanced = obs_properties_create();
    bool anyAdvanced = false;
    for (const auto &c : info.controls) {
        const char *label = obs_module_text(c.def.text);
        obs_properties_t *group = isAdvanced(c.def.key) ? advanced : basic;
        anyAdvanced |= group == advanced;
        if (c.def.group == Group::PowerLine) {
            obs_property_t *list =
                obs_properties_add_list(group, c.def.key, label, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
            obs_property_list_add_int(list, obs_module_text("PowerLine.Off"), 0);
            obs_property_list_add_int(list, obs_module_text("PowerLine.50"), 1);
            obs_property_list_add_int(list, obs_module_text("PowerLine.60"), 2);
            obs_property_list_add_int(list, obs_module_text("PowerLine.Auto"), 3);
            describe(list, c.def.text);
            continue;
        }
        if (c.canAuto) {
            std::string ak = autoKey(c.def.key);
            std::string autoLabel = std::string(label) + ": " + obs_module_text("Auto");
            obs_property_t *t = obs_properties_add_bool(group, ak.c_str(), autoLabel.c_str());
            obs_property_set_modified_callback(t, autoToggled);
            describe(t, c.def.text);
        }
        obs_property_t *slider =
            obs_properties_add_int_slider(group, c.def.key, label, (int)c.min, (int)c.max, (int)c.step);
        describe(slider, c.def.text);
        if (c.canAuto)
            obs_property_set_enabled(slider, !obs_data_get_bool(s, autoKey(c.def.key).c_str()));
    }
    obs_data_release(s);
    obs_properties_add_group(props, "basic", obs_module_text("Group.Basic"), OBS_GROUP_NORMAL, basic);
    if (anyAdvanced)
        obs_properties_add_group(props, "advanced", obs_module_text("Group.Advanced"), OBS_GROUP_NORMAL, advanced);
    else
        obs_properties_destroy(advanced);

    s = obs_source_get_settings(f->self);
    addPresetGroups(props, f, s);
    obs_data_release(s);
    obs_properties_add_button2(props, "read_camera", obs_module_text("ReadCamera"), readCamera, f);
    obs_properties_add_button2(props, "reset_defaults", obs_module_text("ResetDefaults"), resetDefaults, f);
    return;
}

void getDefaults(obs_data_t *s)
{
    obs_data_set_default_int(s, "transition_s", 30);
    for (int i = 0; i < kPresetSlots; ++i) {
        std::string def = "Preset.Default" + std::to_string(i + 1);
        obs_data_set_default_string(s, slotKey(i, "name").c_str(), obs_module_text(def.c_str()));
    }
    obs_data_set_default_bool(s, "sun_auto", false); // the user turns it on
    obs_data_set_default_int(s, "sun_rise_preset", 0);
    obs_data_set_default_int(s, "sun_set_preset", 1);
    obs_data_set_default_bool(s, "about_open", false);
    obs_data_set_default_bool(s, "update_daily", true);
}

} // namespace

// After an update check: redraw every open Holicam dialog.
void refreshAllFilters()
{
    std::lock_guard<std::mutex> lock(liveMtx);
    for (Filter *f : live)
        obs_source_update_properties(f->self);
}

void registerFilter()
{
    obs_source_info info = {};
    info.id = "holiccam_camera_settings"; // stable ID: stored in scene collections
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = getName;
    info.create = create;
    info.destroy = destroy;
    info.update = update;
    info.activate = activate;
    info.video_tick = videoTick;
    info.video_render = videoRender;
    info.get_properties = getProperties;
    info.get_defaults = getDefaults;
    obs_register_source(&info);
}

} // namespace holiccam

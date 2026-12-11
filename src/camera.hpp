// Camera access over DirectShow / kernel streaming: the same calls the
// camprobe feasibility test proved on real hardware.
#pragma once

#include <string>
#include <vector>

namespace holiccam {

enum class Group { ProcAmp, Camera, PowerLine };

// One standard UVC control. `key` is the stable settings key (never rename:
// it is stored in users' scene collections).
struct ControlDef {
    Group group;
    long id;
    const char *key;
    const char *text; // locale key
};

const std::vector<ControlDef> &allControls();

struct Control {
    ControlDef def;
    long min = 0, max = 0, step = 1, deflt = 0;
    bool canAuto = false, canManual = true;
    long value = 0;
    bool isAuto = false;
};

struct DeviceInfo {
    bool found = false;
    std::wstring name, path;
    std::vector<Control> controls;
};

struct Setting {
    Group group;
    long id;
    long value;
    bool isAuto;
};

// Parses OBS win-dshow "video_device_id" ("name:path", '#' and ':' encoded).
bool parseObsDeviceId(const char *id, std::wstring &name, std::wstring &path);

// Opens the device (by path, else by name) and reads every supported control.
DeviceInfo query(const std::wstring &name, const std::wstring &path);

// Writes the settings; unsupported ones are skipped. Returns how many failed
// and, if asked, their keys.
int apply(const std::wstring &name, const std::wstring &path, const std::vector<Setting> &settings,
          std::string *failedKeys = nullptr);

// True for paths that are not a USB camera (virtual cameras, PCIe capture).
bool isUsbCamera(const std::wstring &path);

// One output mode of the capture pin (from IAMStreamConfig).
struct VideoMode {
    std::string format; // FOURCC such as "MJPG", "YUY2", "NV12"; "RGB" or "?" otherwise
    int width = 0, height = 0;
    double minFps = 0, maxFps = 0;
};

std::vector<VideoMode> listModes(const std::wstring &name, const std::wstring &path);

} // namespace holiccam

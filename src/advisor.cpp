#include "advisor.hpp"
#include <cstdio>

#include <windows.h>
#include <cfgmgr32.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace holiccam {

namespace {

bool isRaw(const std::string &f)
{
    return f == "YUY2" || f == "NV12" || f == "UYVY" || f == "I420" || f == "YV12" || f == "RGB";
}

std::wstring lower(std::wstring s)
{
    for (auto &c : s)
        c = (wchar_t)towlower(c);
    return s;
}

} // namespace

ModeChoice recommendMode(std::vector<VideoMode> modes, double canvasFps, int canvasHeight)
{
    ModeChoice best;
    if (canvasFps <= 0)
        canvasFps = 30;
    if (canvasHeight <= 0)
        canvasHeight = 1080;
    // 0: no usable rate, 1: half the canvas rate, 2: the full canvas rate.
    auto rateFor = [&](const VideoMode &m, double &fps) {
        if (m.maxFps + 0.5 >= canvasFps && m.minFps <= canvasFps + 0.5) {
            fps = canvasFps;
            return 2;
        }
        double half = canvasFps / 2;
        if (half >= 24 && m.maxFps + 0.5 >= half && m.minFps <= half + 0.5) {
            fps = half;
            return 1;
        }
        return 0;
    };
    int bestRate = 0;
    long long bestArea = 0;
    for (const auto &m : modes) {
        // H264/HEVC (e.g. older Logitech C920): OBS has to decode them, with
        // more lag and less reliably than MJPEG; never suggest them.
        if (m.height > canvasHeight || m.format == "?" || m.format == "H264" || m.format == "HEVC" ||
            m.format == "h264" || m.format == "hevc")
            continue;
        double fps = 0;
        int rate = rateFor(m, fps);
        if (!rate)
            continue;
        long long area = (long long)m.width * m.height;
        bool better = !best.found || area > bestArea || (area == bestArea && rate > bestRate) ||
                      (area == bestArea && rate == bestRate && isRaw(m.format) && !isRaw(best.mode.format));
        if (better) {
            best.found = true;
            best.mode = m;
            best.fps = fps;
            bestRate = rate;
            bestArea = area;
        }
    }
    return best;
}

long exposureLimit(double fps)
{
    if (fps <= 0)
        fps = 30;
    return (long)std::floor(std::log2(1.0 / fps));
}

int mainsHz()
{
    // Countries on 60 Hz (the rest of the world uses 50 Hz).
    static const wchar_t *sixty[] = {L"US", L"CA", L"MX", L"BR", L"CO", L"VE", L"EC", L"PE", L"TW", L"KR", L"PH",
                                     L"SA", L"CU", L"DO", L"PR", L"GT", L"HN", L"NI", L"SV", L"CR", L"PA", L"BS",
                                     L"BZ", L"JP", L"LR", L"GU", L"VI", L"AS", L"MP", L"BM", L"KN", L"AG", L"TT"};
    GEOID geo = GetUserGeoID(GEOCLASS_NATION);
    wchar_t iso[8] = {};
    if (geo == GEOID_NOT_AVAILABLE || !GetGeoInfoW(geo, GEO_ISO2, iso, 8, 0))
        return 50;
    for (const wchar_t *c : sixty)
        if (wcscmp(c, iso) == 0)
            return 60;
    return 50;
}

std::vector<std::string> vendorAppsRunning()
{
    struct App {
        const wchar_t *exe;
        const char *name;
    };
    static const App apps[] = {
        {L"lghub.exe", "Logitech G HUB"},         {L"lghub_agent.exe", "Logitech G HUB"},
        {L"logitune.exe", "Logi Tune"},           {L"logicapture.exe", "Logi Capture"},
        {L"camera hub.exe", "Elgato Camera Hub"}, {L"razer synapse 3.exe", "Razer Synapse"},
        {L"razer synapse.exe", "Razer Synapse"},  {L"razerappengine.exe", "Razer Synapse"},
    };
    std::vector<std::string> found;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return found;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        std::wstring exe = lower(pe.szExeFile);
        for (const auto &a : apps)
            if (exe == a.exe && std::find(found.begin(), found.end(), a.name) == found.end())
                found.push_back(a.name);
    }
    CloseHandle(snap);
    return found;
}

bool behindExternalHub(const std::wstring &devicePath)
{
    // "\\?\usb#vid_041e&pid_4095&mi_00#7&39f3a09e&0&0000#{guid}\global"
    // -> device instance "usb\vid_041e&pid_4095&mi_00\7&39f3a09e&0&0000".
    std::wstring p = devicePath;
    if (p.rfind(L"\\\\?\\", 0) == 0)
        p = p.substr(4);
    size_t guid = p.find(L"#{");
    if (guid == std::wstring::npos)
        return false;
    p = p.substr(0, guid);
    std::replace(p.begin(), p.end(), L'#', L'\\');

    DEVINST node;
    if (CM_Locate_DevNodeW(&node, p.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return false;
    for (int depth = 0; depth < 16; ++depth) {
        DEVINST parent;
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS)
            return false;
        node = parent;
        wchar_t id[MAX_DEVICE_ID_LEN] = {};
        if (CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS)
            return false;
        std::wstring sid = lower(id);
        if (sid.rfind(L"usb\\root_hub", 0) == 0)
            return false; // reached the PC's own port first
        wchar_t service[64] = {};
        ULONG len = sizeof(service);
        if (CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_SERVICE, nullptr, service, &len, 0) == CR_SUCCESS) {
            std::wstring svc = lower(service);
            if (svc == L"usbhub" || svc == L"usbhub3")
                return true;
        }
    }
    return false;
}

namespace {

constexpr double kPi = 3.14159265358979323846;
double rad(double d)
{
    return d * kPi / 180.0;
}
double deg(double r)
{
    return r * 180.0 / kPi;
}
double wrap(double v, double range)
{
    v = std::fmod(v, range);
    return v < 0 ? v + range : v;
}

// NOAA sunrise/sunset, UTC hours. Returns false if the sun stays up or down.
bool sunUtc(int dayOfYear, double lat, double lon, bool rising, double &utcHours)
{
    const double zenith = 90.833; // includes refraction and the sun's radius
    double lngHour = lon / 15.0;
    double t = dayOfYear + ((rising ? 6.0 : 18.0) - lngHour) / 24.0;
    double M = 0.9856 * t - 3.289;
    double L = wrap(M + 1.916 * std::sin(rad(M)) + 0.020 * std::sin(rad(2 * M)) + 282.634, 360.0);
    double RA = wrap(deg(std::atan(0.91764 * std::tan(rad(L)))), 360.0);
    RA += std::floor(L / 90.0) * 90.0 - std::floor(RA / 90.0) * 90.0;
    RA /= 15.0;
    double sinDec = 0.39782 * std::sin(rad(L));
    double cosDec = std::cos(std::asin(sinDec));
    double cosH = (std::cos(rad(zenith)) - sinDec * std::sin(rad(lat))) / (cosDec * std::cos(rad(lat)));
    if (cosH > 1 || cosH < -1)
        return false;
    double H = (rising ? 360.0 - deg(std::acos(cosH)) : deg(std::acos(cosH))) / 15.0;
    double T = H + RA - 0.06571 * t - 6.622;
    utcHours = wrap(T - lngHour, 24.0);
    return true;
}

} // namespace

bool parseCoords(const char *text, double &lat, double &lon)
{
    if (!text)
        return false;
    char sep[8] = {};
    int used = 0;
    if (sscanf(text, " %lf%7[ ,;\t]%lf %n", &lat, sep, &lon, &used) != 3 || text[used] != '\0')
        return false;
    return lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
}

bool sunToday(int &riseMinute, int &setMinute, const char *coords, bool *fromCoords)
{
    double lat = 0, lon = 0;
    bool own = parseCoords(coords, lat, lon);
    if (fromCoords)
        *fromCoords = own;
    if (!own) {
        GEOID geo = GetUserGeoID(GEOCLASS_NATION);
        wchar_t latS[32] = {}, lonS[32] = {};
        if (geo == GEOID_NOT_AVAILABLE || !GetGeoInfoW(geo, GEO_LATITUDE, latS, 32, 0) ||
            !GetGeoInfoW(geo, GEO_LONGITUDE, lonS, 32, 0))
            return false;
        lat = _wtof(latS);
        lon = _wtof(lonS);
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    static const int before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    bool leap = (st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0;
    int doy = before[st.wMonth - 1] + st.wDay + (leap && st.wMonth > 2 ? 1 : 0);

    TIME_ZONE_INFORMATION tz;
    DWORD mode = GetTimeZoneInformation(&tz);
    long bias = tz.Bias + (mode == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : tz.StandardBias); // UTC = local + bias

    double rise, set;
    if (!sunUtc(doy, lat, lon, true, rise) || !sunUtc(doy, lat, lon, false, set))
        return false;
    riseMinute = (int)wrap(std::round(rise * 60) - bias, 1440.0);
    setMinute = (int)wrap(std::round(set * 60) - bias, 1440.0);
    return true;
}

int nowMinute()
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    return st.wHour * 60 + st.wMinute;
}

} // namespace holiccam

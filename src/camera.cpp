#include "camera.hpp"

#include <windows.h>
#include <dshow.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <dvdmedia.h> // VIDEOINFOHEADER2
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace holiccam {

const std::vector<ControlDef> &allControls()
{
    // Order matters when applying: exposure before gain, white balance before
    // the colour controls, so each later step sees the earlier one settled.
    static const std::vector<ControlDef> list = {
        {Group::PowerLine, 13, "powerline", "PowerLine"},
        {Group::Camera, 4, "exposure", "Exposure"},
        {Group::ProcAmp, 9, "gain", "Gain"},
        {Group::ProcAmp, 7, "white_balance", "WhiteBalance"},
        {Group::ProcAmp, 0, "brightness", "Brightness"},
        {Group::ProcAmp, 1, "contrast", "Contrast"},
        {Group::ProcAmp, 3, "saturation", "Saturation"},
        {Group::ProcAmp, 2, "hue", "Hue"},
        {Group::ProcAmp, 4, "sharpness", "Sharpness"},
        {Group::ProcAmp, 5, "gamma", "Gamma"},
        {Group::ProcAmp, 8, "backlight", "Backlight"},
        {Group::Camera, 6, "focus", "Focus"},
        {Group::Camera, 3, "zoom", "Zoom"},
        {Group::Camera, 0, "pan", "Pan"},
        {Group::Camera, 1, "tilt", "Tilt"},
    };
    return list;
}

namespace {

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComScope()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

std::wstring lower(std::wstring s)
{
    for (auto &c : s)
        c = (wchar_t)towlower(c);
    return s;
}

std::wstring readProp(IPropertyBag *bag, const wchar_t *key)
{
    VARIANT v;
    VariantInit(&v);
    std::wstring out;
    if (SUCCEEDED(bag->Read(key, &v, nullptr)) && v.vt == VT_BSTR)
        out = v.bstrVal;
    VariantClear(&v);
    return out;
}

// Finds the capture filter: exact device path first (what OBS stored), then
// the first device with the same name (OBS does the same when the port changed).
bool openFilter(const std::wstring &name, const std::wstring &path, ComPtr<IBaseFilter> &filter, std::wstring *foundPath)
{
    ComPtr<ICreateDevEnum> de;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de))))
        return false;
    ComPtr<IEnumMoniker> em;
    if (de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) != S_OK)
        return false;

    const std::wstring wantPath = lower(path);
    ComPtr<IMoniker> byName;
    std::wstring byNamePath;
    ComPtr<IMoniker> m;
    while (em->Next(1, &m, nullptr) == S_OK) {
        ComPtr<IPropertyBag> bag;
        if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) {
            std::wstring n = readProp(bag.Get(), L"FriendlyName");
            std::wstring p = readProp(bag.Get(), L"DevicePath");
            if (!wantPath.empty() && lower(p) == wantPath) {
                if (foundPath)
                    *foundPath = p;
                return SUCCEEDED(m->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&filter)));
            }
            if (!byName && n == name) {
                byName = m;
                byNamePath = p;
            }
        }
        m.Reset();
    }
    if (!byName)
        return false;
    if (foundPath)
        *foundPath = byNamePath;
    return SUCCEEDED(byName->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&filter)));
}

bool readPowerLine(IBaseFilter *f, long &value)
{
    ComPtr<IKsControl> ks;
    if (FAILED(f->QueryInterface(IID_PPV_ARGS(&ks))))
        return false;
    KSPROPERTY_VIDEOPROCAMP_S s{};
    s.Property.Set = PROPSETID_VIDCAP_VIDEOPROCAMP;
    s.Property.Id = KSPROPERTY_VIDEOPROCAMP_POWERLINE_FREQUENCY;
    s.Property.Flags = KSPROPERTY_TYPE_GET;
    ULONG ret = 0;
    if (FAILED(ks->KsProperty(&s.Property, sizeof(s), &s, sizeof(s), &ret)))
        return false;
    value = s.Value;
    return true;
}

bool writePowerLine(IBaseFilter *f, long value)
{
    ComPtr<IKsControl> ks;
    if (FAILED(f->QueryInterface(IID_PPV_ARGS(&ks))))
        return false;
    KSPROPERTY_VIDEOPROCAMP_S s{};
    s.Property.Set = PROPSETID_VIDCAP_VIDEOPROCAMP;
    s.Property.Id = KSPROPERTY_VIDEOPROCAMP_POWERLINE_FREQUENCY;
    s.Property.Flags = KSPROPERTY_TYPE_SET;
    s.Value = value;
    s.Flags = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
    ULONG ret = 0;
    return SUCCEEDED(ks->KsProperty(&s.Property, sizeof(s), &s, sizeof(s), &ret));
}

} // namespace

bool parseObsDeviceId(const char *id, std::wstring &name, std::wstring &path)
{
    if (!id || !*id)
        return false;
    std::string s(id);
    size_t colon = s.find(':');
    if (colon == std::string::npos)
        return false;
    auto decode = [](std::string v) {
        auto rep = [&](const std::string &a, const std::string &b) {
            for (size_t p = 0; (p = v.find(a, p)) != std::string::npos; p += b.size())
                v.replace(p, a.size(), b);
        };
        rep("#3A", ":");
        rep("#22", "#");
        return v;
    };
    auto wide = [](const std::string &u) {
        int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), nullptr, 0);
        std::wstring w(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), w.data(), n);
        return w;
    };
    name = wide(decode(s.substr(0, colon)));
    path = wide(decode(s.substr(colon + 1)));
    return true;
}

bool isUsbCamera(const std::wstring &path)
{
    return lower(path).find(L"usb#") != std::wstring::npos;
}

DeviceInfo query(const std::wstring &name, const std::wstring &path)
{
    ComScope com;
    DeviceInfo info;
    ComPtr<IBaseFilter> f;
    if (!openFilter(name, path, f, &info.path))
        return info;
    info.found = true;
    info.name = name;

    ComPtr<IAMVideoProcAmp> pa;
    ComPtr<IAMCameraControl> cc;
    f.As(&pa);
    f.As(&cc);

    for (const auto &def : allControls()) {
        Control c;
        c.def = def;
        long mn = 0, mx = 0, st = 0, df = 0, caps = 0, val = 0, fl = 0;
        if (def.group == Group::PowerLine) {
            long v = 0;
            bool ok = pa && SUCCEEDED(pa->Get(def.id, &v, &fl));
            if (!ok && !readPowerLine(f.Get(), v))
                continue;
            c.min = 0;
            c.max = 3;
            c.deflt = 1;
            c.value = v;
            info.controls.push_back(c);
            continue;
        }
        HRESULT hr = E_NOINTERFACE;
        if (def.group == Group::ProcAmp && pa)
            hr = pa->GetRange(def.id, &mn, &mx, &st, &df, &caps);
        else if (def.group == Group::Camera && cc)
            hr = cc->GetRange(def.id, &mn, &mx, &st, &df, &caps);
        if (FAILED(hr) || mx <= mn)
            continue;
        // Capture cards report ranges they do not let you change (caps 0).
        if (!(caps & 0x3))
            continue;
        c.min = mn;
        c.max = mx;
        c.step = st > 0 ? st : 1;
        c.deflt = df;
        c.canAuto = caps & 0x1;
        c.canManual = caps & 0x2;
        hr = def.group == Group::ProcAmp ? pa->Get(def.id, &val, &fl) : cc->Get(def.id, &val, &fl);
        if (SUCCEEDED(hr)) {
            c.value = val;
            c.isAuto = (fl & 0x1) && c.canAuto;
        } else {
            c.value = df;
        }
        info.controls.push_back(c);
    }
    return info;
}

// Into the range and onto the camera's step grid: many cameras reject a value
// between steps (white balance often moves in 10 K or 100 K steps).
static long fitRange(long v, long mn, long mx, long st)
{
    v = std::clamp(v, mn, mx);
    if (st > 1)
        v = std::clamp(mn + (long)std::lround((v - mn) / (double)st) * st, mn, mx);
    return v;
}

int apply(const std::wstring &name, const std::wstring &path, const std::vector<Setting> &settings,
          std::string *failedKeys)
{
    ComScope com;
    ComPtr<IBaseFilter> f;
    if (!openFilter(name, path, f, nullptr)) {
        if (failedKeys)
            *failedKeys = "camera not found";
        return (int)settings.size();
    }
    ComPtr<IAMVideoProcAmp> pa;
    ComPtr<IAMCameraControl> cc;
    f.As(&pa);
    f.As(&cc);

    int failed = 0;
    for (const auto &s : settings) {
        bool ok = false;
        long mn, mx, st, df, caps;
        if (s.group == Group::PowerLine) {
            // The standard interface works on the cameras tested; the raw kernel
            // property is only a fallback.
            ok = (pa && SUCCEEDED(pa->Set(s.id, s.value, VideoProcAmp_Flags_Manual))) ||
                 writePowerLine(f.Get(), s.value);
        } else if (s.group == Group::ProcAmp && pa && SUCCEEDED(pa->GetRange(s.id, &mn, &mx, &st, &df, &caps))) {
            long v = fitRange(s.value, mn, mx, st);
            // One Set carries both the mode and the value, so switching auto off
            // and writing the value can never happen in the wrong order.
            ok = SUCCEEDED(pa->Set(s.id, v, s.isAuto ? VideoProcAmp_Flags_Auto : VideoProcAmp_Flags_Manual));
        } else if (s.group == Group::Camera && cc && SUCCEEDED(cc->GetRange(s.id, &mn, &mx, &st, &df, &caps))) {
            long v = fitRange(s.value, mn, mx, st);
            ok = SUCCEEDED(cc->Set(s.id, v, s.isAuto ? CameraControl_Flags_Auto : CameraControl_Flags_Manual));
        } else {
            continue; // not supported by this camera
        }
        if (!ok) {
            ++failed;
            if (failedKeys) {
                for (const auto &def : allControls())
                    if (def.group == s.group && def.id == s.id) {
                        if (!failedKeys->empty())
                            *failedKeys += ", ";
                        *failedKeys += def.key;
                    }
            }
        }
    }
    return failed;
}

std::vector<VideoMode> listModes(const std::wstring &name, const std::wstring &path)
{
    ComScope com;
    std::vector<VideoMode> modes;
    ComPtr<IBaseFilter> f;
    if (!openFilter(name, path, f, nullptr))
        return modes;
    ComPtr<IEnumPins> pins;
    if (FAILED(f->EnumPins(&pins)))
        return modes;
    ComPtr<IPin> pin;
    while (pins->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION dir;
        ComPtr<IAMStreamConfig> sc;
        if (SUCCEEDED(pin->QueryDirection(&dir)) && dir == PINDIR_OUTPUT && SUCCEEDED(pin.As(&sc))) {
            int count = 0, size = 0;
            if (SUCCEEDED(sc->GetNumberOfCapabilities(&count, &size)) && size == sizeof(VIDEO_STREAM_CONFIG_CAPS)) {
                for (int i = 0; i < count; ++i) {
                    AM_MEDIA_TYPE *mt = nullptr;
                    VIDEO_STREAM_CONFIG_CAPS caps{};
                    if (FAILED(sc->GetStreamCaps(i, &mt, reinterpret_cast<BYTE *>(&caps))) || !mt)
                        continue;
                    const BITMAPINFOHEADER *bmi = nullptr;
                    if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER))
                        bmi = &reinterpret_cast<VIDEOINFOHEADER *>(mt->pbFormat)->bmiHeader;
                    else if (mt->formattype == FORMAT_VideoInfo2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2))
                        bmi = &reinterpret_cast<VIDEOINFOHEADER2 *>(mt->pbFormat)->bmiHeader;
                    if (bmi && caps.MinFrameInterval > 0) {
                        VideoMode m;
                        DWORD cc = mt->subtype.Data1;
                        char fourcc[5] = {(char)(cc & 0xff), (char)((cc >> 8) & 0xff), (char)((cc >> 16) & 0xff),
                                          (char)((cc >> 24) & 0xff), 0};
                        bool printable = true;
                        for (int k = 0; k < 4; ++k)
                            printable &= fourcc[k] >= 0x20 && fourcc[k] < 0x7f;
                        m.format = printable ? fourcc : (bmi->biCompression == BI_RGB ? "RGB" : "?");
                        m.width = bmi->biWidth;
                        m.height = std::abs(bmi->biHeight);
                        m.maxFps = 1e7 / (double)caps.MinFrameInterval;
                        m.minFps = caps.MaxFrameInterval > 0 ? 1e7 / (double)caps.MaxFrameInterval : m.maxFps;
                        modes.push_back(m);
                    }
                    if (mt->cbFormat)
                        CoTaskMemFree(mt->pbFormat);
                    if (mt->pUnk)
                        mt->pUnk->Release();
                    CoTaskMemFree(mt);
                }
            }
            break; // the first output pin with stream config is the capture pin
        }
        pin.Reset();
    }
    return modes;
}

} // namespace holiccam

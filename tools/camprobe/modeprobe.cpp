// modeprobe "<camera name>": lists the capture modes the plugin's listModes()
// sees, using the plugin's own camera.cpp. Test tool, not shipped.
// With no matching modes it prints what each step of the DirectShow walk saw.
#include "../../src/camera.hpp"

#include <windows.h>
#include <dshow.h>
#include <wrl/client.h>
#include <cstdio>
#include <string>

using Microsoft::WRL::ComPtr;

static void trace(const wchar_t *want)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<ICreateDevEnum> de;
    CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de));
    ComPtr<IEnumMoniker> em;
    if (!de || de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) != S_OK)
        return;
    ComPtr<IMoniker> m;
    while (em->Next(1, &m, nullptr) == S_OK) {
        ComPtr<IPropertyBag> bag;
        m->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag));
        VARIANT v;
        VariantInit(&v);
        bag->Read(L"FriendlyName", &v, nullptr);
        std::wstring n = v.vt == VT_BSTR ? v.bstrVal : L"";
        VariantClear(&v);
        wprintf(L"device '%s'%s\n", n.c_str(), n == want ? L"  <- match" : L"");
        if (n == want) {
            ComPtr<IBaseFilter> f;
            HRESULT hr = m->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&f));
            wprintf(L"  bind hr=0x%08lx\n", hr);
            ComPtr<IEnumPins> pins;
            if (f && SUCCEEDED(f->EnumPins(&pins))) {
                ComPtr<IPin> pin;
                while (pins->Next(1, &pin, nullptr) == S_OK) {
                    PIN_DIRECTION dir;
                    pin->QueryDirection(&dir);
                    ComPtr<IAMStreamConfig> sc;
                    hr = pin.As(&sc);
                    int count = -1, size = -1;
                    if (sc)
                        sc->GetNumberOfCapabilities(&count, &size);
                    wprintf(L"  pin dir=%d streamconfig hr=0x%08lx count=%d size=%d (expect %zu)\n", (int)dir, hr, count,
                            size, sizeof(VIDEO_STREAM_CONFIG_CAPS));
                    pin.Reset();
                }
            }
        }
        m.Reset();
    }
}

int wmain(int argc, wchar_t **argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        std::printf("usage: modeprobe \"<camera name>\"\n");
        return 2;
    }
    auto modes = holiccam::listModes(argv[1], L"");
    for (const auto &m : modes)
        std::printf("%-5s %5dx%-5d %6.2f..%6.2f fps\n", m.format.c_str(), m.width, m.height, m.minFps, m.maxFps);
    std::printf("%zu modes\n", modes.size());
    if (modes.empty())
        trace(argv[1]);
    return modes.empty() ? 1 : 0;
}

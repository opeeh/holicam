# HolicCam

**Your webcam's settings, saved in OBS.** An OBS Studio plugin for Windows that controls any USB (UVC) webcam
from one place and keeps the settings in your scene, so the camera looks the same after a reboot, a different
USB port, or another app resetting it.

> **Beta.** Tested on OBS Studio 33 (Windows 10/11, x64). Feedback welcome in
> [Issues](https://github.com/opeeh/holiccam/issues).

🇵🇱 [Po polsku niżej](#po-polsku)

## What it does

- **All camera settings in one filter**: resolution and frame rate (from what the camera really supports), colour
  range, deinterlacing, exposure, white balance, gain, focus, brightness, contrast, saturation and the rest. Every
  setting has a short tooltip: what it does and when to change it.
- **Saved and restored**: OBS itself does not remember what you set in "Configure Video". HolicCam does, and writes
  it back when OBS starts, when the camera is plugged in again, or when the source is shown.
- **Setup wizard**: one click picks the best picture format, sets anti-flicker for your country, lets the camera
  adapt to your room's light for a few seconds and locks it, so the picture does not drift during a stream.
  One click undoes it.
- **Three presets** (Day, Evening, Dark by default). A click applies one at once; **Ctrl+Alt+1/2/3** (works while
  gaming) or **Stream Deck** (Hotkey action) make it drift smoothly over a time you choose, so viewers see no jump.
  Ready templates (LED light, window behind you...) worked out for your camera.
- **Optional sunrise/sunset switching**: times follow the seasons, worked out on your PC with no internet, for your
  country or for your own place pasted from Google Maps (kept only to about 10 km). Off unless you turn it on;
  clicking a preset always works.
- **Warnings that save a stream**: a camera running at a lower resolution than it can, the camera behind a USB hub,
  Logitech G HUB / Logi Tune / Elgato Camera Hub / Razer Synapse running and able to overwrite the settings.

It never touches the image itself (no GPU cost): it only talks to the camera.

## Install

1. Close OBS.
2. Download `holiccam-…-windows-x64-obs33-setup.exe` from [Releases](https://github.com/opeeh/holiccam/releases)
   and run it. No administrator rights needed.
   If Windows shows "Windows protected your PC", click **More info** → **Run anyway** (the installer is not
   code-signed yet).
3. Start OBS, right-click your camera source → **Filters** → **+** → **HolicCam: Camera Settings**.
4. Click **Wizard: set up the camera automatically**.

Uninstall from **Settings → Apps → HolicCam**. Portable OBS: use the `.zip` and follow `README.txt` inside it.

## Need help?

Open an [issue](https://github.com/opeeh/holiccam/issues) and attach your OBS log: in OBS, **Help → Log Files →
Upload Current Log File**, then paste the link. HolicCam writes a short report of your camera (its controls and
modes) into that log, which is usually all that is needed.

## Limits

- Windows only, OBS Studio 33.
- HDMI cameras through a capture card (Cam Link and similar) have no exposure or colour controls over USB: set those
  on the camera. The Picture group (resolution, colour range, deinterlacing) still works for them.
- Cheap webcams sometimes accept a value and ignore it (often manual exposure). That is the camera, not the plugin.

## Building

Needs Visual Studio 2022 (C++ build tools), Inno Setup 6 and an OBS Studio 33 source tree with libobs built in
`build_x64`.

```powershell
powershell -File package\build-package.ps1 -ObsSourceDir C:\path\to\obs-studio
```

The installer, the zip and their `.sha256` files land in `release\`. `tools\camprobe` is a small command-line tool
that lists every camera with its controls; handy when adding support for a new camera.

## License

GPL-2.0-or-later (it links to OBS Studio). See [LICENSE](LICENSE).

---

## Po polsku

**Ustawienia Twojej kamerki zapisane w OBS.** Wtyczka do OBS Studio (Windows), która steruje każdą kamerką USB
z jednego miejsca i trzyma ustawienia w scenie. Po restarcie, przepięciu do innego portu USB albo gdy inna aplikacja
je zresetuje, kamera wygląda tak samo.

**Co robi:**
- Wszystkie ustawienia kamery w jednym filtrze: rozdzielczość i klatki (z tego, co kamera naprawdę potrafi), zakres
  kolorów, ekspozycja, balans bieli, ostrość, jasność i reszta, z krótkim opisem „po co to zmieniać”.
- **Kreator**: jeden klik ustawia najlepszy format, antymigotanie i blokuje ekspozycję oraz balans bieli, żeby obraz
  nie pływał. Da się cofnąć.
- **Trzy presety** (Dzień, Wieczór, Ciemno): klik zmienia od razu, **Ctrl+Alt+1/2/3** (działa w trakcie gry) albo
  Stream Deck przechodzą płynnie. Gotowe szablony liczone pod Twoją kamerę.
- **Opcjonalnie** przełączanie o wschodzie i zachodzie słońca: dla kraju z Windows albo Twojego miejsca wklejonego
  z Google Maps (zapisywana tylko okolica, ok. 10 km). Liczone na komputerze, bez internetu.
- Ostrzeżenia: kamera w za niskiej rozdzielczości, hub USB, działające G HUB / Logi Tune / Camera Hub / Synapse.

**Instalacja:** zamknij OBS, pobierz `holiccam-…-setup.exe` z
[Releases](https://github.com/opeeh/holiccam/releases) i uruchom (bez uprawnień administratora). Jeśli Windows
pokaże „System Windows ochronił ten komputer”: **Więcej informacji** → **Uruchom mimo to**. Potem w OBS: prawy klik
na źródle kamery → **Filtry** → **+** → **HolicCam: ustawienia kamery** → **Kreator**.

**Problem?** Załóż [zgłoszenie](https://github.com/opeeh/holiccam/issues) i wklej link do logu OBS
(**Pomoc → Pliki dziennika → Prześlij bieżący plik dziennika**).

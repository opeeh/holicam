// HolicCam 0.2: decisions of the setup wizard and the checks shown above the
// settings. Kept free of OBS calls so the rules stay readable in one place.
#pragma once

#include "camera.hpp"

#include <string>
#include <vector>

namespace holiccam {

// Best capture mode for an OBS canvas of `canvasFps` and `canvasHeight`:
// a frame rate equal to the canvas or half of it (50 -> 25, 60 -> 30), the
// largest picture not taller than the canvas, uncompressed when that reaches
// the frame rate, MJPEG otherwise. `fps` is the rate to ask the camera for.
struct ModeChoice {
    bool found = false;
    VideoMode mode;
    double fps = 0;
};
ModeChoice recommendMode(std::vector<VideoMode> modes, double canvasFps, int canvasHeight);

// Longest UVC exposure step (2^n s) that still fits in one frame at `fps`.
long exposureLimit(double fps);

// Mains frequency of the user's region (50 or 60), from the Windows location.
int mainsHz();

// Manufacturer camera apps that are running and may overwrite the settings.
std::vector<std::string> vendorAppsRunning();

// True when the camera sits behind an external USB hub (not the PC's own port).
bool behindExternalHub(const std::wstring &devicePath);

// Today's sunrise and sunset in local minutes after midnight, for the country
// set in Windows (its centre: a few minutes off, which a schedule offset hides).
// False where the sun does not rise or set today, or the location is unknown.
// "52.2297, 21.0122" (as Google Maps copies it), also "52.2 21.0" or ";".
bool parseCoords(const char *text, double &lat, double &lon);
// Today's sunrise and sunset in local minutes. Uses the coordinates when they
// parse, otherwise the centre of the country set in Windows (*fromCoords says which).
bool sunToday(int &riseMinute, int &setMinute, const char *coords = nullptr, bool *fromCoords = nullptr);

// Local minutes after midnight now.
int nowMinute();

} // namespace holiccam

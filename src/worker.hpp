// One background thread for all camera I/O, so OBS's render and UI threads
// never wait on USB.
#pragma once

#include <atomic>
#include <functional>

namespace holiccam {

void workerStart();
void workerStop();
void workerPost(std::function<void()> job);

// Bumped every time Windows reports a video capture device arriving
// (camera plugged in again, wake from sleep).
extern std::atomic<unsigned> deviceArrivals;

} // namespace holiccam

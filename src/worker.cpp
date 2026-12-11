#include "worker.hpp"

#include <windows.h>
#include <objbase.h>
#include <cfgmgr32.h>
#include <ks.h>
#include <ksmedia.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace holiccam {

std::atomic<unsigned> deviceArrivals{0};

namespace {

std::mutex mtx;
std::condition_variable cv;
std::deque<std::function<void()>> jobs;
bool stopping = false;
std::thread thread;
HCMNOTIFICATION notification = nullptr;

DWORD CALLBACK onDeviceEvent(HCMNOTIFICATION, PVOID, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD)
{
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL)
        ++deviceArrivals;
    return ERROR_SUCCESS;
}

void run()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(mtx);
            cv.wait(lock, [] { return stopping || !jobs.empty(); });
            if (stopping && jobs.empty())
                break;
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        job();
    }
    CoUninitialize();
}

} // namespace

void workerStart()
{
    stopping = false;
    thread = std::thread(run);

    // Event driven, no polling: Windows tells us when a capture device appears.
    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = KSCATEGORY_CAPTURE;
    CM_Register_Notification(&filter, nullptr, onDeviceEvent, &notification);
}

void workerStop()
{
    if (notification) {
        CM_Unregister_Notification(notification);
        notification = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mtx);
        stopping = true;
    }
    cv.notify_all();
    if (thread.joinable())
        thread.join();
}

void workerPost(std::function<void()> job)
{
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (stopping)
            return;
        jobs.push_back(std::move(job));
    }
    cv.notify_one();
}

} // namespace holiccam

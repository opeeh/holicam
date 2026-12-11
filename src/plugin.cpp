#include "worker.hpp"

#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("holiccam", "en-US")

namespace holiccam {
void registerFilter();
}

MODULE_EXPORT const char *obs_module_description(void)
{
    return "HolicCam: camera settings kept in OBS";
}

bool obs_module_load(void)
{
    holiccam::workerStart();
    holiccam::registerFilter();
    blog(LOG_INFO, "[holiccam] loaded, version %s", HOLICCAM_VERSION);
    return true;
}

void obs_module_unload(void)
{
    holiccam::workerStop();
}

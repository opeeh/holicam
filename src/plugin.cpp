#include "updates.hpp"
#include "worker.hpp"

#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("holiccam", "en-US")

namespace holiccam {
void registerFilter();
void refreshAllFilters();
}

MODULE_EXPORT const char *obs_module_description(void)
{
    return "Holicam: camera settings kept in OBS";
}

bool obs_module_load(void)
{
    holiccam::workerStart();
    holiccam::registerFilter();
    blog(LOG_INFO, "[holiccam] loaded, version %s", HOLICCAM_VERSION);
    holiccam::updatesStart(holiccam::refreshAllFilters);
    return true;
}

void obs_module_unload(void)
{
    holiccam::updatesStop();
    holiccam::workerStop();
}

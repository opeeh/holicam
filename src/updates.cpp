#include "updates.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <windows.h>
#include <winhttp.h>

#include <ctime>
#include <mutex>
#include <thread>
#include <vector>

namespace holiccam {
namespace {

std::mutex mtx;
UpdateState state;
std::function<void()> changed;
std::thread checker;

constexpr long long kDay = 24 * 60 * 60;

std::string configFile()
{
    char *dir = obs_module_config_path("");
    if (dir) {
        os_mkdirs(dir);
        bfree(dir);
    }
    char *path = obs_module_config_path("update.json");
    std::string out = path ? path : "";
    bfree(path);
    return out;
}

void save()
{
    std::string path = configFile();
    if (path.empty())
        return;
    obs_data_t *d = obs_data_create();
    obs_data_set_bool(d, "daily", state.daily);
    obs_data_set_int(d, "checked_at", state.checkedAt);
    obs_data_set_string(d, "latest", state.latest.c_str());
    obs_data_set_string(d, "download_url", state.downloadUrl.c_str());
    obs_data_set_string(d, "page_url", state.pageUrl.c_str());
    obs_data_set_string(d, "dismissed", state.dismissed.c_str());
    obs_data_save_json_safe(d, path.c_str(), "tmp", "bak");
    obs_data_release(d);
}

void load()
{
    std::string path = configFile();
    obs_data_t *d = path.empty() ? nullptr : obs_data_create_from_json_file_safe(path.c_str(), "bak");
    if (!d)
        return;
    obs_data_set_default_bool(d, "daily", true);
    state.daily = obs_data_get_bool(d, "daily");
    state.checkedAt = obs_data_get_int(d, "checked_at");
    state.checked = state.checkedAt > 0;
    state.latest = obs_data_get_string(d, "latest");
    state.downloadUrl = obs_data_get_string(d, "download_url");
    state.pageUrl = obs_data_get_string(d, "page_url");
    state.dismissed = obs_data_get_string(d, "dismissed");
    obs_data_release(d);
    // An update installed since the last check is no longer news.
    if (!state.latest.empty() && !versionNewer(state.latest, HOLICCAM_VERSION))
        state.latest.clear();
}

// GET over HTTPS; empty on any failure (no network is not an error).
std::string httpsGet(const wchar_t *host, const wchar_t *path)
{
    std::string body;
    std::wstring agent = L"Holicam/" + std::wstring(HOLICCAM_VERSION, HOLICCAM_VERSION + strlen(HOLICCAM_VERSION));
    HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return body;
    WinHttpSetTimeouts(session, 5000, 5000, 5000, 10000);
    HINTERNET conn = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    const wchar_t *headers = L"Accept: application/vnd.github+json\r\n";
    DWORD status = 0, size = sizeof(status);
    if (req && WinHttpSendRequest(req, headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr) &&
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX) &&
        status == 200) {
        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(req, &avail) && avail > 0 && body.size() < (4u << 20)) {
            std::vector<char> buf(avail);
            DWORD read = 0;
            if (!WinHttpReadData(req, buf.data(), avail, &read) || read == 0)
                break;
            body.append(buf.data(), read);
        }
    } else {
        body.clear();
    }
    if (req)
        WinHttpCloseHandle(req);
    if (conn)
        WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return body;
}

bool isPrerelease(const std::string &v)
{
    return v.find('-') != std::string::npos;
}

// Newest release on GitHub that is newer than this build. Pre-releases count
// only while this build is a pre-release itself (testers get betas, others not).
// The list endpoint is used because /releases/latest skips pre-releases.
void runCheck()
{
    std::string json = httpsGet(L"api.github.com", L"/repos/opeeh/holicam/releases?per_page=20");
    std::string best, download, page;
    bool ok = !json.empty();
    if (ok) {
        std::string wrapped = "{\"r\":" + json + "}";
        obs_data_t *root = obs_data_create_from_json(wrapped.c_str());
        obs_data_array_t *list = root ? obs_data_get_array(root, "r") : nullptr;
        ok = list != nullptr;
        bool betas = isPrerelease(HOLICCAM_VERSION);
        for (size_t i = 0; list && i < obs_data_array_count(list); ++i) {
            obs_data_t *rel = obs_data_array_item(list, i);
            std::string tag = obs_data_get_string(rel, "tag_name");
            bool skip = obs_data_get_bool(rel, "draft") || (obs_data_get_bool(rel, "prerelease") && !betas);
            if (!skip && versionNewer(tag, HOLICCAM_VERSION) && (best.empty() || versionNewer(tag, best))) {
                best = tag;
                page = obs_data_get_string(rel, "html_url");
                download = page;
                obs_data_array_t *assets = obs_data_get_array(rel, "assets");
                for (size_t a = 0; assets && a < obs_data_array_count(assets); ++a) {
                    obs_data_t *as = obs_data_array_item(assets, a);
                    std::string name = obs_data_get_string(as, "name");
                    if (name.size() > 10 && name.compare(name.size() - 10, 10, "-setup.exe") == 0)
                        download = obs_data_get_string(as, "browser_download_url");
                    obs_data_release(as);
                }
                obs_data_array_release(assets);
            }
            obs_data_release(rel);
        }
        obs_data_array_release(list);
        obs_data_release(root);
    }
    if (!best.empty() && (best[0] == 'v' || best[0] == 'V'))
        best.erase(0, 1);
    {
        std::lock_guard<std::mutex> lock(mtx);
        state.checking = false;
        state.failed = !ok;
        if (ok) {
            state.checked = true;
            state.checkedAt = (long long)time(nullptr);
            state.latest = best;
            state.downloadUrl = download;
            state.pageUrl = page;
            save();
        }
    }
    blog(LOG_INFO, "[holiccam] update check: %s", !ok ? "no answer" : best.empty() ? "up to date" : best.c_str());
    if (changed)
        changed();
}

void startCheck()
{
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (state.checking)
            return;
        state.checking = true;
    }
    if (checker.joinable())
        checker.join();
    checker = std::thread(runCheck);
}

struct Version {
    long nums[3] = {0, 0, 0};
    std::vector<std::string> pre; // empty = a release, which sorts after its pre-releases
};

Version parse(std::string v)
{
    Version out;
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V'))
        v.erase(0, 1);
    size_t dash = v.find('-');
    std::string core = v.substr(0, dash);
    int i = 0;
    for (size_t pos = 0; i < 3 && pos <= core.size(); ++i) {
        size_t dot = core.find('.', pos);
        out.nums[i] = strtol(core.substr(pos, dot - pos).c_str(), nullptr, 10);
        if (dot == std::string::npos)
            break;
        pos = dot + 1;
    }
    if (dash != std::string::npos) {
        std::string pre = v.substr(dash + 1);
        for (size_t pos = 0;;) {
            size_t dot = pre.find('.', pos);
            out.pre.push_back(pre.substr(pos, dot - pos));
            if (dot == std::string::npos)
                break;
            pos = dot + 1;
        }
    }
    return out;
}

bool numeric(const std::string &s)
{
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

} // namespace

bool versionNewer(const std::string &candidate, const std::string &current)
{
    Version a = parse(candidate), b = parse(current);
    for (int i = 0; i < 3; ++i)
        if (a.nums[i] != b.nums[i])
            return a.nums[i] > b.nums[i];
    if (a.pre.empty() || b.pre.empty())
        return a.pre.empty() && !b.pre.empty();
    for (size_t i = 0; i < a.pre.size() && i < b.pre.size(); ++i) {
        const std::string &x = a.pre[i], &y = b.pre[i];
        if (x == y)
            continue;
        if (numeric(x) && numeric(y))
            return strtol(x.c_str(), nullptr, 10) > strtol(y.c_str(), nullptr, 10);
        if (numeric(x) != numeric(y))
            return !numeric(x); // words sort after numbers
        return x > y;
    }
    return a.pre.size() > b.pre.size();
}

void updatesStart(std::function<void()> onChange)
{
    bool due;
    {
        std::lock_guard<std::mutex> lock(mtx);
        changed = std::move(onChange);
        load();
        due = state.daily && (long long)time(nullptr) - state.checkedAt >= kDay;
    }
    if (due)
        startCheck();
}

void updatesStop()
{
    if (checker.joinable())
        checker.join();
    std::lock_guard<std::mutex> lock(mtx);
    changed = nullptr;
}

void updatesCheckNow()
{
    startCheck();
    if (changed)
        changed(); // show "checking..."
}

void updatesSetDaily(bool on)
{
    std::lock_guard<std::mutex> lock(mtx);
    if (state.daily == on)
        return;
    state.daily = on;
    save();
}

void updatesDismiss(const std::string &version)
{
    {
        std::lock_guard<std::mutex> lock(mtx);
        state.dismissed = version;
        save();
    }
    if (changed)
        changed();
}

UpdateState updatesState()
{
    std::lock_guard<std::mutex> lock(mtx);
    return state;
}

} // namespace holiccam

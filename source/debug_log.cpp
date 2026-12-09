#include "debug_log.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <sys/stat.h>

namespace {

constexpr const char* kLogPath = "sdmc:/3ds/FlashGamesHub/hub.log";
constexpr const char* kBackupPath = "sdmc:/3ds/FlashGamesHub/hub.log.1";
constexpr long kMaxLogBytes = 64 * 1024;
std::atomic_flag gLogLock = ATOMIC_FLAG_INIT;

bool writeLog(const char* event, bool hasResult, Result result) {
    if (!event || !event[0]) return false;
    while (gLogLock.test_and_set(std::memory_order_acquire)) svcSleepThread(1000000);

    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/FlashGamesHub", 0777);
    struct stat info{};
    const int logStatus = stat(kLogPath, &info);
    if (logStatus == 0 && info.st_size >= kMaxLogBytes) {
        if (std::remove(kBackupPath) != 0 && stat(kBackupPath, &info) == 0) {
            gLogLock.clear(std::memory_order_release);
            return false;
        }
        if (std::rename(kLogPath, kBackupPath) != 0) {
            gLogLock.clear(std::memory_order_release);
            return false;
        }
    } else if (logStatus != 0 && errno != ENOENT) {
        gLogLock.clear(std::memory_order_release);
        return false;
    }

    FILE* file = std::fopen(kLogPath, "ab");
    if (!file) {
        gLogLock.clear(std::memory_order_release);
        return false;
    }
    const std::time_t now = std::time(nullptr);
    const int written = hasResult
        ? std::fprintf(file, "%lld result=0x%08lX %s\n", static_cast<long long>(now),
                       static_cast<unsigned long>(result), event)
        : std::fprintf(file, "%lld %s\n", static_cast<long long>(now), event);
    const bool closeOk = std::fclose(file) == 0;
    const bool ok = written >= 0 && closeOk;
    gLogLock.clear(std::memory_order_release);
    return ok;
}

}

bool logHubEvent(const char* event) {
    return writeLog(event, false, 0);
}

bool logHubResult(const char* event, Result result) {
    return writeLog(event, true, result);
}

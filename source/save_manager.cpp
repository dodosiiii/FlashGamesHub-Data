#include "save_manager.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

bool validGameId(const char* id) {
    if (!id || !id[0] || std::strlen(id) >= 64) return false;
    for (const char* c = id; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) return false;
    }
    return true;
}

bool buildSavePaths(const char* id, char* livePath, std::size_t liveCapacity,
                    char* archivePath, std::size_t archiveCapacity) {
    if (!validGameId(id)) return false;
    const int liveLength = std::snprintf(livePath, liveCapacity, "sdmc:/3ds/flash3ds/%s", id);
    const int archiveLength = std::snprintf(archivePath, archiveCapacity,
                                            "sdmc:/3ds/FlashGamesHub/saves/%s", id);
    return liveLength > 0 && static_cast<std::size_t>(liveLength) < liveCapacity &&
           archiveLength > 0 && static_cast<std::size_t>(archiveLength) < archiveCapacity;
}

bool removeDirectoryContents(const char* path) {
    DIR* directory = opendir(path);
    if (!directory) return errno == ENOENT;
    bool ok = true;
    dirent* entry = nullptr;
    while ((entry = readdir(directory)) != nullptr) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
        char child[512];
        const int length = std::snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(child)) {
            ok = false;
            continue;
        }
        struct stat info{};
        if (stat(child, &info) != 0) {
            ok = false;
        } else if (S_ISDIR(info.st_mode)) {
            if (!removeDirectoryContents(child) || rmdir(child) != 0) ok = false;
        } else if (std::remove(child) != 0) {
            ok = false;
        }
    }
    if (closedir(directory) != 0) ok = false;
    return ok;
}

}

bool exportGameSaves(const char* gameId) {
    char livePath[192];
    char archivePath[192];
    if (!buildSavePaths(gameId, livePath, sizeof(livePath), archivePath, sizeof(archivePath))) return false;

    struct stat liveInfo{};
    if (stat(livePath, &liveInfo) != 0) return errno == ENOENT;
    if (!S_ISDIR(liveInfo.st_mode)) return false;

    struct stat archiveInfo{};
    if (stat(archivePath, &archiveInfo) == 0) return false;
    if (errno != ENOENT) return false;
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/FlashGamesHub", 0777);
    mkdir("sdmc:/3ds/FlashGamesHub/saves", 0777);
    return std::rename(livePath, archivePath) == 0;
}

bool restoreGameSaves(const char* gameId) {
    char livePath[192];
    char archivePath[192];
    if (!buildSavePaths(gameId, livePath, sizeof(livePath), archivePath, sizeof(archivePath))) return false;

    struct stat archiveInfo{};
    if (stat(archivePath, &archiveInfo) != 0) return errno == ENOENT;
    if (!S_ISDIR(archiveInfo.st_mode)) return false;

    struct stat liveInfo{};
    if (stat(livePath, &liveInfo) == 0) return false;
    if (errno != ENOENT) return false;
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/flash3ds", 0777);
    return std::rename(archivePath, livePath) == 0;
}

bool deleteGameSaveArchive(const char* gameId) {
    char livePath[192];
    char archivePath[192];
    if (!buildSavePaths(gameId, livePath, sizeof(livePath), archivePath, sizeof(archivePath))) return false;
    (void)livePath;
    struct stat info{};
    if (stat(archivePath, &info) != 0) return errno == ENOENT;
    if (!S_ISDIR(info.st_mode) || !removeDirectoryContents(archivePath)) return false;
    return rmdir(archivePath) == 0;
}

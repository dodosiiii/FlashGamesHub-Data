#include "save_manager.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(_WIN32)
#include <direct.h>
#endif

namespace {

#if defined(FLASHGAMESHUB_TEST_PATHS)
constexpr const char* kLiveDirectory = "save-manager-test-data/flash3ds";
constexpr const char* kArchiveDirectory = "save-manager-test-data/FlashGamesHub/saves";
constexpr const char* kTestRoot = "save-manager-test-data";
constexpr const char* kSdDirectory = "save-manager-test-data";
constexpr const char* kHubDirectory = "save-manager-test-data/FlashGamesHub";
constexpr const char* kSavesDirectory = "save-manager-test-data/FlashGamesHub/saves";
constexpr const char* kLiveParentDirectory = "save-manager-test-data/flash3ds";
#else
constexpr const char* kLiveDirectory = "sdmc:/3ds/flash3ds";
constexpr const char* kArchiveDirectory = "sdmc:/3ds/FlashGamesHub/saves";
constexpr const char* kSdDirectory = "sdmc:/3ds";
constexpr const char* kHubDirectory = "sdmc:/3ds/FlashGamesHub";
constexpr const char* kSavesDirectory = "sdmc:/3ds/FlashGamesHub/saves";
constexpr const char* kLiveParentDirectory = "sdmc:/3ds/flash3ds";
#endif

int makeDirectory(const char* path) {
#if defined(_WIN32)
    return _mkdir(path);
#else
    return mkdir(path, 0777);
#endif
}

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
    const int liveLength = std::snprintf(livePath, liveCapacity, "%s/%s", kLiveDirectory, id);
    const int archiveLength = std::snprintf(archivePath, archiveCapacity, "%s/%s", kArchiveDirectory, id);
    return liveLength > 0 && static_cast<std::size_t>(liveLength) < liveCapacity &&
           archiveLength > 0 && static_cast<std::size_t>(archiveLength) < archiveCapacity;
}

bool ensureDirectory(const char* path) {
    struct stat info{};
    if (stat(path, &info) == 0) return S_ISDIR(info.st_mode);
    if (errno != ENOENT || makeDirectory(path) != 0) return false;
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

bool ensureSaveDirectories(bool archive) {
#if defined(FLASHGAMESHUB_TEST_PATHS)
    if (!ensureDirectory(kTestRoot)) return false;
#endif
    if (!ensureDirectory(kSdDirectory)) return false;
    if (archive) {
        return ensureDirectory(kHubDirectory) && ensureDirectory(kSavesDirectory);
    }
    return ensureDirectory(kLiveParentDirectory);
}

bool directoryHasEntries(const char* path) {
    DIR* directory = opendir(path);
    if (!directory) return errno != ENOENT;  // dans le doute, on considere qu'il y a des donnees
    bool found = false;
    while (dirent* entry = readdir(directory)) {
        if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0) {
            found = true;
            break;
        }
    }
    closedir(directory);
    return found;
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

bool replaceDirectory(const char* source, const char* target) {
    char backupPath[512];
    const int backupLength = std::snprintf(backupPath, sizeof(backupPath), "%s.replacement-backup", target);
    if (backupLength <= 0 || static_cast<std::size_t>(backupLength) >= sizeof(backupPath)) return false;

    struct stat targetInfo{};
    errno = 0;
    const bool targetExists = stat(target, &targetInfo) == 0;
    if (!targetExists && errno != ENOENT) return false;
    if (targetExists && !S_ISDIR(targetInfo.st_mode)) return false;

    struct stat backupInfo{};
    errno = 0;
    const bool backupExists = stat(backupPath, &backupInfo) == 0;
    if (!backupExists && errno != ENOENT) return false;
    if (backupExists && targetExists) {
        // Reste d'un remplacement interrompu : on le met de cote (sans rien
        // supprimer), sinon toutes les operations suivantes echouent.
        char asidePath[544];
        std::snprintf(asidePath, sizeof(asidePath), "%s.old-%lu", backupPath,
                      static_cast<unsigned long>(std::time(nullptr)));
        if (std::rename(backupPath, asidePath) != 0) return false;
    } else if (backupExists) {
        if ( !S_ISDIR(backupInfo.st_mode) || std::rename(backupPath, target) != 0) return false;
        targetInfo = backupInfo;
    }

    const bool hadTarget = targetExists || backupExists;  // backup restaure ou cible presente
    if (hadTarget && std::rename(target, backupPath) != 0) return false;
    if (std::rename(source, target) != 0) {
        if (hadTarget) std::rename(backupPath, target);
        return false;
    }
    if (hadTarget && removeDirectoryContents(backupPath)) rmdir(backupPath);
    return true;
}

}

bool exportGameSaves(const char* gameId) {
    char livePath[192];
    char archivePath[192];
    if (!buildSavePaths(gameId, livePath, sizeof(livePath), archivePath, sizeof(archivePath))) return false;

    struct stat liveInfo{};
    if (stat(livePath, &liveInfo) != 0) return errno == ENOENT;
    if (!S_ISDIR(liveInfo.st_mode)) return false;
    // Un dossier vide (cree par le jeu avant toute sauvegarde) ne doit jamais
    // remplacer une archive qui, elle, contient peut-etre une progression.
    if (!directoryHasEntries(livePath)) return true;

    if (!ensureSaveDirectories(true)) return false;
    return replaceDirectory(livePath, archivePath);
}

bool restoreGameSaves(const char* gameId) {
    char livePath[192];
    char archivePath[192];
    if (!buildSavePaths(gameId, livePath, sizeof(livePath), archivePath, sizeof(archivePath))) return false;

    struct stat archiveInfo{};
    if (stat(archivePath, &archiveInfo) != 0) return errno == ENOENT;
    if (!S_ISDIR(archiveInfo.st_mode)) return false;

    if (!ensureSaveDirectories(false)) return false;
    // Des sauvegardes existent deja : elles sont plus recentes que l'archive,
    // ne jamais les ecraser (l'archive est conservee).
    struct stat liveInfo{};
    if (stat(livePath, &liveInfo) == 0 && S_ISDIR(liveInfo.st_mode) && directoryHasEntries(livePath)) return true;
    return replaceDirectory(archivePath, livePath);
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

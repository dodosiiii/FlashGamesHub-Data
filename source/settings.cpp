#include "settings.hpp"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace {

constexpr const char* kDirectory = "sdmc:/3ds/FlashGamesHub";
constexpr const char* kSettingsPath = "sdmc:/3ds/FlashGamesHub/settings.txt";
constexpr const char* kTemporaryPath = "sdmc:/3ds/FlashGamesHub/settings.txt.tmp";
constexpr const char* kBackupPath = "sdmc:/3ds/FlashGamesHub/settings.txt.bak";

FILE* openSettingsFile() {
    FILE* file = std::fopen(kSettingsPath, "rb");
    return file ? file : std::fopen(kBackupPath, "rb");
}

bool replaceSettingsFile() {
    struct stat targetInfo{};
    const bool hadPrevious = stat(kSettingsPath, &targetInfo) == 0;
    if (hadPrevious) {
        if (std::remove(kBackupPath) != 0) {
            struct stat backupInfo{};
            if (stat(kBackupPath, &backupInfo) == 0) return false;
        }
        if (std::rename(kSettingsPath, kBackupPath) != 0) return false;
    }
    if (std::rename(kTemporaryPath, kSettingsPath) != 0) {
        if (hadPrevious) std::rename(kBackupPath, kSettingsPath);
        return false;
    }
    std::remove(kBackupPath);
    return true;
}

}

void loadHubSettings(HubSettings* settings) {
    if (!settings) return;
    FILE* file = openSettingsFile();
    if (!file) {
        u8 systemLanguage = CFG_LANGUAGE_FR;
        if (R_SUCCEEDED(cfguInit())) {
            if (R_SUCCEEDED(CFGU_GetSystemLanguage(&systemLanguage))) {
                settings->language = systemLanguage == CFG_LANGUAGE_FR ? 0 :
                                     systemLanguage == CFG_LANGUAGE_IT ? 2 :
                                     systemLanguage == CFG_LANGUAGE_ES ? 3 : 1;
            }
            cfguExit();
        }
        return;
    }
    char line[96]{};
    while (std::fgets(line, sizeof(line), file)) {
        std::size_t length = std::strlen(line);
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = '\0';
        if (std::strcmp(line, "en") == 0 || std::strcmp(line, "lang=en") == 0) settings->language = 1;
        else if (std::strcmp(line, "fr") == 0 || std::strcmp(line, "lang=fr") == 0) settings->language = 0;
        else if (std::strcmp(line, "lang=it") == 0) settings->language = 2;
        else if (std::strcmp(line, "lang=es") == 0) settings->language = 3;
        else if (std::strcmp(line, "auto_updates=0") == 0) settings->autoCheckUpdates = false;
        else if (std::strcmp(line, "auto_updates=1") == 0) settings->autoCheckUpdates = true;
        else if (std::strcmp(line, "format=cia") == 0) settings->defaultCiaFormat = true;
        else if (std::strcmp(line, "format=3dsx") == 0) settings->defaultCiaFormat = false;
        else if (std::strcmp(line, "sort=name") == 0) settings->storeSortMode = 1;
        else if (std::strcmp(line, "sort=size") == 0) settings->storeSortMode = 2;
        else if (std::strcmp(line, "sort=status") == 0) settings->storeSortMode = 0;
        else if (std::strcmp(line, "sort=date") == 0) settings->storeSortMode = 3;
        else if (std::strcmp(line, "contrast=1") == 0) settings->highContrast = true;
        else if (std::strcmp(line, "contrast=0") == 0) settings->highContrast = false;
        else if (std::strcmp(line, "large_text=1") == 0) settings->largeText = true;
        else if (std::strcmp(line, "large_text=0") == 0) settings->largeText = false;
    }
    std::fclose(file);
}

bool saveHubSettings(const HubSettings& settings) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(kDirectory, 0777);
    FILE* file = std::fopen(kTemporaryPath, "wb");
    if (!file) return false;
    const char* sortMode = settings.storeSortMode == 1 ? "name" :
                           settings.storeSortMode == 2 ? "size" :
                           settings.storeSortMode == 3 ? "date" : "status";
    bool ok = std::fprintf(file, "lang=%s\nauto_updates=%u\nformat=%s\nsort=%s\ncontrast=%u\nlarge_text=%u\n",
                           settings.language == 1 ? "en" : settings.language == 2 ? "it" :
                           settings.language == 3 ? "es" : "fr", settings.autoCheckUpdates ? 1u : 0u,
                           settings.defaultCiaFormat ? "cia" : "3dsx", sortMode,
                           settings.highContrast ? 1u : 0u, settings.largeText ? 1u : 0u) >= 0;
    if (std::fclose(file) != 0) ok = false;
    if (ok) ok = replaceSettingsFile();
    if (!ok) std::remove(kTemporaryPath);
    return ok;
}

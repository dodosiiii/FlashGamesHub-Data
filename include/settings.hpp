#pragma once

#include <3ds.h>

struct HubSettings {
    int language = 0;
    bool autoCheckUpdates = true;
    bool defaultCiaFormat = false;
    int storeSortMode = 0;
    bool highContrast = false;
    bool largeText = false;
};

void loadHubSettings(HubSettings* settings);
bool saveHubSettings(const HubSettings& settings);

#pragma once

#include "catalog.hpp"

#include <cstddef>

bool loadInstalledGamesFromSd(InstalledGameList* output);
bool serializeInstalledGamesJson(const InstalledGameList& games, char* output, std::size_t capacity,
                                 std::size_t* outLength);
bool registerInstalledGame(InstalledGameList* games, const char* id, const char* version, u32 sizeBytes,
                           const char* format = "3dsx", u64 titleId = 0);
bool unregisterInstalledGame(InstalledGameList* games, const char* id);
bool restoreInstalledGameList(InstalledGameList* games, const InstalledGameList* previous);
bool markInstalledGamePlayed(InstalledGameList* games, const char* id, u64 timestamp);

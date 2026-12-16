#include "catalog.hpp"
#include "installed_games.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>

namespace {

int gFailures = 0;

void check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++gFailures;
}

std::string catalogWithSchema(unsigned schemaVersion, const char* extraGameFields = "") {
    std::ostringstream json;
    json << "{\"schema_version\":" << schemaVersion
         << ",\"catalog_version\":7,\"future\":{\"array\":[true,null,{\"x\":1}]},\"games\":["
         << "{\"id\":\"sample\",\"name\":\"Sample\",\"status\":\"unavailable\","
            "\"compatibility\":{\"3ds\":\"unverified\",\"new_3ds\":\"supported\"},"
         << extraGameFields << "}]}";
    return json.str();
}

void testFutureSchemaAndUnknownFields() {
    const std::string json = catalogWithSchema(900, "\"added_at\":1700000000,\"release_notes\":\"Fixes\"");
    GameCatalog catalog{};
    check(parseCatalogJson(json.c_str(), json.size(), &catalog), "future schema and unknown fields parse");
    check(catalog.count == 1 && catalog.catalogVersion == 7, "parsed catalog metadata");
    check(catalog.games[0].addedAt == 1700000000ULL, "added_at parsed");
    check(std::string(catalog.games[0].releaseNotes) == "Fixes", "game release notes parsed");
}

void testDuplicateCatalogReleaseIdentity() {
    CatalogGame first{};
    CatalogGame duplicate{};
    std::strcpy(first.name, "The Binding of Isaac");
    std::strcpy(duplicate.name, first.name);
    std::strcpy(first.downloadUrl, "https://example.test/isaac.3dsx");
    std::strcpy(duplicate.downloadUrl, first.downloadUrl);
    std::strcpy(first.sha256, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    std::strcpy(duplicate.sha256, first.sha256);
    std::strcpy(first.ciaUrl, "https://example.test/isaac.cia");
    std::strcpy(duplicate.ciaUrl, first.ciaUrl);
    std::strcpy(first.ciaSha256, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    std::strcpy(duplicate.ciaSha256, first.ciaSha256);

    check(catalogGamesShareRelease(first, duplicate),
          "entries with the same title and package hashes are duplicates");
    duplicate.ciaSha256[0] = 'c';
    check(!catalogGamesShareRelease(first, duplicate),
          "entries with different CIA hashes remain separate");
    CatalogGame withoutPackages{};
    std::strcpy(withoutPackages.name, first.name);
    check(!catalogGamesShareRelease(first, withoutPackages),
          "entries without package identity are not deduplicated");
}

void testDownloadHostRestriction() {
    const std::string json = catalogWithSchema(
        1, "\"download_url\":\"https://attacker.example/file.3dsx\"");
    GameCatalog catalog{};
    check(!parseCatalogJson(json.c_str(), json.size(), &catalog), "unapproved download host rejected");
    check(catalog.count == 0, "failed parse clears partial catalog");

    const std::string spoofed = catalogWithSchema(
        1, "\"download_url\":\"https://github.com.evil/spidychoipro/Age-of-War-3DS/file.3dsx\"");
    check(!parseCatalogJson(spoofed.c_str(), spoofed.size(), &catalog),
          "lookalike GitHub host rejected");
}

void testPublishedDownloadHosts() {
    const char* urls[] = {
        "https://media.githubusercontent.com/media/dodosiiii/FlashGamesHub-Data/main/game%20final/smash/10.3dsx",
        "https://github.com/spidychoipro/Age-of-War-3DS/releases/download/v0.3.1/aow3ds.3dsx",
        "https://github.com/flashporter/anodyne/releases/download/latest/anodyne.3dsx",
    };
    for (const char* url : urls) {
        const std::string extra = std::string("\"download_url\":\"") + url + "\"";
        const std::string json = catalogWithSchema(1, extra.c_str());
        GameCatalog catalog{};
        check(parseCatalogJson(json.c_str(), json.size(), &catalog),
              "approved published package host accepted");
    }

    const std::string unlistedFlashporter =
        "\"download_url\":\"https://github.com/flashporter/unlisted-game/releases/download/latest/game.3dsx\"";
    const std::string json = catalogWithSchema(1, unlistedFlashporter.c_str());
    GameCatalog catalog{};
    check(!parseCatalogJson(json.c_str(), json.size(), &catalog),
          "unlisted Flashporter release repository rejected");
}

void testCatalogCapacityAndVersionComparison() {
    std::ostringstream json;
    json << "{\"schema_version\":1,\"catalog_version\":8,\"games\":[";
    for (std::size_t i = 0; i <= GameCatalog::kMaxGames; ++i) {
        if (i) json << ',';
        json << "{\"id\":\"game-" << i
             << "\",\"name\":\"Game\",\"status\":\"unavailable\","
                "\"compatibility\":{\"3ds\":\"unverified\",\"new_3ds\":\"unverified\"}}";
    }
    json << "]}";
    const std::string oversized = json.str();
    GameCatalog catalog{};
    check(!parseCatalogJson(oversized.c_str(), oversized.size(), &catalog), "game count limit enforced");
    check(catalogParseWasTooLarge(), "game count limit reports oversized catalog");
    check(compareVersions("1.2.3", "1.2.2") > 0, "numeric versions compare numerically");
    check(compareVersions("1.2.3-beta", "1.2.3") < 0, "prerelease sorts before release");
    check(compareVersions("0.3", "0.2.3-dev") > 0, "two-component release sorts after prerelease");
    check(compareVersions("0.3", "0.3.0") == 0, "missing patch version defaults to zero");
}

void testHubManifestWithTwoComponentVersion() {
    const char* json =
        "{\"schema_version\":1,\"published\":true,\"latest_version\":\"0.3\","
        "\"minimum_supported_version\":\"0.2.3-dev\","
        "\"cia_url\":\"https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/"
        "github-upload/flash-games-hub-v0.3/FlashGamesHub.cia\","
        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "\"release_notes\":\"Release\"}";
    HubManifest manifest{};
    check(parseHubManifestJson(json, std::strlen(json), &manifest),
          "Hub manifest accepts its published two-component version");
    check(std::string(manifest.latestVersion) == "0.3",
          "two-component Hub version is preserved");
}

void testHubReleaseUrlAccepted() {
    const char* json =
        "{\"schema_version\":1,\"published\":true,\"latest_version\":\"0.3.1\","
        "\"minimum_supported_version\":\"0.2.3-dev\","
        "\"cia_url\":\"https://github.com/dodosiiii/FlashGamesHub-Data/releases/download/"
        "V0.3.1/FlashGamesHub.cia\","
        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "\"release_notes\":\"Release\"}";
    HubManifest manifest{};
    check(parseHubManifestJson(json, std::strlen(json), &manifest),
          "Hub release asset URL accepted");
}

void testInstalledSchemaMigration() {
    const char* legacy =
        "{\"schema_version\":2,\"games\":[{\"id\":\"sample\",\"version\":\"1.0.0\","
        "\"size_bytes\":10}]}";
    InstalledGameList games{};
    check(parseInstalledGamesJson(legacy, std::strlen(legacy), &games), "legacy installed schema parses");
    check(games.count == 1 && games.games[0].lastPlayed == 0, "legacy last-played defaults safely");

    const char* current =
        "{\"schema_version\":3,\"games\":[{\"id\":\"sample\",\"version\":\"1.0.0\","
        "\"size_bytes\":10,\"last_played\":1700000000}]}";
    check(parseInstalledGamesJson(current, std::strlen(current), &games), "current installed schema parses");
    check(games.games[0].lastPlayed == 1700000000ULL, "last-played timestamp parsed");
}

void testInstalledListSerialization() {
    InstalledGameList games{};
    games.count = 2;
    std::strcpy(games.games[0].id, "alpha");
    std::strcpy(games.games[0].version, "1.2.3");
    std::strcpy(games.games[0].format, "3dsx");
    games.games[0].sizeBytes = 1234;
    games.games[0].lastPlayed = 1700000000ULL;
    std::strcpy(games.games[1].id, "beta");
    std::strcpy(games.games[1].version, "2.0.0");
    std::strcpy(games.games[1].format, "cia");
    games.games[1].titleId = 0x0004000001234500ULL;

    char json[512];
    std::size_t length = 0;
    check(serializeInstalledGamesJson(games, json, sizeof(json), &length),
          "installed game list serializes");
    check(length > 0 && json[length] == '\0', "serialized list is terminated at reported length");
    check(std::strstr(json, "\"schema_version\":3") != nullptr &&
          std::strstr(json, "\"last_played\":1700000000") != nullptr,
          "serialized list contains current schema and last-played value");

    InstalledGameList parsed{};
    check(parseInstalledGamesJson(json, length, &parsed) && parsed.count == 2 &&
          parsed.games[1].titleId == games.games[1].titleId,
          "serialized list round-trips through installed parser");

    length = 99;
    check(!serializeInstalledGamesJson(games, json, 8, &length) && length == 0,
          "insufficient output capacity is rejected");
    std::strcpy(games.games[0].id, "../invalid");
    check(!serializeInstalledGamesJson(games, json, sizeof(json), &length),
          "invalid installed game ID is rejected");
}

void testInstalledListRecovery() {
    const std::filesystem::path directory = "installed-games-test-data/FlashGamesHub";
    std::error_code error;
    std::filesystem::remove_all("installed-games-test-data", error);
    std::filesystem::create_directories(directory);
    {
        std::ofstream primary(directory / "installed.json");
        primary << "{broken";
    }

    InstalledGameList games{};
    check(loadInstalledGamesFromSd(&games) && games.count == 0,
          "corrupt installed list without a backup recovers as empty");
    {
        std::ifstream repaired(directory / "installed.json");
        const std::string repairedJson((std::istreambuf_iterator<char>(repaired)),
                                       std::istreambuf_iterator<char>());
        check(parseInstalledGamesJson(repairedJson.c_str(), repairedJson.size(), &games) && games.count == 0,
              "corrupt installed list is replaced by a valid empty registry");
    }

    std::filesystem::remove_all("installed-games-test-data", error);
    std::filesystem::create_directories(directory);
    {
        std::ofstream primary(directory / "installed.json");
        primary << "{broken";
        std::ofstream backup(directory / "installed.json.bak");
        backup << "{\"schema_version\":3,\"games\":[{\"id\":\"sample\",\"version\":\"1.0.0\","
                  "\"size_bytes\":10}]}";
    }
    {
        std::ifstream backup(directory / "installed.json.bak");
        const std::string backupJson((std::istreambuf_iterator<char>(backup)), std::istreambuf_iterator<char>());
        check(parseInstalledGamesJson(backupJson.c_str(), backupJson.size(), &games) && games.count == 1,
              "installed-list backup fixture is valid");
    }
    check(loadInstalledGamesFromSd(&games) && games.count == 1 &&
          std::strcmp(games.games[0].id, "sample") == 0,
          "valid installed-list backup replaces corrupt primary");
    std::filesystem::remove_all("installed-games-test-data", error);
}

void testMalformedInputFuzzSmoke() {
    unsigned state = 0xC0FFEEu;
    for (unsigned sample = 0; sample < 256; ++sample) {
        std::string input;
        const unsigned length = sample % 64;
        for (unsigned i = 0; i < length; ++i) {
            state = state * 1664525u + 1013904223u;
            input.push_back(static_cast<char>(32 + (state % 95)));
        }
        GameCatalog catalog{};
        if (!parseCatalogJson(input.c_str(), input.size(), &catalog)) {
            check(catalog.count == 0, "malformed parse leaves no partial catalog");
        }
    }
}

void testCatalogFile(const char* path) {
    std::ifstream file(path, std::ios::binary);
    check(file.good(), "project catalog file can be read");
    if (!file) return;

    const std::string json((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    GameCatalog catalog{};
    check(parseCatalogJson(json.c_str(), json.size(), &catalog),
          "project catalog parses with the runtime parser");
    check(catalog.count > 0, "project catalog contains games");
}

}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) testCatalogFile(argv[i]);
    testFutureSchemaAndUnknownFields();
    testDuplicateCatalogReleaseIdentity();
    testDownloadHostRestriction();
    testPublishedDownloadHosts();
    testCatalogCapacityAndVersionComparison();
    testHubManifestWithTwoComponentVersion();
    testHubReleaseUrlAccepted();
    testInstalledSchemaMigration();
    testInstalledListSerialization();
    testInstalledListRecovery();
    testMalformedInputFuzzSmoke();
    if (gFailures) return EXIT_FAILURE;
    std::cout << "All catalog tests passed.\n";
    return EXIT_SUCCESS;
}

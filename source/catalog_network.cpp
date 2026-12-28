#include "catalog_network.hpp"
#include "catalog_signature.hpp"
#include "debug_log.hpp"
#include "embedded_romfs.hpp"
#include "installed_games.hpp"
#include "save_manager.hpp"

#include <3ds.h>
#include <3ds/services/am.h>
#include <curl/curl.h>
#include <mbedtls/sha256.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <sys/stat.h>

namespace {

constexpr const char* kCatalogUrl =
    "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/catalog.json";
constexpr const char* kCatalogSignatureUrl =
    "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/catalog.json.sig";
constexpr const char* kHubManifestUrl =
    "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/hub.json";
constexpr const char* kHubSignatureUrl =
    "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/hub.json.sig";
constexpr const char* kScreenshotBaseUrl =
    "https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/";
constexpr const char* kCaBundlePath = "romfs:/ca-bundle.pem";
constexpr const char* kCaBundleFallbackPath = "sdmc:/3ds/FlashGamesHub/ca-bundle.pem";
constexpr const char* kCacheDirectory = "sdmc:/3ds/FlashGamesHub";
constexpr const char* kCachePath = "sdmc:/3ds/FlashGamesHub/catalog.json";
constexpr const char* kCacheTempPath = "sdmc:/3ds/FlashGamesHub/catalog.json.tmp";
constexpr const char* kCacheSignaturePath = "sdmc:/3ds/FlashGamesHub/catalog.json.sig";
constexpr const char* kCacheSignatureTempPath = "sdmc:/3ds/FlashGamesHub/catalog.json.sig.tmp";
constexpr const char* kCatalogEtagPath = "sdmc:/3ds/FlashGamesHub/catalog.etag";
constexpr const char* kCatalogEtagTempPath = "sdmc:/3ds/FlashGamesHub/catalog.etag.tmp";
constexpr const char* kHubCachePath = "sdmc:/3ds/FlashGamesHub/hub.json";
constexpr const char* kHubCacheTempPath = "sdmc:/3ds/FlashGamesHub/hub.json.tmp";
constexpr const char* kHubSignaturePath = "sdmc:/3ds/FlashGamesHub/hub.json.sig";
constexpr const char* kHubSignatureTempPath = "sdmc:/3ds/FlashGamesHub/hub.json.sig.tmp";
constexpr const char* kHubEtagPath = "sdmc:/3ds/FlashGamesHub/hub.etag";
constexpr const char* kHubEtagTempPath = "sdmc:/3ds/FlashGamesHub/hub.etag.tmp";
constexpr const char* kGamesDirectory = "sdmc:/3ds/FlashGamesHub/games";
constexpr const char* kScreenshotsDirectory = "sdmc:/3ds/FlashGamesHub/screenshots";
constexpr const char* kSavesDirectory = "sdmc:/3ds/FlashGamesHub/saves";
constexpr std::size_t kMaxCatalogBytes = 1024 * 1024;
constexpr u32 kMaxHubCiaBytes = 32 * 1024 * 1024;
constexpr u64 kHubTitleId = 0x000400000F64B000ULL;
constexpr u32 kSocBufferSize = 0x100000;
constexpr long kPackageTimeoutMs = 1800000L;
constexpr long kPackageLowSpeedLimit = 1024L;
constexpr long kPackageLowSpeedTime = 120L;
// Libcurl recommande d'ajuster ce tampon pour les gros transferts. 512 Kio
// réduit le nombre d'appels réseau sans augmenter les deux tampons d'écriture SD.
constexpr long kPackageBufferSize = 512L * 1024L;
constexpr std::size_t kPackageFileBufferSize = 256 * 1024;
constexpr std::size_t kPackageWriteBufferSize = 384 * 1024;
enum class PackageBufferState : u8 { Empty, Ready, Writing };

LightLock gStateLock;
bool gLockInitialized = false;
bool gHasPendingCatalog = false;
bool gHasPendingHubManifest = false;
GameCatalog gPendingCatalog{};
HubManifest gPendingHubManifest{};
GameCatalog gWorkerCatalog{};
HubManifest gWorkerHubManifest{};
CatalogUpdateState gState = CatalogUpdateState::Idle;
Thread gDownloadThread = nullptr;
Thread gGamePackageThread = nullptr;
Thread gScreenshotThread = nullptr;
GamePackageState gGamePackageState = GamePackageState::Idle;
struct GamePackageRequest {
    CatalogGame game;
    char format[12];
    bool allowDowngrade;
};
GamePackageRequest gGamePackageRequest{};
GamePackageResult gPendingGamePackageResult{};
bool gHasPendingGamePackageResult = false;
u64 gGamePackageDownloadedBytes = 0;
u64 gGamePackageTotalBytes = 0;
u64 gGamePackageResumeOffset = 0;
struct ScreenshotRequest { char url[256]; char localPath[256]; char tempPath[264]; };
ScreenshotRequest gScreenshotRequest{};
ScreenshotCacheResult gScreenshotResult{};
ScreenshotCacheState gScreenshotState = ScreenshotCacheState::Idle;
bool gHasScreenshotResult = false;
bool gCatalogJobFinished = false;
u32 gMinimumCatalogVersion = 0;
u32* gSocBuffer = nullptr;
bool gSocReady = false;
bool gCurlReady = false;
std::atomic<bool> gCancel{false};
std::atomic<bool> gPackageCancel{false};  // annulation demandee par l'utilisateur

bool packageCancelled() { return gCancel.load() || gPackageCancel.load(); }
std::atomic<bool> gScreenshotCancel{false};
char gResponseBuffer[kMaxCatalogBytes + 1]{};
std::size_t gResponseSize = 0;
bool gResponseTooLarge = false;
char gFetchEtag[256]{};

void setState(CatalogUpdateState state) {
    LightLock_Lock(&gStateLock);
    gState = state;
    LightLock_Unlock(&gStateLock);
}

const char* resolveCaBundlePath() {
    struct stat info{};
    if (stat(kCaBundlePath, &info) == 0 && info.st_size > 0) return kCaBundlePath;
    if (stat(kCaBundleFallbackPath, &info) == 0 &&
        static_cast<std::size_t>(info.st_size) == kEmbeddedCaBundlePemLength) {
        return kCaBundleFallbackPath;
    }
    mkdir("sdmc:/3ds", 0777);
    mkdir(kCacheDirectory, 0777);
    FILE* file = std::fopen(kCaBundleFallbackPath, "wb");
    if (file) {
        std::fwrite(kEmbeddedCaBundlePem, 1, kEmbeddedCaBundlePemLength, file);
        std::fclose(file);
        return kCaBundleFallbackPath;
    }
    return kCaBundlePath;
}

// Lit un fichier entier en memoire (termine par un octet nul). A liberer avec free().
char* readWholeFile(const char* path, std::size_t* outLength) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return nullptr;
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return nullptr;
    }
    const long length = std::ftell(file);
    if (length <= 0 || static_cast<unsigned long>(length) > kMaxCatalogBytes || std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        return nullptr;
    }
    char* buffer = static_cast<char*>(std::malloc(static_cast<std::size_t>(length) + 1));
    if (!buffer) {
        std::fclose(file);
        return nullptr;
    }
    const std::size_t read = std::fread(buffer, 1, static_cast<std::size_t>(length), file);
    std::fclose(file);
    if (read != static_cast<std::size_t>(length)) {
        std::free(buffer);
        return nullptr;
    }
    buffer[read] = '\0';
    *outLength = read;
    return buffer;
}

bool readCatalogFile(const char* path, const char* signaturePath, GameCatalog* output) {
    char backupPath[320];
    char signatureBackupPath[320];
    const int backupLength = std::snprintf(backupPath, sizeof(backupPath), "%s.bak", path);
    const int signatureBackupLength = std::snprintf(signatureBackupPath, sizeof(signatureBackupPath),
                                                    "%s.bak", signaturePath);
    if (backupLength <= 0 || static_cast<std::size_t>(backupLength) >= sizeof(backupPath) ||
        signatureBackupLength <= 0 ||
        static_cast<std::size_t>(signatureBackupLength) >= sizeof(signatureBackupPath)) return false;
    // Document and signature writes are separate; verify every surviving pairing.
    const char* paths[] = {path, backupPath};
    const char* signaturePaths[] = {signaturePath, signatureBackupPath};
    for (std::size_t i = 0; i < 2; ++i) {
        for (std::size_t j = 0; j < 2; ++j) {
            std::size_t length = 0;
            std::size_t signatureLength = 0;
            char* buffer = readWholeFile(paths[i], &length);
            char* signature = readWholeFile(signaturePaths[j], &signatureLength);
            if (!buffer || !signature) {
                std::free(buffer);
                std::free(signature);
                continue;
            }
            const bool valid = verifyManifestSignature(reinterpret_cast<const unsigned char*>(buffer), length,
                                                       reinterpret_cast<const unsigned char*>(signature),
                                                       signatureLength) &&
                               parseCatalogJson(buffer, length, output);
            std::free(buffer);
            std::free(signature);
            if (valid) return true;
        }
    }
    return false;
}

bool readHubManifestFile(const char* path, const char* signaturePath, HubManifest* output) {
    char backupPath[320];
    char signatureBackupPath[320];
    const int backupLength = std::snprintf(backupPath, sizeof(backupPath), "%s.bak", path);
    const int signatureBackupLength = std::snprintf(signatureBackupPath, sizeof(signatureBackupPath),
                                                    "%s.bak", signaturePath);
    if (backupLength <= 0 || static_cast<std::size_t>(backupLength) >= sizeof(backupPath) ||
        signatureBackupLength <= 0 ||
        static_cast<std::size_t>(signatureBackupLength) >= sizeof(signatureBackupPath)) return false;
    // Document and signature writes are separate; verify every surviving pairing.
    const char* paths[] = {path, backupPath};
    const char* signaturePaths[] = {signaturePath, signatureBackupPath};
    for (std::size_t i = 0; i < 2; ++i) {
        for (std::size_t j = 0; j < 2; ++j) {
            std::size_t length = 0;
            std::size_t signatureLength = 0;
            char* buffer = readWholeFile(paths[i], &length);
            char* signature = readWholeFile(signaturePaths[j], &signatureLength);
            if (!buffer || !signature) {
                std::free(buffer);
                std::free(signature);
                continue;
            }
            const bool valid = verifyManifestSignature(reinterpret_cast<const unsigned char*>(buffer), length,
                                                       reinterpret_cast<const unsigned char*>(signature),
                                                       signatureLength) &&
                               parseHubManifestJson(buffer, length, output);
            std::free(buffer);
            std::free(signature);
            if (valid) return true;
        }
    }
    return false;
}

bool saveFileReplacing(const char* tempPath, const char* finalPath, const char* contents, std::size_t length) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(kCacheDirectory, 0777);
    FILE* file = std::fopen(tempPath, "wb");
    if (!file) return false;
    const std::size_t written = std::fwrite(contents, 1, length, file);
    const bool closeOk = std::fclose(file) == 0;
    if (written != length || !closeOk) {
        std::remove(tempPath);
        return false;
    }

    char backupPath[320];
    const int backupLength = std::snprintf(backupPath, sizeof(backupPath), "%s.bak", finalPath);
    if (backupLength <= 0 || static_cast<std::size_t>(backupLength) >= sizeof(backupPath)) {
        std::remove(tempPath);
        return false;
    }
    // Keep the backup so a separately replaced manifest/signature pair can recover.
    struct stat targetInfo{};
    const bool hadPrevious = stat(finalPath, &targetInfo) == 0;
    if (hadPrevious) {
        if (std::remove(backupPath) != 0) {
            struct stat backupInfo{};
            if (stat(backupPath, &backupInfo) == 0) {
                std::remove(tempPath);
                return false;
            }
        }
        if (std::rename(finalPath, backupPath) != 0) {
            std::remove(tempPath);
            return false;
        }
    }
    if (std::rename(tempPath, finalPath) != 0) {
        if (hadPrevious) std::rename(backupPath, finalPath);
        std::remove(tempPath);
        return false;
    }
    return true;
}

std::size_t receiveResponse(char* data, std::size_t itemSize, std::size_t itemCount, void*) {
    if (itemSize != 0 && itemCount > static_cast<std::size_t>(-1) / itemSize) return 0;
    const std::size_t bytes = itemSize * itemCount;
    if (bytes > kMaxCatalogBytes - gResponseSize) {
        gResponseTooLarge = true;
        return 0;
    }
    std::memcpy(gResponseBuffer + gResponseSize, data, bytes);
    gResponseSize += bytes;
    return bytes;
}

// Appelee regulierement par curl : renvoyer une valeur non nulle interrompt le transfert.
int progressCallback(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return gCancel.load() ? 1 : 0;
}

int screenshotProgressCallback(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return (gCancel.load() || gScreenshotCancel.load()) ? 1 : 0;
}

int gamePackageProgressCallback(void*, curl_off_t totalDownload, curl_off_t downloaded, curl_off_t, curl_off_t) {
    if (packageCancelled()) return 1;
    if (gLockInitialized) {
        LightLock_Lock(&gStateLock);
        gGamePackageTotalBytes = totalDownload > 0
            ? gGamePackageResumeOffset + static_cast<u64>(totalDownload)
            : gGamePackageTotalBytes;
        gGamePackageDownloadedBytes = downloaded > 0
            ? gGamePackageResumeOffset + static_cast<u64>(downloaded)
            : gGamePackageResumeOffset;
        LightLock_Unlock(&gStateLock);
    }
    return 0;
}

CURLcode performHttps(CURL* curl) {
    return curl_easy_perform(curl);
}

std::size_t receiveHeader(char* data, std::size_t itemSize, std::size_t itemCount, void*) {
    if (itemSize != 0 && itemCount > static_cast<std::size_t>(-1) / itemSize) return 0;
    const std::size_t bytes = itemSize * itemCount;
    constexpr char kEtagHeader[] = "ETag:";
    if (bytes < sizeof(kEtagHeader) - 1) return bytes;
    bool isEtag = true;
    for (std::size_t i = 0; i < sizeof(kEtagHeader) - 1; ++i) {
        char actual = data[i];
        char expected = kEtagHeader[i];
        if (actual >= 'a' && actual <= 'z') actual = static_cast<char>(actual - 'a' + 'A');
        if (expected >= 'a' && expected <= 'z') expected = static_cast<char>(expected - 'a' + 'A');
        if (actual != expected) isEtag = false;
    }
    if (!isEtag) return bytes;
    std::size_t start = sizeof(kEtagHeader) - 1;
    while (start < bytes && (data[start] == ' ' || data[start] == '\t')) ++start;
    std::size_t end = bytes;
    while (end > start && (data[end - 1] == '\r' || data[end - 1] == '\n' || data[end - 1] == ' ')) --end;
    const std::size_t length = end - start;
    if (length == 0 || length >= sizeof(gFetchEtag)) return bytes;
    std::memcpy(gFetchEtag, data + start, length);
    gFetchEtag[length] = '\0';
    return bytes;
}

enum class FetchResult { Failed, Modified, NotModified };

bool readEtag(const char* path, char* output, std::size_t capacity) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    const std::size_t read = std::fread(output, 1, capacity - 1, file);
    const bool ok = std::fclose(file) == 0 && read > 0;
    output[ok ? read : 0] = '\0';
    return ok;
}

// raw.githubusercontent.com met chaque fichier en cache ~5 min de facon independante :
// juste apres un push, catalog.json et catalog.json.sig peuvent venir de versions
// differentes et la signature echoue. Une cle de cache par minute force les deux
// fichiers a etre recuperes ensemble depuis l'origine.
void buildFreshUrl(char* output, std::size_t capacity, const char* url) {
    const unsigned long bucket = static_cast<unsigned long>(osGetTime() / 60000ULL);
    std::snprintf(output, capacity, "%s?cb=%lu", url, bucket);
}

FetchResult fetch(CURL* curl, const char* url, const char* etagPath) {
    char previousEtag[256]{};
    struct curl_slist* headers = nullptr;
    if (etagPath && readEtag(etagPath, previousEtag, sizeof(previousEtag))) {
        char conditionalHeader[288];
        std::snprintf(conditionalHeader, sizeof(conditionalHeader), "If-None-Match: %s", previousEtag);
        headers = curl_slist_append(headers, conditionalHeader);
        if (!headers) return FetchResult::Failed;
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, receiveHeader);
    gResponseTooLarge = false;
    for (int attempt = 0; attempt < 2 && !gCancel.load(); ++attempt) {
        gResponseSize = 0;
        gResponseBuffer[0] = '\0';
        gFetchEtag[0] = '\0';
        curl_easy_setopt(curl, CURLOPT_URL, url);
        const CURLcode result = performHttps(curl);
        long responseCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
        gResponseBuffer[gResponseSize] = '\0';
        if (result == CURLE_OK && responseCode == 304) {
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
            curl_slist_free_all(headers);
            return FetchResult::NotModified;
        }
        if (result == CURLE_OK && responseCode == 200 && gResponseSize > 0) {
            curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
            curl_slist_free_all(headers);
            return FetchResult::Modified;
        }
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
    curl_slist_free_all(headers);
    return FetchResult::Failed;
}

bool fetchDocumentSignature(CURL* curl, const char* url, const unsigned char* contents,
                            std::size_t contentsLength, unsigned char* signature,
                            std::size_t signatureCapacity, std::size_t* signatureLength) {
    char freshUrl[320];
    buildFreshUrl(freshUrl, sizeof(freshUrl), url);
    if (!contents || !signature || !signatureLength ||
        fetch(curl, freshUrl, nullptr) != FetchResult::Modified ||
        gResponseSize == 0 || gResponseSize > signatureCapacity) return false;
    std::memcpy(signature, gResponseBuffer, gResponseSize);
    *signatureLength = gResponseSize;
    return verifyManifestSignature(contents, contentsLength, signature, *signatureLength);
}

void downloadWorker(void*) {
    bool validCatalog = false;
    bool validHubManifest = false;
    CatalogUpdateState catalogFailureState = CatalogUpdateState::Unavailable;
    CURL* curl = curl_easy_init();
    if (curl) {
                curl_easy_setopt(curl, CURLOPT_CAINFO, resolveCaBundlePath());
                curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 30000L);
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");  // gzip si disponible : catalogue plus rapide a charger
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "FlashGamesHub/" HUB_VERSION);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveResponse);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressCallback);

        // Le catalogue et le manifeste du Hub sont independants : l'echec de l'un
        // ne doit pas empecher de recuperer l'autre.
        char catalogFreshUrl[320];
        buildFreshUrl(catalogFreshUrl, sizeof(catalogFreshUrl), kCatalogUrl);
        FetchResult catalogResult = fetch(curl, catalogFreshUrl, kCatalogEtagPath);
        if (catalogResult == FetchResult::NotModified &&
            !readCatalogFile(kCachePath, kCacheSignaturePath, &gWorkerCatalog)) {
            std::remove(kCatalogEtagPath);
            catalogResult = fetch(curl, catalogFreshUrl, kCatalogEtagPath);
        }
        if (catalogResult == FetchResult::NotModified) {
            validCatalog = readCatalogFile(kCachePath, kCacheSignaturePath, &gWorkerCatalog);
            if (validCatalog && gWorkerCatalog.catalogVersion < gMinimumCatalogVersion) {
                validCatalog = false;
                catalogFailureState = CatalogUpdateState::RollbackRejected;
            }
        } else if (catalogResult == FetchResult::Modified) {
            const std::size_t catalogLength = gResponseSize;
            char catalogEtag[sizeof(gFetchEtag)];
            std::snprintf(catalogEtag, sizeof(catalogEtag), "%s", gFetchEtag);
            unsigned char* catalogContents = static_cast<unsigned char*>(std::malloc(catalogLength + 1));
            unsigned char signature[256];
            std::size_t signatureLength = 0;
            if (catalogContents) {
                std::memcpy(catalogContents, gResponseBuffer, catalogLength);
                catalogContents[catalogLength] = '\0';
                const bool signatureValid = fetchDocumentSignature(
                    curl, kCatalogSignatureUrl, catalogContents, catalogLength,
                    signature, sizeof(signature), &signatureLength);
                if (!signatureValid) {
                    catalogFailureState = CatalogUpdateState::InvalidSignature;
                    logHubEvent("Catalog signature verification failed");
                } else if (!parseCatalogJson(reinterpret_cast<const char*>(catalogContents),
                                             catalogLength, &gWorkerCatalog)) {
                    catalogFailureState = catalogParseWasTooLarge()
                        ? CatalogUpdateState::CatalogTooLarge : CatalogUpdateState::InvalidCatalog;
                } else if (gWorkerCatalog.catalogVersion < gMinimumCatalogVersion) {
                    catalogFailureState = CatalogUpdateState::RollbackRejected;
                } else {
                    validCatalog = true;
                    const bool signatureCached = saveFileReplacing(
                        kCacheSignatureTempPath, kCacheSignaturePath,
                        reinterpret_cast<const char*>(signature), signatureLength);
                    const bool catalogCached = saveFileReplacing(
                        kCacheTempPath, kCachePath,
                        reinterpret_cast<const char*>(catalogContents), catalogLength);
                    if (!signatureCached || !catalogCached)
                        logHubEvent("Catalog cache update failed");
                    if (signatureCached && catalogCached && catalogEtag[0] &&
                        !saveFileReplacing(kCatalogEtagTempPath, kCatalogEtagPath,
                                           catalogEtag, std::strlen(catalogEtag)))
                        logHubEvent("Catalog ETag cache update failed");
                }
            }
            std::free(catalogContents);
        } else if (gResponseTooLarge) {
            catalogFailureState = CatalogUpdateState::CatalogTooLarge;
        }
        if (!gCancel.load()) {
            char hubFreshUrl[320];
            buildFreshUrl(hubFreshUrl, sizeof(hubFreshUrl), kHubManifestUrl);
            FetchResult hubResult = fetch(curl, hubFreshUrl, kHubEtagPath);
            if (hubResult == FetchResult::NotModified &&
                !readHubManifestFile(kHubCachePath, kHubSignaturePath, &gWorkerHubManifest)) {
                std::remove(kHubEtagPath);
                hubResult = fetch(curl, hubFreshUrl, kHubEtagPath);
            }
            if (hubResult == FetchResult::NotModified) {
                validHubManifest = readHubManifestFile(kHubCachePath, kHubSignaturePath, &gWorkerHubManifest);
            } else if (hubResult == FetchResult::Modified) {
                const std::size_t hubLength = gResponseSize;
                char hubEtag[sizeof(gFetchEtag)];
                std::snprintf(hubEtag, sizeof(hubEtag), "%s", gFetchEtag);
                unsigned char* hubContents = static_cast<unsigned char*>(std::malloc(hubLength + 1));
                unsigned char signature[256];
                std::size_t signatureLength = 0;
                if (hubContents) {
                    std::memcpy(hubContents, gResponseBuffer, hubLength);
                    hubContents[hubLength] = '\0';
                    const bool signatureValid = fetchDocumentSignature(
                        curl, kHubSignatureUrl, hubContents, hubLength,
                        signature, sizeof(signature), &signatureLength);
                    if (!signatureValid) logHubEvent("Hub manifest signature verification failed");
                    if (signatureValid &&
                        parseHubManifestJson(reinterpret_cast<const char*>(hubContents),
                                             hubLength, &gWorkerHubManifest)) {
                        validHubManifest = true;
                        const bool signatureCached = saveFileReplacing(
                            kHubSignatureTempPath, kHubSignaturePath,
                            reinterpret_cast<const char*>(signature), signatureLength);
                        const bool manifestCached = saveFileReplacing(
                            kHubCacheTempPath, kHubCachePath, reinterpret_cast<const char*>(hubContents), hubLength);
                        if (!signatureCached || !manifestCached)
                            logHubEvent("Hub manifest cache update failed");
                        if (signatureCached && manifestCached && hubEtag[0] &&
                            !saveFileReplacing(kHubEtagTempPath, kHubEtagPath,
                                               hubEtag, std::strlen(hubEtag)))
                            logHubEvent("Hub ETag cache update failed");
                    }
                }
                std::free(hubContents);
            }
        }
        curl_easy_cleanup(curl);
    }

    LightLock_Lock(&gStateLock);
    if (validCatalog) {
        gPendingCatalog = gWorkerCatalog;
        gHasPendingCatalog = true;
    }
    if (validHubManifest) {
        gPendingHubManifest = gWorkerHubManifest;
        gHasPendingHubManifest = true;
    }
    gState = validCatalog ? CatalogUpdateState::Updated : catalogFailureState;
    gCatalogJobFinished = true;
    LightLock_Unlock(&gStateLock);
}

struct GameFileSink {
    FILE* file;
    mbedtls_sha256_context hash;
    u32 expectedBytes;
    u32 receivedBytes;
    u32 writtenBytes;
    u32 maxBytes;
    bool hashFailed;
    bool writerFailed;
    bool writerStopping;
    char* writerBuffers;
    std::size_t writerBufferSizes[2];
    std::size_t writerBufferUsed;
    PackageBufferState writerBufferStates[2];
    u8 writerBufferIndex;
    LightLock writerLock;
    CondVar writerWork;
    CondVar writerSpace;
    Thread writerThread;
};

void packageFileWriter(void* userData) {
    GameFileSink* sink = static_cast<GameFileSink*>(userData);
    int nextBuffer = 0;  // les tampons sont remplis en alternance : ecrire dans le meme ordre
    for (;;) {
        LightLock_Lock(&sink->writerLock);
        while (sink->writerBufferStates[nextBuffer] != PackageBufferState::Ready) {
            if (sink->writerStopping) {
                LightLock_Unlock(&sink->writerLock);
                return;
            }
            CondVar_Wait(&sink->writerWork, &sink->writerLock);
        }
        const int bufferIndex = nextBuffer;
        nextBuffer ^= 1;

        sink->writerBufferStates[bufferIndex] = PackageBufferState::Writing;
        const std::size_t bytes = sink->writerBufferSizes[bufferIndex];
        char* buffer = sink->writerBuffers + static_cast<std::size_t>(bufferIndex) * kPackageWriteBufferSize;
        LightLock_Unlock(&sink->writerLock);

        const std::size_t written = std::fwrite(buffer, 1, bytes, sink->file);

        LightLock_Lock(&sink->writerLock);
        if (written != bytes) {
            sink->writerFailed = true;
            sink->writerStopping = true;
            for (PackageBufferState& state : sink->writerBufferStates) {
                if (state == PackageBufferState::Ready) state = PackageBufferState::Empty;
            }
        } else {
            sink->writtenBytes += static_cast<u32>(written);
        }
        sink->writerBufferStates[bufferIndex] = PackageBufferState::Empty;
        CondVar_Broadcast(&sink->writerSpace);
        CondVar_Broadcast(&sink->writerWork);
        LightLock_Unlock(&sink->writerLock);
    }
}

bool startPackageFileWriter(GameFileSink* sink) {
    sink->writerBuffers = static_cast<char*>(memalign(0x1000, kPackageWriteBufferSize * 2));
    if (!sink->writerBuffers) return false;
    LightLock_Init(&sink->writerLock);
    CondVar_Init(&sink->writerWork);
    CondVar_Init(&sink->writerSpace);

    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    if (priority > 0x18) --priority;
    sink->writerThread = threadCreate(packageFileWriter, sink, 0x10000, priority, -2, false);
    if (!sink->writerThread) {
        std::free(sink->writerBuffers);
        sink->writerBuffers = nullptr;
        return false;
    }
    return true;
}

bool queuePackageFileBytes(GameFileSink* sink, const char* data, std::size_t bytes) {
    std::size_t copied = 0;
    while (copied < bytes) {
        LightLock_Lock(&sink->writerLock);
        while (sink->writerBufferStates[sink->writerBufferIndex] != PackageBufferState::Empty &&
               !sink->writerFailed && !packageCancelled()) {
            CondVar_WaitTimeout(&sink->writerSpace, &sink->writerLock, 100000000LL);
        }
        if (sink->writerFailed || packageCancelled()) {
            LightLock_Unlock(&sink->writerLock);
            return false;
        }

        const std::size_t available = kPackageWriteBufferSize - sink->writerBufferUsed;
        const std::size_t remaining = bytes - copied;
        const std::size_t count = remaining < available ? remaining : available;
        char* destination = sink->writerBuffers +
            static_cast<std::size_t>(sink->writerBufferIndex) * kPackageWriteBufferSize +
            sink->writerBufferUsed;
        std::memcpy(destination, data + copied, count);
        sink->writerBufferUsed += count;
        copied += count;

        if (sink->writerBufferUsed == kPackageWriteBufferSize) {
            sink->writerBufferSizes[sink->writerBufferIndex] = sink->writerBufferUsed;
            sink->writerBufferStates[sink->writerBufferIndex] = PackageBufferState::Ready;
            sink->writerBufferUsed = 0;
            sink->writerBufferIndex ^= 1;
            CondVar_Signal(&sink->writerWork);
        }
        LightLock_Unlock(&sink->writerLock);
    }
    return true;
}

bool finishPackageFileWriter(GameFileSink* sink) {
    LightLock_Lock(&sink->writerLock);
    if (sink->writerBufferUsed && !sink->writerFailed) {
        const u8 bufferIndex = sink->writerBufferIndex;
        while (sink->writerBufferStates[bufferIndex] != PackageBufferState::Empty && !sink->writerFailed) {
            CondVar_Wait(&sink->writerSpace, &sink->writerLock);
        }
        if (!sink->writerFailed) {
            sink->writerBufferSizes[bufferIndex] = sink->writerBufferUsed;
            sink->writerBufferStates[bufferIndex] = PackageBufferState::Ready;
            sink->writerBufferUsed = 0;
            CondVar_Signal(&sink->writerWork);
        }
    }
    sink->writerStopping = true;
    CondVar_Broadcast(&sink->writerWork);
    LightLock_Unlock(&sink->writerLock);

    const Result joined = threadJoin(sink->writerThread, U64_MAX);
    if (R_FAILED(joined)) return false;
    threadFree(sink->writerThread);
    sink->writerThread = nullptr;
    std::free(sink->writerBuffers);
    sink->writerBuffers = nullptr;
    return !sink->writerFailed && sink->writtenBytes == sink->receivedBytes;
}

std::size_t receiveGamePackage(char* data, std::size_t itemSize, std::size_t itemCount, void* userData) {
    if (itemSize != 0 && itemCount > static_cast<std::size_t>(-1) / itemSize) return 0;
    const std::size_t bytes = itemSize * itemCount;
    GameFileSink* sink = static_cast<GameFileSink*>(userData);
    const u32 limit = sink && sink->expectedBytes ? sink->expectedBytes : (sink ? sink->maxBytes : 0);
    if (!sink || !sink->file || sink->receivedBytes > limit || bytes > limit - sink->receivedBytes) return 0;
    if (mbedtls_sha256_update_ret(&sink->hash, reinterpret_cast<const unsigned char*>(data), bytes) != 0) {
        sink->hashFailed = true;
        return 0;
    }
    if (!queuePackageFileBytes(sink, data, bytes)) return 0;
    sink->receivedBytes += static_cast<u32>(bytes);
    return bytes;
}

bool digestMatches(const unsigned char digest[32], const char* expected) {
    char actual[65];
    for (std::size_t i = 0; i < 32; ++i) {
        std::snprintf(actual + i * 2, 3, "%02x", digest[i]);
    }
    for (std::size_t i = 0; i < 64; ++i) {
        char expectedChar = expected[i];
        if (expectedChar >= 'A' && expectedChar <= 'F') expectedChar = static_cast<char>(expectedChar - 'A' + 'a');
        if (actual[i] != expectedChar) return false;
    }
    return expected[64] == '\0';
}

bool isInstalledGame(const InstalledGameList& list, const char* id, const InstalledGame** result) {
    for (std::size_t i = 0; i < list.count; ++i) {
        if (std::strcmp(list.games[i].id, id) == 0) {
            if (result) *result = &list.games[i];
            return true;
        }
    }
    return false;
}

void finishGamePackage(GamePackageState state, const char* id, bool isHubUpdate = false, u64 titleId = 0) {
    logHubEvent(state == GamePackageState::Installed ? "package installed" : "package failed");
    LightLock_Lock(&gStateLock);
    gGamePackageState = state;
    gPendingGamePackageResult = GamePackageResult{};
    gPendingGamePackageResult.state = state;
    gPendingGamePackageResult.isHubUpdate = isHubUpdate;
    gPendingGamePackageResult.titleId = titleId;
    if (id) std::snprintf(gPendingGamePackageResult.gameId, sizeof(gPendingGamePackageResult.gameId), "%s", id);
    gHasPendingGamePackageResult = true;
    LightLock_Unlock(&gStateLock);
}

void setGamePackageState(GamePackageState state) {
    LightLock_Lock(&gStateLock);
    gGamePackageState = state;
    LightLock_Unlock(&gStateLock);
}

const char* gPackageError = "";

void failPackage(const char* id, const char* reason, bool isHubUpdate = false) {
    gPackageError = reason ? reason : "";
    logHubEvent(gPackageError);
    finishGamePackage(GamePackageState::Failed, id, isHubUpdate);
}

// Verifie l'espace libre sur la carte SD avant de telecharger / installer.
// Si la lecture echoue on ne bloque pas : l'ecriture signalera l'erreur elle-meme.
enum class SdSpaceResult { Available, Insufficient, Unavailable };

SdSpaceResult checkSdFreeSpace(u64 neededBytes) {
    FS_ArchiveResource resource{};
    if (R_FAILED(FSUSER_GetSdmcArchiveResource(&resource)) || resource.clusterSize == 0)
        return SdSpaceResult::Unavailable;
    return static_cast<u64>(resource.clusterSize) * resource.freeClusters >= neededBytes
        ? SdSpaceResult::Available : SdSpaceResult::Insufficient;
}

char gCiaFailureReason[96] = "";

const char* formatCiaFailure(const char* label, Result result) {
    std::snprintf(gCiaFailureReason, sizeof(gCiaFailureReason),
                  "%s (0x%08lX)", label, static_cast<unsigned long>(result));
    return gCiaFailureReason;
}

bool titleIsOnSd(u64 titleId) {
    AM_TitleEntry entry{};
    u64 wanted = titleId;
    return titleId != 0 && R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &wanted, &entry)) &&
           entry.titleID == titleId;
}

// Copie le .cia dans AM. amResult recoit l'erreur renvoyee par le systeme (0 si
// l'echec vient d'ailleurs : lecture du fichier, memoire...).
bool streamCiaToAm(const char* path, const char** failure, Result* amResult) {
    *amResult = 0;
    Handle installHandle = 0;
    Result result = AM_StartCiaInstall(MEDIATYPE_SD, &installHandle);
    if (R_FAILED(result)) {
        logHubResult("cia install start", result);
        *amResult = result;
        *failure = formatCiaFailure("Démarrage refusé", result);
        return false;
    }
    FILE* input = std::fopen(path, "rb");
    unsigned char* buffer = static_cast<unsigned char*>(memalign(0x1000, 0x10000));  // sur le tas : la pile du thread est petite
    u64 offset = 0;
    bool ok = input != nullptr && buffer != nullptr;
    *failure = "Écriture de l'installation échouée";
    if (!input) {
        logHubEvent("cia install input open failed");
        *failure = "Lecture du CIA impossible";
    } else if (!buffer) {
        logHubEvent("cia install buffer allocation failed");
        *failure = "Mémoire insuffisante";
    }
    while (ok) {
        const std::size_t count = std::fread(buffer, 1, 0x10000, input);
        if (count == 0) {
            if (std::ferror(input)) {
                logHubEvent("cia install input read failed");
                *failure = "Lecture du CIA impossible";
                ok = false;
            }
            break;
        }
        std::size_t chunkOffset = 0;
        while (chunkOffset < count) {
            u32 written = 0;
            const u32 remaining = static_cast<u32>(count - chunkOffset);
            result = FSFILE_Write(installHandle, &written, offset, buffer + chunkOffset, remaining, 0);
            if (R_FAILED(result)) {
                logHubResult("cia install write", result);
                *amResult = result;
                *failure = formatCiaFailure("Écriture CIA échouée", result);
                ok = false;
                break;
            }
            if (written == 0) {
                logHubEvent("cia install empty write");
                std::snprintf(gCiaFailureReason, sizeof(gCiaFailureReason),
                              "Écriture CIA vide (%llu)", static_cast<unsigned long long>(offset));
                *failure = gCiaFailureReason;
                ok = false;
                break;
            }
            if (written > remaining) {
                logHubEvent("cia install invalid write length");
                *failure = "Écriture CIA invalide";
                ok = false;
                break;
            }
            chunkOffset += written;
            offset += written;
        }
    }
    std::free(buffer);
    if (input && std::fclose(input) != 0) {
        logHubEvent("cia install input close failed");
        if (ok) *failure = "Lecture du CIA impossible";
        ok = false;
    }
    if (ok) {
        result = FSFILE_Flush(installHandle);
        if (R_FAILED(result)) {
            logHubResult("cia install flush", result);
            *amResult = result;
            *failure = formatCiaFailure("Finalisation du CIA échouée", result);
            ok = false;
        } else {
            result = AM_FinishCiaInstall(installHandle);
            if (R_FAILED(result)) {
                logHubResult("cia install finish", result);
                *amResult = result;
                *failure = formatCiaFailure("CIA refusé", result);
                ok = false;
            }
        }
    }
    if (!ok) AM_CancelCIAInstall(installHandle);
    return ok;
}

// Installe un .cia present sur la SD. On installe d'abord PAR-DESSUS le titre
// existant : ses sauvegardes sont conservees et, en cas d'echec, le jeu reste en
// place. allowDelete (reinstallation confirmee par l'utilisateur) autorise, si le
// systeme refuse, a supprimer le titre puis recommencer.
bool installCiaPackage(const char* path, u64 expectedTitleId, u64* installedTitleId, const char** reason,
                       bool allowDelete = false, u64 previousTitleId = 0) {
    *reason = "Installation impossible";
    if (!path || std::strncmp(path, "sdmc:/", 6) != 0 || !installedTitleId) return false;
    Result result = amInit();
    if (R_FAILED(result)) {
        *reason = formatCiaFailure("Service AM indisponible", result);
        return false;
    }
    const FS_Path archivePath = fsMakePath(PATH_EMPTY, "");
    const FS_Path filePath = fsMakePath(PATH_ASCII, path + 5);
    Handle fileHandle = 0;
    result = FSUSER_OpenFileDirectly(&fileHandle, ARCHIVE_SDMC, archivePath, filePath, FS_OPEN_READ, 0);
    AM_TitleEntry ciaInfo{};
    if (R_SUCCEEDED(result)) result = AM_GetCiaFileInfo(MEDIATYPE_SD, &ciaInfo, fileHandle);
    if (fileHandle) FSFILE_Close(fileHandle);
    if (R_FAILED(result) || ciaInfo.titleID == 0) {
        logHubResult("cia metadata read", result);
        amExit();
        *reason = R_FAILED(result) ? formatCiaFailure("CIA invalide", result) : "CIA invalide";
        return false;
    }
    if (expectedTitleId && expectedTitleId != ciaInfo.titleID) {
        amExit();
        *reason = "CIA d'un autre jeu";
        return false;
    }

    const bool alreadyInstalled = titleIsOnSd(ciaInfo.titleID);
    const char* failure = "Installation impossible";
    Result amResult = 0;
    bool ok = streamCiaToAm(path, &failure, &amResult);
    if (!ok && alreadyInstalled && R_FAILED(amResult)) {
        if (allowDelete && ciaInfo.titleID != kHubTitleId) {
            const Result deleteResult = AM_DeleteTitle(MEDIATYPE_SD, ciaInfo.titleID);
            if (R_FAILED(deleteResult)) {
                logHubResult("cia reinstall delete", deleteResult);
                failure = formatCiaFailure("Désinstallation échouée", deleteResult);
            } else {
                ok = streamCiaToAm(path, &failure, &amResult);
            }
        } else {
            failure = formatCiaFailure("Refusé, jeu conservé", amResult);
        }
    }

    if (ok && !titleIsOnSd(ciaInfo.titleID)) {
        logHubEvent("cia install title verification failed");
        failure = "Le système a refusé le CIA";
        ok = false;
    }
    // Le jeu a change d'identifiant : retirer l'ancien seulement une fois le nouveau en place.
    if (ok && previousTitleId && previousTitleId != ciaInfo.titleID && previousTitleId != kHubTitleId &&
        titleIsOnSd(previousTitleId)) {
        const Result deleteResult = AM_DeleteTitle(MEDIATYPE_SD, previousTitleId);
        if (R_FAILED(deleteResult)) logHubResult("cia old title delete", deleteResult);
    }
    amExit();
    if (!ok) {
        *reason = failure;
        return false;
    }
    *installedTitleId = ciaInfo.titleID;
    return true;
}

// Telecharge un paquet en HTTPS, verifie taille + SHA-256 et le laisse dans tempPath.
// Une seule nouvelle tentative, uniquement pour les erreurs reseau passageres.
bool downloadVerifiedPackage(const char* url, const char* tempPath, u32 expectedBytes, u32 maxBytes,
                             const char* expectedSha, const char** reason) {
    *reason = "Téléchargement échoué";
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (packageCancelled()) {
            *reason = "Annulé";
            return false;
        }
        setGamePackageState(GamePackageState::Downloading);
        FILE* output = std::fopen(tempPath, "r+b");
        if (!output) output = std::fopen(tempPath, "wb");
        if (!output) {
            *reason = "Écriture SD impossible";
            return false;
        }
        static char fileBuffer[kPackageFileBufferSize];
        if (std::setvbuf(output, fileBuffer, _IOFBF, sizeof(fileBuffer)) != 0) {
            std::fclose(output);
            std::remove(tempPath);
            *reason = "Buffer SD indisponible";
            return false;
        }
        GameFileSink sink{};
        sink.file = output;
        sink.expectedBytes = expectedBytes;
        sink.maxBytes = maxBytes;
        mbedtls_sha256_init(&sink.hash);
        bool hashStarted = mbedtls_sha256_starts_ret(&sink.hash, 0) == 0;
        u64 resumeOffset = 0;
        if (hashStarted && std::fseek(output, 0, SEEK_END) == 0) {
            const long existingBytes = std::ftell(output);
            if (existingBytes > 0 && static_cast<u64>(existingBytes) <= maxBytes &&
                (!expectedBytes || static_cast<u64>(existingBytes) <= expectedBytes) &&
                std::fseek(output, 0, SEEK_SET) == 0) {
                unsigned char* prefix = static_cast<unsigned char*>(std::malloc(32 * 1024));
                if (!prefix) {
                    hashStarted = false;
                } else {
                    u64 remaining = static_cast<u64>(existingBytes);
                    while (remaining > 0) {
                        const std::size_t requested = remaining < 32 * 1024
                            ? static_cast<std::size_t>(remaining) : 32 * 1024;
                        const std::size_t read = std::fread(prefix, 1, requested, output);
                        if (read != requested ||
                            mbedtls_sha256_update_ret(&sink.hash, prefix, read) != 0) {
                            hashStarted = false;
                            break;
                        }
                        remaining -= read;
                    }
                    std::free(prefix);
                }
                if (hashStarted) {
                    resumeOffset = static_cast<u64>(existingBytes);
                    sink.receivedBytes = static_cast<u32>(resumeOffset);
                    sink.writtenBytes = static_cast<u32>(resumeOffset);
                }
            } else if (existingBytes > 0) {
                std::fclose(output);
                std::remove(tempPath);
                mbedtls_sha256_free(&sink.hash);
                continue;
            }
        } else {
            hashStarted = false;
        }
        if (hashStarted && std::fseek(output, 0, SEEK_END) != 0) hashStarted = false;
        if (!hashStarted || !startPackageFileWriter(&sink)) {
            mbedtls_sha256_free(&sink.hash);
            std::fclose(output);
            *reason = hashStarted ? "Tampon de téléchargement indisponible" : "Vérification SHA indisponible";
            return false;
        }
        if (expectedBytes && resumeOffset == expectedBytes) {
            const bool writerFinished = finishPackageFileWriter(&sink);
            unsigned char digest[32]{};
            const bool hashFinished = mbedtls_sha256_finish_ret(&sink.hash, digest) == 0;
            mbedtls_sha256_free(&sink.hash);
            const bool closed = std::fclose(output) == 0;
            if (writerFinished && hashFinished && closed && digestMatches(digest, expectedSha)) return true;
            // .part complet mais d'une autre version : on recommence de zero une fois.
            if (std::remove(tempPath) == 0 && attempt == 0) continue;
            *reason = "Fichier corrompu (SHA-256)";
            return false;
        }

        CURLcode request = CURLE_FAILED_INIT;
        long responseCode = 0;
        gGamePackageResumeOffset = resumeOffset;
        CURL* curl = curl_easy_init();
        if (curl) {
            curl_easy_setopt(curl, CURLOPT_URL, url);
            curl_easy_setopt(curl, CURLOPT_CAINFO, resolveCaBundlePath());
            curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
            curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
            curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
            curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
            curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
            curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, kPackageTimeoutMs);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, kPackageLowSpeedLimit);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, kPackageLowSpeedTime);
            curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, kPackageBufferSize);
            curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "FlashGamesHub/" HUB_VERSION);
            curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveGamePackage);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, gamePackageProgressCallback);
            curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(maxBytes));
            if (resumeOffset > 0) {
                curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(resumeOffset));
            }
            request = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
            curl_easy_cleanup(curl);
        }
        const bool writerFinished = finishPackageFileWriter(&sink);
        unsigned char digest[32]{};
        const bool hashFinished = hashStarted && mbedtls_sha256_finish_ret(&sink.hash, digest) == 0;
        mbedtls_sha256_free(&sink.hash);
        const bool closed = std::fclose(output) == 0;

        if (packageCancelled()) {
            // Garder le .part : le prochain essai le re-hashe puis reprend
            // avec une requête HTTP Range. Il ne sera installé qu'après
            // vérification complète de la taille et du SHA-256.
            *reason = "Annulé — reprise possible";
            return false;
        }
        const bool expectedResponse = resumeOffset > 0 ? responseCode == 206 : responseCode == 200;
        if (request == CURLE_OK && expectedResponse) setGamePackageState(GamePackageState::Verifying);
        if (request == CURLE_OK && expectedResponse && !sink.hashFailed &&
            writerFinished && closed && hashFinished) {
            const bool sizeOk = expectedBytes ? sink.receivedBytes == expectedBytes : sink.receivedBytes > 0;
            if (!sizeOk) {
                std::remove(tempPath);
                *reason = "Taille du fichier inattendue";
                return false;
            }
            if (!digestMatches(digest, expectedSha)) {
                // Apres une reprise, le debut du fichier peut venir d'une ancienne version :
                // on retente une fois avec un telechargement complet.
                if (std::remove(tempPath) == 0 && resumeOffset > 0 && attempt == 0) continue;
                *reason = "Fichier corrompu (SHA-256)";
                return false;
            }
            return true;
        }

        // Reprise refusee par le serveur : repartir de zero, meme apres une coupure.
        if (resumeOffset > 0 && (responseCode == 416 || responseCode == 200)) {
            if (std::remove(tempPath) != 0) {
                *reason = "Écriture SD impossible";
                return false;
            }
            continue;
        }
        // Serveur surcharge : erreur passagere.
        if (responseCode == 429 || responseCode >= 500) {
            *reason = "Connexion impossible";
            svcSleepThread(1500000000LL);
            continue;
        }
        if (responseCode == 404) {
            *reason = "Fichier introuvable sur le serveur";
            return false;
        }
        if (request == CURLE_PEER_FAILED_VERIFICATION || request == CURLE_SSL_CACERT_BADFILE) {
            *reason = "Erreur de certificat HTTPS";
            return false;
        }
        if (request == CURLE_WRITE_ERROR || request == CURLE_FILESIZE_EXCEEDED ||
            sink.hashFailed || sink.writerFailed || !writerFinished || !closed) {
            *reason = sink.writerFailed || !writerFinished || !closed ||
                sink.receivedBytes < (expectedBytes ? expectedBytes : maxBytes)
                ? "Écriture SD impossible" : "Taille du fichier inattendue";
            return false;
        }
        const bool retryable = request == CURLE_OPERATION_TIMEDOUT || request == CURLE_COULDNT_CONNECT ||
                               request == CURLE_COULDNT_RESOLVE_HOST || request == CURLE_RECV_ERROR ||
                               request == CURLE_SEND_ERROR || request == CURLE_PARTIAL_FILE ||
                               request == CURLE_GOT_NOTHING || request == CURLE_SSL_CONNECT_ERROR;
        *reason = request == CURLE_OPERATION_TIMEDOUT ? "Connexion trop lente" : "Connexion impossible";
        if (!retryable) return false;
        // Coupure Wi-Fi passagère : courte pause, puis reprise du .part via Range.
        svcSleepThread(700000000LL);
    }
    return false;
}

void gamePackageWorker(void* userData) {
    const GamePackageRequest* request = static_cast<const GamePackageRequest*>(userData);
    const CatalogGame& game = request->game;
    const char* packageFormat = request->format;
    const bool allowDowngrade = request->allowDowngrade;
    const bool isCia = std::strcmp(packageFormat, "cia") == 0;
    const bool is3dsx = std::strcmp(packageFormat, "3dsx") == 0;
    const bool ciaIsPrimary = isCia && std::strcmp(game.downloadFormat, "cia") == 0;
    const char* packageUrl = isCia ? (ciaIsPrimary ? game.downloadUrl : game.ciaUrl) : game.downloadUrl;
    const char* packageHash = isCia ? (ciaIsPrimary ? game.sha256 : game.ciaSha256) : game.sha256;
    const u32 packageBytes = isCia ? (ciaIsPrimary ? game.sizeBytes : game.ciaSizeBytes) : game.sizeBytes;
    char gameDirectory[160];
    char targetPath[320];
    char temporaryPath[328];
    char backupPath[328];
    std::snprintf(gameDirectory, sizeof(gameDirectory), "%s/%s", kGamesDirectory, game.id);
    std::snprintf(targetPath, sizeof(targetPath), "%s/%s.%s", gameDirectory, game.id, isCia ? "cia" : "3dsx");
    std::snprintf(temporaryPath, sizeof(temporaryPath), "%s.part", targetPath);
    std::snprintf(backupPath, sizeof(backupPath), "%s.bak", targetPath);

    struct InstalledListGuard {
        InstalledGameList* ptr;
        ~InstalledListGuard() { std::free(ptr); }
    } installedGamesGuard{static_cast<InstalledGameList*>(std::calloc(1, sizeof(InstalledGameList)))};
    InstalledGameList* installedGames = installedGamesGuard.ptr;
    if (!installedGames) return failPackage(game.id, "Mémoire insuffisante");
    const InstalledGame* installed = nullptr;
    struct stat targetInfo{};
    const bool registryLoaded = loadInstalledGamesFromSd(installedGames);
    struct stat registryInfo{};
    struct stat registryBackupInfo{};
    const bool registryExists =
        stat("sdmc:/3ds/FlashGamesHub/installed.json", &registryInfo) == 0 ||
        stat("sdmc:/3ds/FlashGamesHub/installed.json.bak", &registryBackupInfo) == 0;
    const bool targetExists = stat(targetPath, &targetInfo) == 0 && targetInfo.st_size > 0;
    const bool isUpdate = isInstalledGame(*installedGames, game.id, &installed);

    if (!registryLoaded && registryExists) return failPackage(game.id, "Liste des jeux installés illisible");
    if (game.status != GameStatus::Available && game.status != GameStatus::Development)
        return failPackage(game.id, "Jeu indisponible");
    if (!isCia && !is3dsx) return failPackage(game.id, "Format inconnu");
    // Un .3dsx ne peut venir que d'une entree 3dsx : sinon on telechargerait un CIA sous un nom .3dsx.
    if (is3dsx && std::strcmp(game.downloadFormat, "3dsx") != 0) return failPackage(game.id, "Pas de version .3dsx");
    if (!game.version[0] || !packageBytes || !packageHash[0] || !packageUrl[0])
        return failPackage(game.id, "Informations du jeu incomplètes");
    if (isUpdate && (!installed || std::strcmp(installed->format, packageFormat) != 0))
        return failPackage(game.id, "Format différent de l'installation");
    if (isUpdate && compareVersions(game.version, installed->version) < 0 && !allowDowngrade)
        return failPackage(game.id, "Une version plus récente est déjà installée");
    if (packageCancelled()) return failPackage(game.id, "Annulé");

    // Un .3dsx deja present (mise a jour, ou fichier orphelin dont l'entree a disparu)
    // est remplace en gardant une sauvegarde pour pouvoir revenir en arriere.
    const bool replaceExisting = is3dsx && targetExists;
    struct stat partialInfo{};
    const u64 partialBytes = stat(temporaryPath, &partialInfo) == 0 && partialInfo.st_size > 0
        ? static_cast<u64>(partialInfo.st_size) : 0;
    const u64 remainingDownload = partialBytes <= packageBytes ? packageBytes - partialBytes : packageBytes;
    const u64 needed = remainingDownload + (isCia ? packageBytes : 0) + 2ULL * 1024 * 1024;
    const SdSpaceResult availableSpace = checkSdFreeSpace(needed);
    if (availableSpace != SdSpaceResult::Available)
        return failPackage(game.id, availableSpace == SdSpaceResult::Insufficient
            ? "Espace SD insuffisant" : "Espace SD indisponible");

    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/FlashGamesHub", 0777);
    mkdir(kGamesDirectory, 0777);
    mkdir(kSavesDirectory, 0777);  // les mises a jour ne touchent jamais aux sauvegardes
    if (is3dsx && !restoreGameSaves(game.id))
        return failPackage(game.id, "Restauration des sauvegardes impossible");
    mkdir(gameDirectory, 0777);

    const char* reason = "Téléchargement échoué";
    if (!downloadVerifiedPackage(packageUrl, temporaryPath, packageBytes, packageBytes, packageHash, &reason))
        return failPackage(game.id, reason);

    if (isCia) {
        if (packageCancelled()) return failPackage(game.id, "Annulé");
        setGamePackageState(GamePackageState::Installing);
        u64 titleId = 0;
        const u64 previousTitleId = isUpdate && installed ? installed->titleId : 0;
        if (!installCiaPackage(temporaryPath, 0, &titleId, &reason, allowDowngrade, previousTitleId)) {
            // Le fichier est deja verifie : on le garde pour ne pas tout retelecharger.
            if (std::strncmp(reason, "CIA ", 4) == 0) std::remove(temporaryPath);
            return failPackage(game.id, reason);
        }
        std::remove(temporaryPath);
        if (!registerInstalledGame(installedGames, game.id, game.version, packageBytes, "cia", titleId))
            return failPackage(game.id, "Installé, liste non mise à jour");
        gPackageError = "";
        finishGamePackage(GamePackageState::Installed, game.id);
        return;
    }

    std::remove(backupPath);
    if (replaceExisting && std::rename(targetPath, backupPath) != 0) {
        std::remove(temporaryPath);
        return failPackage(game.id, "Impossible de remplacer l'ancienne version");
    }
    if (std::rename(temporaryPath, targetPath) != 0) {
        if (replaceExisting) std::rename(backupPath, targetPath);
        std::remove(temporaryPath);
        return failPackage(game.id, "Écriture SD impossible");
    }
    if (!registerInstalledGame(installedGames, game.id, game.version, packageBytes, "3dsx", 0)) {
        std::remove(targetPath);
        if (replaceExisting) std::rename(backupPath, targetPath);
        return failPackage(game.id, "Liste des jeux non mise à jour");
    }
    if (replaceExisting) std::remove(backupPath);
    gPackageError = "";
    finishGamePackage(GamePackageState::Installed, game.id);
}

HubManifest gHubUpdateRequest{};

void hubUpdateWorker(void* userData) {
    const HubManifest& manifest = *static_cast<const HubManifest*>(userData);
    constexpr const char* kHubTempPath = "sdmc:/3ds/FlashGamesHub/FlashGamesHub-update.cia.part";
    if (!manifest.published || std::strncmp(manifest.ciaUrl, "https://", 8) != 0 ||
        std::strlen(manifest.sha256) != 64) {
        return failPackage("hub", "Manifeste du Hub invalide", true);
    }
    if (packageCancelled()) return failPackage("hub", "Annulé", true);
    const SdSpaceResult availableSpace = checkSdFreeSpace(48ULL * 1024 * 1024);
    if (availableSpace != SdSpaceResult::Available)
        return failPackage("hub", availableSpace == SdSpaceResult::Insufficient
            ? "Espace SD insuffisant" : "Espace SD indisponible", true);

    mkdir("sdmc:/3ds", 0777);
    mkdir(kCacheDirectory, 0777);
    const char* reason = "Téléchargement échoué";
    std::remove(kHubTempPath);  // un reste d'une ancienne version fausserait le SHA-256
    if (!downloadVerifiedPackage(manifest.ciaUrl, kHubTempPath, 0, kMaxHubCiaBytes, manifest.sha256, &reason))
        return failPackage("hub", reason, true);

    if (packageCancelled()) return failPackage("hub", "Annulé", true);
    setGamePackageState(GamePackageState::Installing);
    u64 titleId = 0;
    const bool installed = installCiaPackage(kHubTempPath, kHubTitleId, &titleId, &reason);
    std::remove(kHubTempPath);
    if (!installed) return failPackage("hub", reason, true);
    gPackageError = "";
    finishGamePackage(GamePackageState::Installed, "hub", true, titleId);
}

struct ScreenshotSink { FILE* file; std::size_t received; bool failed; };

std::size_t receiveScreenshot(char* data, std::size_t itemSize, std::size_t itemCount, void* userData) {
    if (itemSize && itemCount > static_cast<std::size_t>(-1) / itemSize) return 0;
    const std::size_t bytes = itemSize * itemCount;
    ScreenshotSink* sink = static_cast<ScreenshotSink*>(userData);
    if (!sink || sink->received > 512 * 1024 || bytes > 512 * 1024 - sink->received) return 0;
    const std::size_t written = std::fwrite(data, 1, bytes, sink->file);
    sink->received += written;
    if (written != bytes) sink->failed = true;
    return written;
}

void screenshotWorker(void*) {
    bool ok = false;
    if (gCurlReady && gScreenshotRequest.url[0]) {
        mkdir("sdmc:/3ds", 0777);
        mkdir("sdmc:/3ds/FlashGamesHub", 0777);
        mkdir(kScreenshotsDirectory, 0777);
        std::remove(gScreenshotRequest.tempPath);
        FILE* output = std::fopen(gScreenshotRequest.tempPath, "wb");
        if (output) {
            ScreenshotSink sink{output, 0, false};
            CURL* curl = curl_easy_init();
            if (curl) {
                curl_easy_setopt(curl, CURLOPT_URL, gScreenshotRequest.url);
                curl_easy_setopt(curl, CURLOPT_CAINFO, resolveCaBundlePath());
        curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
                curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
                curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
                curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
                curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 30000L);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_USERAGENT, "FlashGamesHub/" HUB_VERSION);
                curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveScreenshot);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, screenshotProgressCallback);
                curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(512 * 1024));
                long responseCode = 0;
                const CURLcode request = curl_easy_perform(curl);
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &responseCode);
                ok = request == CURLE_OK && responseCode == 200 && sink.received > 0 && !sink.failed &&
                     !gScreenshotCancel.load() && !gCancel.load();
                curl_easy_cleanup(curl);
            }
            if (std::fclose(output) != 0) ok = false;
            if (ok && std::rename(gScreenshotRequest.tempPath, gScreenshotRequest.localPath) != 0) ok = false;
            if (!ok) std::remove(gScreenshotRequest.tempPath);
        }
    }
    LightLock_Lock(&gStateLock);
    gScreenshotState = ok ? ScreenshotCacheState::Ready : ScreenshotCacheState::Failed;
    gScreenshotResult.state = gScreenshotState;
    std::snprintf(gScreenshotResult.localPath, sizeof(gScreenshotResult.localPath), "%s", gScreenshotRequest.localPath);
    gHasScreenshotResult = true;
    LightLock_Unlock(&gStateLock);
}

// Initialise le reseau une seule fois, meme si la verification automatique est desactivee.
bool ensureNetwork() {
    if (!gLockInitialized) {
        LightLock_Init(&gStateLock);
        gLockInitialized = true;
    }
    if (!gSocReady) {
        gSocBuffer = static_cast<u32*>(memalign(0x1000, kSocBufferSize));
        if (!gSocBuffer || R_FAILED(socInit(gSocBuffer, kSocBufferSize))) {
            std::free(gSocBuffer);
            gSocBuffer = nullptr;
            return false;
        }
        gSocReady = true;
    }
    if (!gCurlReady) gCurlReady = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return gCurlReady;
}

} // namespace

bool loadCachedCatalog(GameCatalog* output) {
    return output && readCatalogFile(kCachePath, kCacheSignaturePath, output);
}

bool loadCachedHubManifest(HubManifest* output) {
    return output && readHubManifestFile(kHubCachePath, kHubSignaturePath, output);
}

bool startCatalogDownload(u32 minimumCatalogVersion) {
    if (gDownloadThread) return false;
    gMinimumCatalogVersion = minimumCatalogVersion;
    if (!ensureNetwork()) {
        if (gLockInitialized) setState(CatalogUpdateState::Unavailable);
        return false;
    }
    gHasPendingCatalog = false;
    gHasPendingHubManifest = false;
    gCatalogJobFinished = false;
    gCancel.store(false);
    setState(CatalogUpdateState::Downloading);

    // Priorite juste en dessous du thread principal : le telechargement ne doit
    // jamais faire ramer l'affichage.
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    priority += 1;
    if (priority > 0x3F) priority = 0x3F;
    gDownloadThread = threadCreate(downloadWorker, nullptr, 0x20000, priority, -2, false);
    if (!gDownloadThread) {
        curl_global_cleanup();
        gCurlReady = false;
        socExit();
        gSocReady = false;
        std::free(gSocBuffer);
        gSocBuffer = nullptr;
        setState(CatalogUpdateState::Unavailable);
        return false;
    }
    return true;
}

bool takeDownloadedCatalog(GameCatalog* output) {
    if (!output || !gLockInitialized) return false;
    LightLock_Lock(&gStateLock);
    const bool available = gHasPendingCatalog;
    if (available) {
        *output = gPendingCatalog;
        gHasPendingCatalog = false;
    }
    LightLock_Unlock(&gStateLock);
    return available;
}

bool takeDownloadedHubManifest(HubManifest* output) {
    if (!output || !gLockInitialized) return false;
    LightLock_Lock(&gStateLock);
    const bool available = gHasPendingHubManifest;
    if (available) {
        *output = gPendingHubManifest;
        gHasPendingHubManifest = false;
    }
    LightLock_Unlock(&gStateLock);
    return available;
}

bool startGamePackageDownload(const CatalogGame* game, const char* format, bool allowDowngrade) {
    if (game && !format) format = game->downloadFormat;
    if (!game || !ensureNetwork() || !game->id[0] ||
        (game->status != GameStatus::Available && game->status != GameStatus::Development) ||
        !format || (std::strcmp(format, "3dsx") != 0 && std::strcmp(format, "cia") != 0) ||
        (std::strcmp(format, "3dsx") == 0 && (std::strcmp(game->downloadFormat, "3dsx") != 0 || !game->downloadUrl[0] || !game->sizeBytes || !game->sha256[0])) ||
        (std::strcmp(format, "cia") == 0 &&
         (std::strcmp(game->downloadFormat, "cia") == 0 ?
              (!game->downloadUrl[0] || !game->sizeBytes || !game->sha256[0]) :
              (!game->ciaUrl[0] || !game->ciaSizeBytes || !game->ciaSha256[0])))) return false;
    LightLock_Lock(&gStateLock);
    const bool canStart = gGamePackageState == GamePackageState::Idle && !gGamePackageThread;
    if (canStart) {
        gGamePackageRequest.game = *game;
        std::snprintf(gGamePackageRequest.format, sizeof(gGamePackageRequest.format), "%s", format);
        gGamePackageRequest.allowDowngrade = allowDowngrade;
        gGamePackageState = GamePackageState::Downloading;
        gHasPendingGamePackageResult = false;
        gGamePackageDownloadedBytes = 0;
        gGamePackageTotalBytes = std::strcmp(format, "cia") == 0 && std::strcmp(game->downloadFormat, "cia") != 0
            ? game->ciaSizeBytes : game->sizeBytes;
        gCancel.store(false);
        gPackageCancel.store(false);
    }
    LightLock_Unlock(&gStateLock);
    if (!canStart) return false;

    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    if (priority < 0x3F) ++priority;
    gGamePackageThread = threadCreate(gamePackageWorker, &gGamePackageRequest, 0x40000, priority, -2, false);
    if (!gGamePackageThread) {
        LightLock_Lock(&gStateLock);
        gGamePackageState = GamePackageState::Idle;
        LightLock_Unlock(&gStateLock);
        return false;
    }
    return true;
}

bool startHubUpdateDownload(const HubManifest* manifest) {
    if (!manifest || !manifest->published || !ensureNetwork() ||
        std::strncmp(manifest->ciaUrl, "https://", 8) != 0 || std::strlen(manifest->sha256) != 64) {
        return false;
    }
    LightLock_Lock(&gStateLock);
    const bool canStart = gGamePackageState == GamePackageState::Idle && !gGamePackageThread;
    if (canStart) {
        gHubUpdateRequest = *manifest;
        gGamePackageState = GamePackageState::Downloading;
        gHasPendingGamePackageResult = false;
        gGamePackageDownloadedBytes = 0;
        gGamePackageTotalBytes = 0;
        gCancel.store(false);
        gPackageCancel.store(false);
    }
    LightLock_Unlock(&gStateLock);
    if (!canStart) return false;

    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    if (priority < 0x3F) ++priority;
    gGamePackageThread = threadCreate(hubUpdateWorker, &gHubUpdateRequest, 0x40000, priority, -2, false);
    if (!gGamePackageThread) {
        LightLock_Lock(&gStateLock);
        gGamePackageState = GamePackageState::Idle;
        LightLock_Unlock(&gStateLock);
        return false;
    }
    return true;
}

const char* getGamePackageError() { return gPackageError; }

// Uniquement pendant le telechargement : interrompre une installation CIA est risque.
bool cancelGamePackageDownload() {
    if (getGamePackageState() != GamePackageState::Downloading) return false;
    gPackageCancel.store(true);
    return true;
}

GamePackageState getGamePackageState() {
    if (!gLockInitialized) return GamePackageState::Idle;
    LightLock_Lock(&gStateLock);
    const GamePackageState state = gGamePackageState;
    LightLock_Unlock(&gStateLock);
    return state;
}

void getGamePackageProgress(u64* downloadedBytes, u64* totalBytes) {
    if (!gLockInitialized) {
        if (downloadedBytes) *downloadedBytes = 0;
        if (totalBytes) *totalBytes = 0;
        return;
    }
    LightLock_Lock(&gStateLock);
    if (downloadedBytes) *downloadedBytes = gGamePackageDownloadedBytes;
    if (totalBytes) *totalBytes = gGamePackageTotalBytes;
    LightLock_Unlock(&gStateLock);
}

bool takeGamePackageResult(GamePackageResult* output) {
    if (!output || !gLockInitialized) return false;
    LightLock_Lock(&gStateLock);
    const bool available = gHasPendingGamePackageResult;
    if (available) {
        *output = gPendingGamePackageResult;
        gHasPendingGamePackageResult = false;
        gGamePackageState = GamePackageState::Idle;
        gGamePackageDownloadedBytes = 0;
        gGamePackageTotalBytes = 0;
    }
    LightLock_Unlock(&gStateLock);
    if (available && gGamePackageThread) {
        threadJoin(gGamePackageThread, U64_MAX);
        threadFree(gGamePackageThread);
        gGamePackageThread = nullptr;
    }
    return available;
}

bool startScreenshotCache(const char* sourcePath, const char* localPath) {
    if (!sourcePath || !sourcePath[0] || !localPath || !localPath[0] || !ensureNetwork() || std::strlen(localPath) >= sizeof(gScreenshotRequest.localPath) - 4) return false;
    LightLock_Lock(&gStateLock);
    const bool canStart = gScreenshotState == ScreenshotCacheState::Idle && !gScreenshotThread &&
                          gGamePackageState == GamePackageState::Idle && !gDownloadThread;
    if (canStart) {
        gScreenshotRequest = ScreenshotRequest{};
        if (std::strncmp(sourcePath, "https://", 8) == 0) {
            std::snprintf(gScreenshotRequest.url, sizeof(gScreenshotRequest.url), "%s", sourcePath);
        } else {
            const char* relative = sourcePath[0] == '/' ? sourcePath + 1 : sourcePath;
            std::snprintf(gScreenshotRequest.url, sizeof(gScreenshotRequest.url), "%s%s", kScreenshotBaseUrl, relative);
        }
        std::snprintf(gScreenshotRequest.localPath, sizeof(gScreenshotRequest.localPath), "%s", localPath);
        std::snprintf(gScreenshotRequest.tempPath, sizeof(gScreenshotRequest.tempPath), "%s.tmp", localPath);
        gScreenshotState = ScreenshotCacheState::Downloading;
        gHasScreenshotResult = false;
        gScreenshotCancel.store(false);
    }
    LightLock_Unlock(&gStateLock);
    if (!canStart) return false;

    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    if (priority < 0x3F) ++priority;
    gScreenshotThread = threadCreate(screenshotWorker, nullptr, 0x20000, priority, -2, false);
    if (!gScreenshotThread) {
        LightLock_Lock(&gStateLock);
        gScreenshotState = ScreenshotCacheState::Idle;
        LightLock_Unlock(&gStateLock);
        return false;
    }
    return true;
}

bool takeScreenshotCacheResult(ScreenshotCacheResult* output) {
    if (!output || !gLockInitialized) return false;
    LightLock_Lock(&gStateLock);
    const bool available = gHasScreenshotResult;
    if (available) {
        *output = gScreenshotResult;
        gHasScreenshotResult = false;
        gScreenshotState = ScreenshotCacheState::Idle;
    }
    LightLock_Unlock(&gStateLock);
    if (available && gScreenshotThread) {
        threadJoin(gScreenshotThread, U64_MAX);
        threadFree(gScreenshotThread);
        gScreenshotThread = nullptr;
    }
    return available;
}

// Demande l'arret sans attendre le thread. Renvoie true s'il faut encore attendre
// son resultat (recupere plus tard par takeScreenshotCacheResult).
bool cancelScreenshotCacheAsync() {
    if (!gScreenshotThread) return false;
    gScreenshotCancel.store(true);
    return true;
}

void stopScreenshotCache() {
    if (gScreenshotThread) {
        gScreenshotCancel.store(true);
        threadJoin(gScreenshotThread, U64_MAX);
        threadFree(gScreenshotThread);
        gScreenshotThread = nullptr;
    }
    if (gLockInitialized) {
        LightLock_Lock(&gStateLock);
        gScreenshotState = ScreenshotCacheState::Idle;
        gHasScreenshotResult = false;
        LightLock_Unlock(&gStateLock);
    }
    gScreenshotCancel.store(false);
}

CatalogUpdateState getCatalogUpdateState() {
    if (!gLockInitialized) return CatalogUpdateState::Idle;
    LightLock_Lock(&gStateLock);
    const CatalogUpdateState state = gState;
    const bool finished = gCatalogJobFinished;
    LightLock_Unlock(&gStateLock);
    if (finished && gDownloadThread) {
        threadJoin(gDownloadThread, U64_MAX);
        threadFree(gDownloadThread);
        gDownloadThread = nullptr;
    }
    return state;
}

void stopCatalogDownload() {
    if (gGamePackageThread) {
        gCancel.store(true);
        threadJoin(gGamePackageThread, U64_MAX);
        threadFree(gGamePackageThread);
        gGamePackageThread = nullptr;
    }
    if (gDownloadThread) {
        gCancel.store(true);  // interrompt un transfert en cours au lieu d'attendre la fin du delai
        threadJoin(gDownloadThread, U64_MAX);
        threadFree(gDownloadThread);
        gDownloadThread = nullptr;
    }
    if (gCurlReady) {
        curl_global_cleanup();
        gCurlReady = false;
    }
    if (gSocReady) {
        socExit();
        gSocReady = false;
    }
    if (gSocBuffer) {
        std::free(gSocBuffer);
        gSocBuffer = nullptr;
    }
    gCancel.store(false);
}

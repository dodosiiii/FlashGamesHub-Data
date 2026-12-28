#include <3ds.h>
#include <citro2d.h>
#include "catalog.hpp"
#include "catalog_network.hpp"
#include "catalog_signature.hpp"
#include "debug_log.hpp"
#include "embedded_romfs.hpp"
#include "installed_games.hpp"
#include "save_manager.hpp"
#include "settings.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <initializer_list>
#include <sys/stat.h>
#include <unistd.h>

// Defini dans catalog_network.cpp : raison lisible du dernier echec d'installation.
const char* getGamePackageError();
bool cancelGamePackageDownload();
bool cancelScreenshotCacheAsync();

// Marge de securite : la pile principale fait 32 Kio par defaut.
extern "C" { u32 __stacksize__ = 64 * 1024; }

namespace {

// ---------------------------------------------------------------------------
// Constantes
// ---------------------------------------------------------------------------

constexpr int kTopWidth = 400;
constexpr int kBottomWidth = 320;
constexpr int kScreenHeight = 240;
constexpr int kPageCount = 5;
constexpr std::size_t kMaxFavorites = 64;
constexpr std::size_t kMaxGenres = 16;
constexpr std::size_t kMaxGroup = 32;     // episodes d'une meme serie
constexpr std::size_t kEpisodeSlots = 6;  // boutons d'episode visibles a la fois
constexpr float kDepth = 0.5f;
float gDepthOffset = 0.0f;
constexpr const char* kHubVersion = HUB_VERSION;
constexpr const char* kDataDirectory = "sdmc:/3ds/FlashGamesHub";
constexpr const char* kFavoritesPath = "sdmc:/3ds/FlashGamesHub/favorites.txt";
constexpr const char* kFavoritesTempPath = "sdmc:/3ds/FlashGamesHub/favorites.txt.tmp";
constexpr const char* kFavoritesBackupPath = "sdmc:/3ds/FlashGamesHub/favorites.txt.bak";
constexpr const char* kCachedCatalogPath = "sdmc:/3ds/FlashGamesHub/catalog.json";
constexpr const char* kCachedManifestPath = "sdmc:/3ds/FlashGamesHub/hub.json";
constexpr const char* kSeenGamesPath = "sdmc:/3ds/FlashGamesHub/seen-games.txt";
constexpr const char* kSeenGamesTempPath = "sdmc:/3ds/FlashGamesHub/seen-games.txt.tmp";
constexpr const char* kSeenGamesBackupPath = "sdmc:/3ds/FlashGamesHub/seen-games.txt.bak";
constexpr const char* kUiPrefsPath = "sdmc:/3ds/FlashGamesHub/ui.txt";
constexpr const char* kUiPrefsTempPath = "sdmc:/3ds/FlashGamesHub/ui.txt.tmp";
constexpr const char* kUiPrefsBackupPath = "sdmc:/3ds/FlashGamesHub/ui.txt.bak";

enum Page : int {
    kPageStore = 0,
    kPageLibrary,
    kPageUpdates,
    kPageStorage,
    kPageSettings,
};

constexpr const char* kTabLabels[kPageCount] = {"Boutique", "Jeux", "Màj", "Stockage", "Réglages"};

// Palette : fond ardoise, une couleur d'accent, des couleurs reservees aux statuts.
u32 kBg = C2D_Color32(13, 15, 23, 255);
u32 kBgTop = C2D_Color32(19, 22, 34, 255);
u32 kBgBottom = C2D_Color32(12, 14, 22, 255);
u32 kBar = C2D_Color32(23, 26, 40, 255);
constexpr u32 kShadow = C2D_Color32(6, 7, 11, 255);
u32 kSurface = C2D_Color32(29, 33, 50, 255);
u32 kSurface2 = C2D_Color32(44, 50, 74, 255);
u32 kBorder = C2D_Color32(62, 70, 101, 255);
constexpr u32 kText = C2D_Color32(244, 246, 253, 255);
constexpr u32 kMutedDefault = C2D_Color32(184, 192, 216, 255);
constexpr u32 kFaintDefault = C2D_Color32(137, 147, 177, 255);
u32 kMuted = kMutedDefault;
u32 kFaint = kFaintDefault;
// Couleurs du theme choisi dans les reglages.
u32 kAccent = C2D_Color32(96, 100, 236, 255);        // fonds (texte blanc)
u32 kAccentText = C2D_Color32(160, 170, 255, 255);   // texte et traits sur fond sombre
u32 kAccentDim = C2D_Color32(45, 49, 100, 255);
struct Theme {
    const char* name;
    u32 accent, text, dim;
};
constexpr int kThemeCount = 10;
constexpr Theme kThemes[kThemeCount] = {
    {"Indigo", C2D_Color32(96, 100, 236, 255), C2D_Color32(160, 170, 255, 255), C2D_Color32(45, 49, 100, 255)},
    {"Émeraude", C2D_Color32(30, 136, 94, 255), C2D_Color32(122, 224, 174, 255), C2D_Color32(26, 72, 60, 255)},
    {"Framboise", C2D_Color32(194, 54, 110, 255), C2D_Color32(255, 148, 190, 255), C2D_Color32(84, 34, 64, 255)},
    {"Mandarine", C2D_Color32(190, 92, 22, 255), C2D_Color32(255, 184, 108, 255), C2D_Color32(84, 52, 30, 255)},
    {"Océan", C2D_Color32(22, 116, 178, 255), C2D_Color32(120, 204, 250, 255), C2D_Color32(24, 60, 92, 255)},
    {"Violet", C2D_Color32(128, 82, 214, 255), C2D_Color32(196, 166, 255, 255), C2D_Color32(62, 42, 104, 255)},
    {"Rubis", C2D_Color32(186, 44, 58, 255), C2D_Color32(255, 142, 150, 255), C2D_Color32(86, 30, 40, 255)},
    {"Turquoise", C2D_Color32(12, 132, 132, 255), C2D_Color32(104, 226, 220, 255), C2D_Color32(18, 70, 74, 255)},
    {"Or", C2D_Color32(154, 116, 12, 255), C2D_Color32(250, 214, 96, 255), C2D_Color32(76, 60, 22, 255)},
    {"Rose", C2D_Color32(214, 82, 160, 255), C2D_Color32(255, 170, 220, 255), C2D_Color32(92, 38, 72, 255)},
};
struct Background {
    const char* name;
    u32 bg, top, bottom, bar, surface, surface2, border;
};
constexpr int kBackgroundCount = 5;
constexpr Background kBackgrounds[kBackgroundCount] = {
    {"Ardoise", C2D_Color32(13, 15, 23, 255), C2D_Color32(19, 22, 34, 255), C2D_Color32(12, 14, 22, 255), C2D_Color32(23, 26, 40, 255), C2D_Color32(29, 33, 50, 255), C2D_Color32(44, 50, 74, 255), C2D_Color32(62, 70, 101, 255)},
    {"Noir", C2D_Color32(0, 0, 0, 255), C2D_Color32(4, 4, 6, 255), C2D_Color32(0, 0, 0, 255), C2D_Color32(12, 12, 15, 255), C2D_Color32(22, 22, 27, 255), C2D_Color32(40, 40, 48, 255), C2D_Color32(66, 66, 78, 255)},
    {"Nuit", C2D_Color32(8, 16, 36, 255), C2D_Color32(14, 28, 60, 255), C2D_Color32(7, 13, 30, 255), C2D_Color32(17, 32, 66, 255), C2D_Color32(25, 42, 80, 255), C2D_Color32(40, 62, 108, 255), C2D_Color32(64, 90, 142, 255)},
    {"Prune", C2D_Color32(24, 11, 30, 255), C2D_Color32(40, 19, 50, 255), C2D_Color32(20, 9, 26, 255), C2D_Color32(46, 23, 56, 255), C2D_Color32(58, 31, 70, 255), C2D_Color32(82, 47, 98, 255), C2D_Color32(112, 70, 132, 255)},
    {"Forêt", C2D_Color32(9, 22, 18, 255), C2D_Color32(15, 36, 29, 255), C2D_Color32(8, 19, 15, 255), C2D_Color32(18, 42, 34, 255), C2D_Color32(26, 54, 44, 255), C2D_Color32(42, 78, 64, 255), C2D_Color32(66, 110, 92, 255)},
};
constexpr u32 kWhite = C2D_Color32(255, 255, 255, 255);
constexpr u32 kGold = C2D_Color32(255, 201, 76, 255);
constexpr u32 kOk = C2D_Color32(84, 205, 142, 255);
constexpr u32 kWarn = C2D_Color32(244, 188, 78, 255);
constexpr u32 kInfo = C2D_Color32(92, 184, 244, 255);
constexpr u32 kBad = C2D_Color32(244, 112, 118, 255);
constexpr u32 kBadFill = C2D_Color32(196, 60, 74, 255);
constexpr u32 kOther = C2D_Color32(96, 104, 134, 255);

constexpr u32 kTilePalette[6] = {
    C2D_Color32(214, 100, 86, 255), C2D_Color32(66, 130, 214, 255), C2D_Color32(56, 154, 116, 255),
    C2D_Color32(150, 102, 204, 255), C2D_Color32(204, 138, 52, 255), C2D_Color32(42, 148, 168, 255),
};

// La police n'existe qu'en trois tailles natives : on n'en utilise pas d'autres.
constexpr float kSmall = 0.38f;
constexpr float kBody = 0.48f;
constexpr float kTitle = 0.62f;

// Mise en page de l'ecran du bas. Les memes constantes servent au dessin et au tactile.
constexpr float kTabBarHeight = 38.0f;
constexpr float kTabWidth = 64.0f;
constexpr float kFooterY = 208.0f;
constexpr float kChipY = 43.0f;
constexpr float kChipHeight = 22.0f;
constexpr float kGenreChipX = 6.0f;
constexpr float kGenreChipW = 94.0f;
constexpr float kSearchChipX = 104.0f;
constexpr float kSearchChipW = 114.0f;
constexpr float kFavChipX = 222.0f;
constexpr float kRandomChipX = 270.0f;
constexpr float kSmallChipW = 44.0f;
constexpr float kRowVisibleHeight = 31.0f;
constexpr float kStoreListTop = 70.0f;
constexpr float kStoreRowHeight = 34.0f;
constexpr std::size_t kStoreRows = 4;
constexpr float kLibraryListTop = 72.0f;
constexpr float kLibraryRowHeight = 34.0f;
constexpr std::size_t kLibraryRows = 4;
constexpr float kFavoriteHitX = 278.0f;
constexpr float kDetailButtonY = 172.0f;
constexpr float kDetailButtonH = 30.0f;
constexpr float kDetailBackX = 6.0f;
constexpr float kDetailBackW = 40.0f;
constexpr float kDetailFormatX = 50.0f;
constexpr float kDetailFormatW = 58.0f;
constexpr float kDetailQueueW = 66.0f;
constexpr float kEpisodeX = 14.0f;
constexpr float kEpisodeY = 84.0f;
constexpr float kEpisodePitch = 49.0f;
constexpr float kPagerY = 143.0f;
constexpr float kFooterButtonY = 212.0f;
constexpr float kFooterButtonH = 24.0f;
constexpr float kResetX = 200.0f;
constexpr float kResetW = 114.0f;
constexpr float kRemoveX = 100.0f;
constexpr float kRemoveW = 108.0f;
constexpr float kLaunchX = 214.0f;
constexpr float kLaunchW = 100.0f;
constexpr float kPanelButtonX = 80.0f;
constexpr float kPanelButtonY = 148.0f;
constexpr float kPanelButtonW = 160.0f;
constexpr float kPanelButtonH = 28.0f;
constexpr float kRefreshButtonX = 6.0f;
constexpr float kRefreshButtonY = 171.0f;
constexpr float kRefreshButtonW = 130.0f;
constexpr float kRefreshButtonH = 31.0f;
constexpr float kGameUpdateButtonX = 142.0f;
constexpr float kGameUpdateButtonW = 172.0f;
constexpr float kHubButtonX = 206.0f;
constexpr float kHubButtonY = 58.0f;
constexpr float kHubButtonW = 100.0f;
constexpr float kHubButtonH = 32.0f;
constexpr float kClearCacheX = 6.0f;
constexpr float kClearCacheY = 172.0f;
constexpr float kClearCacheW = 308.0f;
constexpr float kClearCacheH = 30.0f;
// Reglages, regroupes par categorie (l'ordre de l'enum est celui de l'affichage).
enum SettingId : int {
    kSetLanguage = 0, kSetStartPage, kSetAutoCheck, kSetScreenSaver, kSetReset,  // General
    kSetTheme, kSetBackground, kSetContrast, kSetLargeText, kSetAnimations,                      // Affichage
    kSetFormat, kSetSort, kSetPlayableOnly,                                      // Boutique
    kSettingsCount,
};
constexpr int kCategoryCount = 3;
constexpr int kCategoryFirst[kCategoryCount + 1] = {kSetLanguage, kSetTheme, kSetFormat, kSettingsCount};
constexpr const char* kCategoryLabels[kCategoryCount] = {"Général", "Affichage", "Boutique"};
constexpr float kCategoryX = 6.0f;
constexpr float kCategoryW = 100.0f;
constexpr float kCategoryPitch = 104.0f;
constexpr float kSettingsTop = 70.0f;
constexpr float kSettingsRowHeight = 27.0f;
constexpr float kSegmentX = 196.0f;
constexpr float kSegmentW = 110.0f;
constexpr float kModalButtonY = 164.0f;
constexpr float kModalButtonH = 30.0f;
constexpr float kModalButtonW = 136.0f;
constexpr float kModalCancelX = 20.0f;
constexpr float kModalConfirmX = 164.0f;
constexpr float kModalToggleX = 30.0f;
constexpr float kModalToggleY = 122.0f;
constexpr float kModalToggleW = 260.0f;
constexpr float kModalToggleH = 26.0f;
constexpr float kCancelX = 244.0f;
constexpr float kCancelY = 210.0f;
constexpr float kCancelW = 68.0f;
constexpr float kCancelH = 20.0f;

// ---------------------------------------------------------------------------
// Etat
// ---------------------------------------------------------------------------

C3D_RenderTarget* gTop = nullptr;
C3D_RenderTarget* gBottom = nullptr;
C2D_TextBuf gTextBuffer = nullptr;
C2D_TextBuf gMeasureBuffer = nullptr;
C2D_Font gHubFont = nullptr;  // police choisie pour le texte en cours
C2D_Font gFonts[3]{};          // Poppins en trois tailles natives (aucun redimensionnement)
C2D_SpriteSheet gStoreScreenshotSheet = nullptr;
char gStoreScreenshotSheetPath[256]{};
char gPendingScreenshotCachePath[256]{};
bool gScreenshotLoading = false;
bool gScreenshotFailed = false;
bool gScreenshotPaused = false;  // a relancer quand le reseau sera libre
bool gScreensOff = false;        // retroeclairage eteint pendant un telechargement
u64 gLastInputTime = 0;

struct TileIconEntry {
    char source[256];
    C2D_SpriteSheet sheet;
    bool loaded;
    unsigned nextRetryFrame;  // image absente : on reessaie plus tard (telechargement en cours)
};
constexpr std::size_t kTileIconCacheSize = 32;
TileIconEntry gTileIconCache[kTileIconCacheSize]{};
std::size_t gNextTileIconCacheEntry = 0;
C2D_SpriteSheet gRetiredTileSheets[kTileIconCacheSize]{};
std::size_t gRetiredTileSheetCount = 0;

// Un PNG, un JPEG ou une page HTML passes a Tex3DS peuvent faire planter la console.
bool looksLikeForeignFile(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    unsigned char head[4]{};
    const std::size_t read = std::fread(head, 1, sizeof(head), file);
    std::fclose(file);
    if (read < sizeof(head)) return true;
    return !std::memcmp(head, "\x89PNG", 4) || !std::memcmp(head, "\xFF\xD8\xFF", 3) ||
           !std::memcmp(head, "GIF8", 4) || !std::memcmp(head, "RIFF", 4) ||
           !std::memcmp(head, "<!DO", 4) || !std::memcmp(head, "<htm", 4);
}

C2D_SpriteSheet loadValidSpriteSheet(const char* path) {
    if (looksLikeForeignFile(path)) return nullptr;
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (sheet && C2D_SpriteSheetCount(sheet) == 0) {
        C2D_SpriteSheetFree(sheet);
        return nullptr;
    }
    return sheet;
}

// Captures a liberer : seulement apres C3D_FrameBegin, quand le GPU a fini l'image precedente.
C2D_SpriteSheet gRetiredScreenshots[8]{};
std::size_t gRetiredScreenshotCount = 0;

void retireScreenshotSheet(C2D_SpriteSheet sheet) {
    if (!sheet) return;
    if (gRetiredScreenshotCount < 8) gRetiredScreenshots[gRetiredScreenshotCount++] = sheet;
    else { C3D_FrameSync(); C2D_SpriteSheetFree(sheet); }
}

void flushRetiredScreenshots() {
    for (std::size_t i = 0; i < gRetiredScreenshotCount; ++i) C2D_SpriteSheetFree(gRetiredScreenshots[i]);
    gRetiredScreenshotCount = 0;
}

void flushRetiredTileSheets() {
    for (std::size_t i = 0; i < gRetiredTileSheetCount; ++i) {
        if (gRetiredTileSheets[i]) {
            C2D_SpriteSheetFree(gRetiredTileSheets[i]);
            gRetiredTileSheets[i] = nullptr;
        }
    }
    gRetiredTileSheetCount = 0;
}

GameCatalog gCatalog{};
GameCatalog gCachedCatalog{};
GameCatalog gDownloadedCatalog{};
HubManifest gHubManifest{};
HubManifest gDownloadedHubManifest{};
InstalledGameList gInstalledGames{};
bool gCatalogLoaded = false;
bool gHubManifestLoaded = false;
bool gInstalledGamesLoaded = false;
bool gRomfsReady = false;
bool gStorageAvailable = false;
u64 gStorageFreeBytes = 0;
u64 gStorageTotalBytes = 0;
u64 gCachedInstalledBytes = 0;
u64 gCachedCatalogDataBytes = 0;
bool gQuit = false;
bool gPowerReady = false;
u64 gRelaunchTitleId = 0;
bool gDownloading = false;
bool gConfirmUninstall = false;
bool gConfirmReinstall = false;
bool gConfirmReinstallOlderVersion = false;
bool gConfirmReleaseNotes = false;
bool gConfirmReleaseNotesQueued = false;
bool gConfirmQuit = false;   // quitter pendant un telechargement
bool gConfirmReset = false;  // reinitialiser les reglages
bool gDeleteSavesOnUninstall = false;
bool gStoreDetailOpen = false;
std::size_t gStoreDetailGameIndex = GameCatalog::kMaxGames;
std::size_t gStoreScreenshotIndex = 0;

int gCurrentPage = kPageStore;
int gSettingsSel = 0;  // ligne surlignee dans les reglages
float gTabIndicator = 0.0f;
float gStoreScrollAnim = 0.0f;
float gLibraryScrollAnim = 0.0f;
float gStoreSelAnim = 0.0f;
float gLibrarySelAnim = 0.0f;
float gDetailAnim = 0.0f;
float gPreviewAnim = 1.0f;
std::size_t gPreviewKey = static_cast<std::size_t>(-1);
float gProgressAnim = 0.0f;
u64 gProgressSampleBytes = 0;
u64 gProgressSampleTime = 0;
u64 gProgressLastByteTime = 0;
u64 gDownloadBytesPerSecond = 0;
u64 gEstimatedSecondsRemaining = 0;
bool gProgressSampleReady = false;
unsigned gFrame = 0;
unsigned gHoldFrames = 0;

char gGenres[kMaxGenres][48]{};
std::size_t gGenreCount = 0;
std::size_t gGenreFilterIndex = 0;
char gSearchQuery[128]{};
bool gSearchKeyboardOpen = false;
bool gFavoritesOnly = false;
bool gStoreCiaFormat = false;
bool gIsNew3DS = false;
bool gConsoleModelKnown = false;
std::size_t gFiltered[GameCatalog::kMaxGames]{};
std::size_t gGroupCount[GameCatalog::kMaxGames]{};  // nombre de jeux regroupes dans chaque ligne
bool gGroupMixed[GameCatalog::kMaxGames]{};         // statuts differents dans le groupe
std::size_t gFilteredCount = 0;
unsigned gFilterGeneration = 1;  // change a chaque reconstruction de la liste
std::size_t gStoreSel = 0;
std::size_t gStoreScroll = 0;
std::size_t gLibrarySel = 0;
std::size_t gLibraryScroll = 0;

struct QueuedPackage {
    char gameId[64];
    char format[12];
};
QueuedPackage gDownloadQueue[InstalledGameList::kMaxGames]{};
std::size_t gDownloadQueueCount = 0;
bool gQueuedPackageActive = false;
bool gQueueIsUpdateAll = false;
unsigned gQueueFailures = 0;  // echecs pendant "Tout mettre a jour"
char gCurrentGamePackageId[64]{};

char gFavoriteIds[kMaxFavorites][64]{};
std::size_t gFavoriteCount = 0;
char gSeenGameIds[GameCatalog::kMaxGames][64]{};
std::size_t gSeenGameCount = 0;
bool gSeenGameListLoaded = false;

char gToast[128]{};

// Mises a jour : memoire par image (evite de reparcourir catalogue x jeux installes
// a chaque appel de dessin) et file "tout mettre a jour".
bool gUpdateCacheValid = false;
std::size_t gUpdateCacheCount = 0;
std::size_t gUpdateCacheFirst = 0;
bool gUpdateToastShown = false;
bool gHomeBlocked = false;
int gToastFrames = 0;

HubSettings gSettings{};
int& gLang = gSettings.language;
bool& gAutoCheckUpdates = gSettings.autoCheckUpdates;
bool& gDefaultCiaFormat = gSettings.defaultCiaFormat;
int& gStoreSortMode = gSettings.storeSortMode;
bool& gHighContrast = gSettings.highContrast;
bool& gLargeText = gSettings.largeText;

// Reglages propres a l'interface, gardes dans ui.txt.
struct UiPrefs {
    int theme = 0;
    bool animations = true;
    bool playableOnly = false;
    bool startOnLibrary = false;
    int screenSaver = 0;  // index dans kScreenSaverSeconds
    int background = 0;
};
constexpr int kScreenSaverCount = 4;
constexpr int kScreenSaverSeconds[kScreenSaverCount] = {0, 30, 60, 180};
UiPrefs gPrefs{};

// Les textes de l'interface sont ecrits en francais dans le code ; L() renvoie la
// version anglaise quand la langue choisie est l'anglais.
struct Translation {
    const char* fr;
    const char* en;
    const char* it;
    const char* es;
};
constexpr Translation kTranslations[] = {
    {"Disponible", "Available", "Disponibile", "Disponible"},
    {"Indisponible", "Unavailable", "Non disponibile", "No disponible"},
    {"Bientôt", "Coming soon", "In arrivo", "Próximamente"},
    {"En dev.", "In dev.", "In svil.", "En des."},
    {"En développement", "In development", "In sviluppo", "En desarrollo"},
    {"Terminé", "Finished", "Completato", "Terminado"},
    {"Arrêté", "Discontinued", "Interrotto", "Abandonado"},
    {"Inconnu", "Unknown", "Sconosciuto", "Desconocido"},
    {"Compatible", "Compatible", "Compatibile", "Compatible"},
    {"Non compatible", "Incompatible", "Non compatibile", "No compatible"},
    {"Non vérifié", "Unverified", "Non verificato", "Sin verificar"},
    {"Retiré des favoris", "Removed from favorites", "Rimosso dai preferiti", "Quitado de favoritos"},
    {"Échec de l'écriture sur la carte SD", "SD card write failed", "Scrittura sulla SD fallita", "Error al escribir en la SD"},
    {"Limite de favoris atteinte", "Favorites limit reached", "Limite di preferiti raggiunto", "Límite de favoritos alcanzado"},
    {"Ajouté aux favoris", "Added to favorites", "Aggiunto ai preferiti", "Añadido a favoritos"},
    {"Nom, genre ou description", "Name, genre or description", "Nome, genere o descrizione", "Nombre, género o descripción"},
    {"Annuler", "Cancel", "Annulla", "Cancelar"},
    {"Cache catalogue  %s", "Catalog cache  %s", "Cache catalogo  %s", "Caché del catálogo  %s"},
    {"Capture indisponible", "Screenshot unavailable", "Schermata non disponibile", "Captura no disponible"},
    {"Téléchargement indisponible", "Download unavailable", "Download non disponibile", "Descarga no disponible"},
    {"Jeu ajouté à la file", "Game added to queue", "Gioco aggiunto alla coda", "Juego añadido a la cola"},
    {"Jeu déjà dans la file", "Game is already queued", "Gioco già in coda", "El juego ya está en cola"},
    {"File de téléchargements pleine", "Download queue is full", "Coda di download piena", "Cola de descargas llena"},
    {"File terminée", "Queue finished", "Coda completata", "Cola terminada"},
    {"File", "Queue", "Coda", "Cola"},
    {"File : %u paquet(s)", "Queue: %u package(s)", "Coda: %u pacchetto/i", "Cola: %u paquete(s)"},
    {"Réinstallation via A uniquement", "Use A to confirm a reinstall", "Premi A per reinstallare", "Usa A para reinstalar"},
    {"Format", "Format", "Formato", "Formato"},
    {"Genre", "Genre", "Genere", "Género"},
    {"Effacer", "Clear", "Cancella", "Borrar"},
    {"Chercher", "Search", "Cerca", "Buscar"},
    {"Manifeste indisponible", "Manifest unavailable", "Manifest non disponibile", "Manifiesto no disponible"},
    {"Aucune version publiée", "No published version", "Nessuna versione pubblicata", "Ninguna versión publicada"},
    {"Nouvelle version disponible", "New version available", "Nuova versione disponibile", "Nueva versión disponible"},
    {"Hub à jour", "Hub up to date", "Hub aggiornato", "Hub actualizado"},
    {"Synchronisation", "Syncing", "Sincronizzazione", "Sincronizando"},
    {"En ligne", "Online", "Online", "En línea"},
    {"Hors ligne", "Offline", "Offline", "Sin conexión"},
    {"Cache du %02u/%02u", "Cached %02u/%02u", "Cache del %02u/%02u", "Caché del %02u/%02u"},
    {"Catalogue absent", "No catalog", "Catalogo assente", "Sin catálogo"},
    {"Catalogue local", "Local catalog", "Catalogo locale", "Catálogo local"},
    {"Aucune information", "No information", "Nessuna informazione", "Sin información"},
    {"Aucune description.", "No description.", "Nessuna descrizione.", "Sin descripción."},
    {"Favori", "Favorite", "Preferito", "Favorito"},
    {"Chargement du catalogue", "Loading catalog", "Caricamento catalogo", "Cargando catálogo"},
    {"Connexion en cours...", "Connecting...", "Connessione in corso...", "Conectando..."},
    {"Catalogue indisponible", "Catalog unavailable", "Catalogo non disponibile", "Catálogo no disponible"},
    {"Vérifiez la connexion Wi-Fi, puis actualisez.", "Check your Wi-Fi connection, then refresh.", "Controlla il Wi-Fi, poi aggiorna.", "Revisa el Wi-Fi y actualiza."},
    {"Aucun résultat", "No results", "Nessun risultato", "Sin resultados"},
    {"Aucun jeu ne correspond à la recherche ou aux filtres.", "No game matches the search or filters.", "Nessun gioco corrisponde alla ricerca o ai filtri.", "Ningún juego coincide con la búsqueda o los filtros."},
    {"Aucun jeu installé", "No installed games", "Nessun gioco installato", "Ningún juego instalado"},
    {"Les jeux installés apparaîtront ici.", "Installed games will appear here.", "I giochi installati appariranno qui.", "Los juegos instalados aparecerán aquí."},
    {"Mise à jour", "Update", "Aggiornamento", "Actualización"},
    {"À jour", "Up to date", "Aggiornato", "Al día"},
    {"VERSION INSTALLÉE", "INSTALLED VERSION", "VERSIONE INSTALLATA", "VERSIÓN INSTALADA"},
    {"VERSION DU CATALOGUE", "CATALOG VERSION", "VERSIONE DEL CATALOGO", "VERSIÓN DEL CATÁLOGO"},
    {"Inconnue", "Unknown", "Sconosciuta", "Desconocida"},
    {"TAILLE SUR LA CARTE SD", "SIZE ON SD CARD", "SPAZIO SULLA SD", "TAMAÑO EN LA SD"},
    {"Dernière version  %s", "Latest version  %s", "Ultima versione  %s", "Última versión  %s"},
    {"Minimum requis  %s", "Minimum required  %s", "Minimo richiesto  %s", "Mínimo requerido  %s"},
    {"Connectez-vous pour vérifier les versions.", "Connect to check versions.", "Connettiti per controllare le versioni.", "Conéctate para comprobar las versiones."},
    {"JEUX", "GAMES", "GIOCHI", "JUEGOS"},
    {"mises à jour", "updates", "aggiornamenti", "actualizaciones"},
    {"mise à jour", "update", "aggiornamento", "actualización"},
    {"disponible", "available", "disponibile", "disponible"},
    {"Aucune donnée", "No data", "Nessun dato", "Sin datos"},
    {"Carte SD indisponible", "SD card unavailable", "Scheda SD non disponibile", "Tarjeta SD no disponible"},
    {"Insérez une carte SD pour voir l'espace disponible.", "Insert an SD card to see free space.", "Inserisci una SD per vedere lo spazio libero.", "Inserta una SD para ver el espacio libre."},
    {"CARTE SD", "SD CARD", "SCHEDA SD", "TARJETA SD"},
    {"libres", "free", "liberi", "libres"},
    {"%s utilisés (%u %%)", "%s used (%u %%)", "%s usati (%u %%)", "%s usados (%u %%)"},
    {"Jeux installés  %s", "Installed games  %s", "Giochi installati  %s", "Juegos instalados  %s"},
    {"Genre : %s", "Genre: %s", "Genere: %s", "Género: %s"},
    {"Tous", "All", "Tutti", "Todos"},
    {"Rechercher", "Search", "Cerca", "Buscar"},
    {"Favoris", "Favorites", "Preferiti", "Favoritos"},
    {"Réessayer", "Retry", "Riprova", "Reintentar"},
    {"Réinitialiser", "Reset", "Ripristina", "Restablecer"},
    {"Aucun catalogue valide n'est chargé.", "No valid catalog is loaded.", "Nessun catalogo valido caricato.", "No hay un catálogo válido."},
    {"Le catalogue dépasse la limite de taille.", "The catalog exceeds the size limit.", "Il catalogo supera il limite di dimensione.", "El catálogo supera el tamaño límite."},
    {"Le catalogue reçu est invalide.", "The downloaded catalog is invalid.", "Il catalogo ricevuto non è valido.", "El catálogo recibido no es válido."},
    {"Signature du catalogue invalide.", "Catalog signature is invalid.", "Firma del catalogo non valida.", "Firma del catálogo no válida."},
    {"Le catalogue distant est plus ancien; cache conservé.", "The remote catalog is older; cached catalog kept.", "Catalogo remoto più vecchio; cache conservata.", "Catálogo remoto más antiguo; se conserva la caché."},
    {"Catalogue trop volumineux", "Catalog too large", "Catalogo troppo grande", "Catálogo demasiado grande"},
    {"Catalogue invalide", "Invalid catalog", "Catalogo non valido", "Catálogo no válido"},
    {"Aucun jeu à découvrir", "No games to discover", "Nessun gioco da scoprire", "No hay juegos que descubrir"},
    {"Modifiez la recherche ou les filtres.", "Change the search or filters.", "Modifica la ricerca o i filtri.", "Cambia la búsqueda o los filtros."},
    {"Jeu %u sur %u", "Game %u of %u", "Gioco %u di %u", "Juego %u de %u"},
    {"%u jeu(x) installé(s)", "%u installed game(s)", "%u gioco/i installato/i", "%u juego(s) instalado(s)"},
    {"Installée %s  ·  Dernière %s", "Installed %s  ·  Latest %s", "Installata %s  ·  Ultima %s", "Instalada %s  ·  Última %s"},
    {"Installée %s", "Installed %s", "Installata %s", "Instalada %s"},
    {"JEUX INSTALLÉS", "INSTALLED GAMES", "GIOCHI INSTALLATI", "JUEGOS INSTALADOS"},
    {"Tout est à jour", "Everything is up to date", "Tutto aggiornato", "Todo está al día"},
    {"%u mise(s) à jour disponible(s)", "%u update(s) available", "%u aggiornamento/i disponibile/i", "%u actualización(es) disponible(s)"},
    {"Actualisation...", "Refreshing...", "Aggiorno...", "Actualizando..."},
    {"Actualiser", "Refresh", "Aggiorna", "Actualizar"},
    {"Télécharger la mise à jour", "Download update", "Scarica aggiornamento", "Descargar actualización"},
    {"Notes de version", "Release notes", "Note di versione", "Notas de la versión"},
    {"Télécharger", "Download", "Scarica", "Descargar"},
    {"Installer CIA", "Install CIA", "Installa CIA", "Instalar CIA"},
    {"Format .3dsx", ".3dsx format", "Formato .3dsx", "Formato .3dsx"},
    {"Format .cia", ".cia format", "Formato .cia", "Formato .cia"},
    {"Installation CIA...", "Installing CIA...", "Installazione CIA...", "Instalando CIA..."},
    {"Vérification SHA-256...", "Verifying SHA-256...", "Verifica SHA-256...", "Verificando SHA-256..."},
    {"Fiche du jeu", "Game details", "Scheda del gioco", "Ficha del juego"},
    {"Retour", "Back", "Indietro", "Atrás"},
    {"Épisodes", "Episodes", "Episodi", "Episodios"},
    {"Captures d’écran", "Screenshots", "Schermate", "Capturas de pantalla"},
    {"Aucune capture publiée", "No screenshots published", "Nessuna schermata pubblicata", "No hay capturas publicadas"},
    {"Chargement de la capture...", "Loading screenshot...", "Caricamento schermata...", "Cargando captura..."},
    {"Ouvrir la fiche", "Open details", "Apri scheda", "Abrir ficha"},
    {"Télécharger .3dsx", "Download .3dsx", "Scarica .3dsx", "Descargar .3dsx"},
    {"Jeu installé", "Game installed", "Gioco installato", "Juego instalado"},
    {"Échec de l'installation", "Installation failed", "Installazione fallita", "Error de instalación"},
    {"Désinstallation indisponible", "Uninstall unavailable", "Disinstallazione non disponibile", "Desinstalación no disponible"},
    {"Jeu supprimé, bibliothèque à actualiser", "Game removed; refresh library", "Gioco rimosso; aggiorna la libreria", "Juego eliminado; actualiza la biblioteca"},
    {"Boutique", "Store", "Negozio", "Tienda"},
    {"A classer", "Uncategorized", "Da classificare", "Sin clasificar"},
    {"Arcade / labyrinthe", "Arcade / maze", "Arcade / labirinto", "Arcade / laberinto"},
    {"Total %s", "Total %s", "Totale %s", "Total %s"},
    {"Ép. %u", "Ep. %u", "Ep. %u", "Ep. %u"},
    {"Titre CIA introuvable", "CIA title not found", "Titolo CIA non trovato", "Título CIA no encontrado"},
    {"Lancement CIA impossible", "Cannot launch CIA", "Impossibile avviare il CIA", "No se puede iniciar el CIA"},
    {"Compatibilité non vérifiée", "Compatibility is unverified", "Compatibilità non verificata", "Compatibilidad sin verificar"},
    {"Modèle de console indisponible", "Console model unavailable", "Modello di console non disponibile", "Modelo de consola no disponible"},
    {"Clavier de recherche indisponible", "Search keyboard unavailable", "Tastiera non disponibile", "Teclado no disponible"},
    {"Téléchargement terminé", "Download complete", "Download completato", "Descarga completada"},
    {"Téléchargement  %u %%", "Downloading  %u %%", "Download  %u %%", "Descargando  %u %%"},
    {"Reste %s", "%s left", "Restano %s", "Quedan %s"},
    {"Calcul du débit...", "Calculating speed...", "Calcolo velocità...", "Calculando velocidad..."},
    {"Jeu déjà installé", "Game already installed", "Gioco già installato", "Juego ya instalado"},
    {"Déjà installé", "Already installed", "Già installato", "Ya instalado"},
    {"Installer", "Install", "Installa", "Instalar"},
    {"Réinstallation", "Reinstall", "Reinstallazione", "Reinstalación"},
    {"Réinstaller", "Reinstall", "Reinstalla", "Reinstalar"},
    {"Voulez-vous réinstaller cette application ?", "Do you want to reinstall this app?", "Vuoi reinstallare questa applicazione?", "¿Quieres reinstalar esta aplicación?"},
    {"Catalogue plus ancien. Continuer ?", "Older catalog version. Continue?", "Catalogo più vecchio. Continuare?", "Catálogo más antiguo. ¿Continuar?"},
    {"Oui", "Yes", "Sì", "Sí"},
    {"Non", "No", "No", "No"},
    {"Réinstallation annulée", "Reinstallation cancelled", "Reinstallazione annullata", "Reinstalación cancelada"},
    {"Mise à jour annulée", "Update cancelled", "Aggiornamento annullato", "Actualización cancelada"},
    {"Une version plus récente est déjà installée", "A newer version is already installed", "È già installata una versione più recente", "Ya hay una versión más reciente"},
    {"Mettre à jour", "Update", "Aggiorna", "Actualizar"},
    {"Hub mis à jour", "Hub updated", "Hub aggiornato", "Hub actualizado"},
    {"Échec de la mise à jour du Hub", "Hub update failed", "Aggiornamento Hub fallito", "Error al actualizar el Hub"},
    {"Màj Hub", "Update Hub", "Agg. Hub", "Act. Hub"},
    {"Màj Jeux", "Update Games", "Agg. giochi", "Act. juegos"},
    {"Captures", "Screenshots", "Schermate", "Capturas"},
    {"Téléchargement...", "Downloading...", "Download...", "Descargando..."},
    {"Aucune mise à jour", "No update available", "Nessun aggiornamento", "Sin actualizaciones"},
    {"Mise à jour installée", "Update installed", "Aggiornamento installato", "Actualización instalada"},
    {"Échec, version précédente conservée", "Failed; previous version kept", "Fallito; versione precedente conservata", "Error; se conserva la versión anterior"},
    {"Cache catalogue", "Catalog cache", "Cache catalogo", "Caché del catálogo"},
    {"Vider le cache", "Clear cache", "Svuota cache", "Vaciar caché"},
    {"Cache vidé", "Cache cleared", "Cache svuotata", "Caché vaciada"},
    {"Échec du vidage du cache", "Failed to clear cache", "Impossibile svuotare la cache", "No se pudo vaciar la caché"},
    {"Fichier vérifié", "File verified", "File verificato", "Archivo verificado"},
    {"Espace libre", "Free space", "Spazio libero", "Espacio libre"},
    {"Espace utilisé", "Used space", "Spazio usato", "Espacio usado"},
    {"Capacité totale", "Total capacity", "Capacità totale", "Capacidad total"},
    {"Jeux installés", "Installed games", "Giochi installati", "Juegos instalados"},
    {"Les mesures s'afficheront ici.", "Measurements will appear here.", "Le misure appariranno qui.", "Aquí aparecerán las medidas."},
    {"Synchronisation...", "Syncing...", "Sincronizzo...", "Sincronizando..."},
    {"Jeux", "Games", "Giochi", "Juegos"},
    {"Màj", "Updates", "Agg.", "Act."},
    {"Stockage", "Storage", "Memoria", "Espacio"},
    {"Réglages", "Settings", "Opzioni", "Ajustes"},
    {"Onglets", "Tabs", "Schede", "Pestañas"},
    {"Quitter", "Quit", "Esci", "Salir"},
    {"Divers", "Mixed", "Vari", "Varios"},
    {"LANGUE", "LANGUAGE", "LINGUA", "IDIOMA"},
    {"Vérification auto", "Auto-check updates", "Controllo automatico", "Comprobación auto"},
    {"Format par défaut", "Default format", "Formato predefinito", "Formato por defecto"},
    {"Tri boutique", "Store sorting", "Ordine del negozio", "Orden de la tienda"},
    {"Contraste élevé", "High contrast", "Contrasto elevato", "Alto contraste"},
    {"Texte agrandi", "Larger text", "Testo grande", "Texto grande"},
    {"Réglages enregistrés", "Settings saved", "Impostazioni salvate", "Ajustes guardados"},
    {"Hasard", "Random", "A caso", "Al azar"},
    {"Reprendre", "Resume", "Riprendi", "Continuar"},
    {"Toucher", "Tap", "Tocca", "Toca"},
    {"Y : conserver les sauvegardes", "Y: keep saves", "Y: conserva salvataggi", "Y: conservar partidas"},
    {"Y : supprimer les sauvegardes", "Y: delete saves", "Y: elimina salvataggi", "Y: borrar partidas"},
    {"Sauvegardes CIA gérées par le système", "CIA saves are managed by the system", "Salvataggi CIA gestiti dal sistema", "Partidas CIA gestionadas por el sistema"},
    {"Exportation des sauvegardes échouée", "Save export failed", "Esportazione salvataggi fallita", "Error al exportar partidas"},
    {"Restauration des sauvegardes impossible", "Could not restore saves", "Impossibile ripristinare i salvataggi", "No se pudieron restaurar las partidas"},
    {"Jeu désinstallé, sauvegardes conservées", "Game uninstalled; saves kept", "Gioco disinstallato, salvataggi conservati", "Juego desinstalado; partidas conservadas"},
    {"Aucun jeu récemment joué", "No recently played game", "Nessun gioco recente", "Ningún juego reciente"},
    {"Découvrir des jeux", "Browse games", "Scopri giochi", "Descubrir juegos"},
    {"Activée", "On", "Attivo", "Activado"},
    {"Désactivée", "Off", "Disattivo", "Desactivado"},
    {"Nom", "Name", "Nome", "Nombre"},
    {"Taille", "Size", "Peso", "Tamaño"},
    {"Date", "Date", "Data", "Fecha"},
    {"Nouveau", "New", "Nuovo", "Nuevo"},
    {"Statut", "Status", "Stato", "Estado"},
    {"Langue", "Language", "Lingua", "Idioma"},
    {"Langue enregistrée", "Language saved", "Lingua salvata", "Idioma guardado"},
    {"Choisissez la langue de l'interface.", "Choose the interface language.", "Scegli la lingua dell'interfaccia.", "Elige el idioma de la interfaz."},
    {"Appuyez sur A ou touchez un bouton pour changer.", "Press A or tap a button to change.", "Premi A o tocca un pulsante.", "Pulsa A o toca un botón."},
    {"Chargeur Homebrew indisponible", "Homebrew loader unavailable", "Homebrew loader non disponibile", "Cargador homebrew no disponible"},
    {"Fichier de jeu introuvable", "Game file not found", "File di gioco non trovato", "Archivo del juego no encontrado"},
    {"A pour confirmer la désinstallation", "Press A to confirm uninstall", "Premi A per disinstallare", "Pulsa A para desinstalar"},
    {"Désinstallation annulée", "Uninstall cancelled", "Disinstallazione annullata", "Desinstalación cancelada"},
    {"Jeu désinstallé", "Game uninstalled", "Gioco disinstallato", "Juego desinstalado"},
    {"Échec de la désinstallation", "Uninstall failed", "Disinstallazione fallita", "Error al desinstalar"},
    {"Jeu désinstallé, dossier non supprimé", "Game uninstalled; folder could not be removed", "Disinstallato; cartella non rimossa", "Desinstalado; carpeta no eliminada"},
    {"Restauration de la désinstallation échouée", "Uninstall rollback failed", "Ripristino disinstallazione fallito", "Error al revertir la desinstalación"},
    {"Aucun fichier de jeu trouvé", "Game file not found", "File di gioco non trovato", "Archivo del juego no encontrado"},
    {"Lancer", "Launch", "Avvia", "Jugar"},
    {"Retirer", "Remove", "Rimuovi", "Quitar"},
    {"Désinstaller", "Uninstall", "Disinstalla", "Desinstalar"},
    {"Confirmer la désinstallation", "Confirm uninstall", "Conferma disinstallazione", "Confirmar desinstalación"},
    {"Tout mettre à jour", "Update all", "Aggiorna tutto", "Actualizar todo"},
    {"Tout màj", "Update all", "Agg. tutto", "Act. todo"},
    {"Mises à jour terminées", "Updates finished", "Aggiornamenti completati", "Actualizaciones terminadas"},
    {"Mise à jour suivante...", "Next update...", "Prossimo aggiornamento...", "Siguiente actualización..."},
    {"Installation en cours...", "Installation in progress...", "Installazione in corso...", "Instalación en curso..."},
    {"Liste des jeux installés illisible", "Installed games list unreadable", "Elenco giochi illeggibile", "Lista de juegos ilegible"},
    {"Jeu indisponible", "Game unavailable", "Gioco non disponibile", "Juego no disponible"},
    {"Format inconnu", "Unknown format", "Formato sconosciuto", "Formato desconocido"},
    {"Pas de version .3dsx", "No .3dsx version", "Nessuna versione .3dsx", "No hay versión .3dsx"},
    {"Informations du jeu incomplètes", "Incomplete game information", "Informazioni del gioco incomplete", "Información del juego incompleta"},
    {"Format différent de l'installation", "Format differs from installed one", "Formato diverso da quello installato", "Formato distinto al instalado"},
    {"Déjà à jour", "Already up to date", "Già aggiornato", "Ya está al día"},
    {"Annulé", "Cancelled", "Annullato", "Cancelado"},
    {"Espace SD insuffisant", "Not enough SD space", "Spazio SD insufficiente", "Espacio SD insuficiente"},
    {"Espace SD indisponible", "SD free space unavailable", "Spazio SD non leggibile", "Espacio SD no disponible"},
    {"Téléchargement échoué", "Download failed", "Download fallito", "Error de descarga"},
    {"Écriture SD impossible", "SD write failed", "Impossibile scrivere sulla SD", "No se puede escribir en la SD"},
    {"Taille du fichier inattendue", "Unexpected file size", "Dimensione file inattesa", "Tamaño de archivo inesperado"},
    {"Fichier corrompu (SHA-256)", "Corrupted file (SHA-256)", "File corrotto (SHA-256)", "Archivo dañado (SHA-256)"},
    {"Fichier introuvable sur le serveur", "File not found on server", "File non trovato sul server", "Archivo no encontrado en el servidor"},
    {"Erreur de certificat HTTPS", "HTTPS certificate error", "Errore certificato HTTPS", "Error de certificado HTTPS"},
    {"Connexion trop lente", "Connection too slow", "Connessione troppo lenta", "Conexión demasiado lenta"},
    {"Connexion impossible", "Cannot connect", "Impossibile connettersi", "No se puede conectar"},
    {"Installation impossible", "Installation failed", "Installazione impossibile", "No se puede instalar"},
    {"Service AM indisponible", "AM service unavailable", "Servizio AM non disponibile", "Servicio AM no disponible"},
    {"CIA invalide", "Invalid CIA", "CIA non valido", "CIA no válido"},
    {"CIA d'un autre jeu", "CIA belongs to another game", "CIA di un altro gioco", "CIA de otro juego"},
    {"Démarrage de l'installation refusé", "Install start refused", "Avvio installazione rifiutato", "Inicio de instalación rechazado"},
    {"Le système a refusé le CIA", "System rejected the CIA", "Il sistema ha rifiutato il CIA", "El sistema rechazó el CIA"},
    {"Écriture de l'installation échouée", "Install write failed", "Scrittura installazione fallita", "Error al escribir la instalación"},
    {"Lecture du CIA impossible", "Could not read the CIA", "Impossibile leggere il CIA", "No se puede leer el CIA"},
    {"Mémoire insuffisante", "Not enough memory", "Memoria insufficiente", "Memoria insuficiente"},
    {"Finalisation du CIA échouée", "Could not finalize the CIA", "Finalizzazione CIA fallita", "No se pudo finalizar el CIA"},
    {"Installé, liste non mise à jour", "Installed, list not updated", "Installato, elenco non aggiornato", "Instalado; lista no actualizada"},
    {"Impossible de remplacer l'ancienne version", "Cannot replace old version", "Impossibile sostituire la vecchia versione", "No se puede reemplazar la versión anterior"},
    {"Liste des jeux non mise à jour", "Games list not updated", "Elenco giochi non aggiornato", "Lista de juegos no actualizada"},
    {"Manifeste du Hub invalide", "Invalid Hub manifest", "Manifest Hub non valido", "Manifiesto del Hub no válido"},
    {"B : annuler", "B: cancel", "B: annulla", "B: cancelar"},
    {"Téléchargement suivant", "Next download", "Prossimo download", "Siguiente descarga"},
    {"Mode sans échec", "Safe mode", "Modalità provvisoria", "Modo seguro"},
    {"Téléchargement %u %% · %s/s · reste %s", "Downloading %u %% · %s/s · %s left", "Download %u %% · %s/s · restano %s", "Descarga %u %% · %s/s · quedan %s"},
    {"Catalogue plus ancien", "Older catalog", "Catalogo più vecchio", "Catálogo antiguo"},
    {"Installé", "Installed", "Installato", "Instalado"},
    {"Autre", "Other", "Altro", "Otros"},
    {"Téléchargement annulé", "Download cancelled", "Download annullato", "Descarga cancelada"},
    {"Annulé — reprise possible", "Cancelled — can resume", "Annullato — riprendibile", "Cancelado — se puede reanudar"},
    {"Tampon de téléchargement indisponible", "Download buffer unavailable", "Buffer download non disponibile", "Búfer de descarga no disponible"},
    {"Buffer SD indisponible", "SD buffer unavailable", "Buffer SD non disponibile", "Búfer SD no disponible"},
    {"Vérification SHA indisponible", "SHA verification unavailable", "Verifica SHA non disponibile", "Verificación SHA no disponible"},
    {"Installée", "Installed", "Installata", "Instalado"},
    {"Catalogue", "Catalog", "Catalogo", "Catálogo"},
    {"Dernière partie", "Last played", "Ultima partita", "Última partida"},
    {"Jamais", "Never", "Mai", "Nunca"},
    {"disponibles", "available", "disponibili", "disponibles"},
    {"%u jeu(x)", "%u game(s)", "%u gioco/i", "%u juego(s)"},
    {"Ouvrir", "Open", "Apri", "Abrir"},
    {"Choisir", "Select", "Scegli", "Elegir"},
    {"Modifier", "Change", "Cambia", "Cambiar"},
    {"+ File", "+ Queue", "+ Coda", "+ Cola"},
    {"Capture %u / %u", "Screenshot %u / %u", "Schermata %u / %u", "Captura %u / %u"},
    {"Cherche les nouveautés à chaque démarrage.", "Looks for new content at every start.", "Cerca novità a ogni avvio.", "Busca novedades en cada inicio."},
    {"Format proposé pour les nouveaux jeux.", "Format offered for new games.", "Formato proposto per i nuovi giochi.", "Formato para juegos nuevos."},
    {"Ordre des jeux dans la boutique.", "Order of the games in the store.", "Ordine dei giochi nel negozio.", "Orden de los juegos en la tienda."},
    {"Rend les textes secondaires plus lisibles.", "Makes secondary text easier to read.", "Testi secondari più leggibili.", "Textos secundarios más legibles."},
    {"Agrandit les textes de l'interface.", "Makes interface text larger.", "Ingrandisce i testi dell'interfaccia.", "Agranda los textos de la interfaz."},
    {"Général", "General", "Generale", "General"},
    {"Affichage", "Display", "Schermo", "Pantalla"},
    {"Émeraude", "Emerald", "Smeraldo", "Esmeralda"},
    {"Framboise", "Raspberry", "Lampone", "Frambuesa"},
    {"Mandarine", "Tangerine", "Mandarino", "Mandarina"},
    {"Océan", "Ocean", "Oceano", "Océano"},
    {"Couleur du thème", "Theme colour", "Colore del tema", "Color del tema"},
    {"Change la couleur d'accent de l'application.", "Changes the accent colour of the app.", "Cambia il colore principale dell'app.", "Cambia el color principal de la app."},
    {"Animations", "Animations", "Animazioni", "Animaciones"},
    {"Glissements et transitions de l'interface.", "Interface slides and transitions.", "Scorrimenti e transizioni.", "Desplazamientos y transiciones."},
    {"Page de démarrage", "Start page", "Pagina iniziale", "Página inicial"},
    {"Page affichée au lancement de l'application.", "Page shown when the app starts.", "Pagina mostrata all'avvio.", "Página que se muestra al iniciar."},
    {"Veille des écrans", "Screen timeout", "Sospensione schermi", "Apagado de pantalla"},
    {"Éteint les écrans pendant un téléchargement.", "Turns screens off during a download.", "Spegne gli schermi durante i download.", "Apaga las pantallas al descargar."},
    {"Jeux affichés", "Shown games", "Giochi mostrati", "Juegos visibles"},
    {"Jouables : masque les jeux non installables ici.", "Playable: hides games you cannot install here.", "Giocabili: nasconde i giochi non installabili.", "Jugables: oculta los no instalables."},
    {"Jouables", "Playable", "Giocabili", "Jugables"},
    {"Réinitialiser les réglages", "Reset settings", "Ripristina impostazioni", "Restablecer ajustes"},
    {"Remet tout par défaut, sauf la langue.", "Restores defaults, except the language.", "Tutto predefinito, tranne la lingua.", "Todo por defecto, salvo el idioma."},
    {"Réglages réinitialisés", "Settings reset", "Impostazioni ripristinate", "Ajustes restablecidos"},
    {"Remettre les réglages par défaut ?", "Restore default settings?", "Ripristinare le impostazioni?", "¿Restablecer los ajustes?"},
    {"Quitter l'application ?", "Quit the app?", "Uscire dall'app?", "¿Salir de la app?"},
    {"Le téléchargement sera interrompu. Vous pourrez le reprendre.", "The download will stop. You can resume it later.", "Il download si fermerà. Potrai riprenderlo.", "La descarga se detendrá. Podrás reanudarla."},
    {"La sauvegarde de ce jeu CIA peut être effacée. Continuer ?", "This CIA game's save data may be erased. Continue?", "I salvataggi di questo CIA possono andare persi. Continuare?", "Las partidas de este CIA pueden borrarse. ¿Continuar?"},
    {"Captures en pause pendant le téléchargement", "Screenshots paused while downloading", "Schermate in pausa durante il download", "Capturas en pausa durante la descarga"},
    {"Seuls les jeux jouables sont affichés.", "Only playable games are shown.", "Sono mostrati solo i giochi giocabili.", "Solo se muestran los juegos jugables."},
    {"Tout afficher", "Show all", "Mostra tutto", "Mostrar todo"},
    {"+ %u autres", "+ %u more", "+ %u altri", "+ %u más"},
    {"Jeu retiré de la bibliothèque", "Game removed from library", "Gioco rimosso dalla libreria", "Juego quitado de la biblioteca"},
    {"Démarrage en cours...", "Starting...", "Avvio in corso...", "Iniciando..."},
    {"Initialisation...", "Initialising...", "Inizializzazione...", "Inicializando..."},
    {"Ouverture des données...", "Opening data...", "Apertura dati...", "Abriendo datos..."},
    {"Lecture des paramètres...", "Reading settings...", "Lettura impostazioni...", "Leyendo ajustes..."},
    {"Lecture des favoris...", "Reading favorites...", "Lettura preferiti...", "Leyendo favoritos..."},
    {"Lecture de la bibliothèque...", "Reading library...", "Lettura libreria...", "Leyendo biblioteca..."},
    {"Lecture du manifeste Hub...", "Reading Hub manifest...", "Lettura manifest Hub...", "Leyendo manifiesto del Hub..."},
    {"Vérification du catalogue SD...", "Checking SD catalog...", "Controllo catalogo SD...", "Comprobando catálogo SD..."},
    {"Vérification du catalogue intégré...", "Checking built-in catalog...", "Controllo catalogo integrato...", "Comprobando catálogo integrado..."},
    {"Lecture de l'historique...", "Reading history...", "Lettura cronologia...", "Leyendo historial..."},
    {"Calcul du stockage...", "Measuring storage...", "Calcolo spazio...", "Calculando espacio..."},
    {"Vérification des jeux installés...", "Checking installed games...", "Controllo giochi installati...", "Comprobando juegos instalados..."},
    {"Refusé, jeu conservé", "Rejected, game kept", "Rifiutato, gioco conservato", "Rechazado; juego conservado"},
    {"Démarrage refusé", "Install start refused", "Avvio rifiutato", "Inicio rechazado"},
    {"Écriture CIA échouée", "CIA write failed", "Scrittura CIA fallita", "Error al escribir el CIA"},
    {"Écriture CIA invalide", "Invalid CIA write", "Scrittura CIA non valida", "Escritura CIA no válida"},
    {"CIA refusé", "CIA rejected", "CIA rifiutato", "CIA rechazado"},
    {"Désinstallation échouée", "Uninstall failed", "Disinstallazione fallita", "Error al desinstalar"},
    {"Cache", "Cache", "Cache", "Caché"},
    {"%u résultat(s)", "%u result(s)", "%u risultato/i", "%u resultado(s)"},
    {"Rechercher...", "Search...", "Cerca...", "Buscar..."},
    {"Vider", "Clear", "Svuota", "Vaciar"},
    {"espace", "space", "spazio", "espacio"},
    {"Aujourd'hui", "Today", "Oggi", "Hoy"},
    {"Hier", "Yesterday", "Ieri", "Ayer"},
    {"Il y a %ld j", "%ld days ago", "%ld giorni fa", "Hace %ld días"},
    {"Terminé : %u échec(s)", "Done: %u failed", "Finito: %u errore/i", "Hecho: %u error(es)"},
    {"Violet", "Purple", "Viola", "Violeta"},
    {"Rubis", "Ruby", "Rubino", "Rubí"},
    {"Turquoise", "Turquoise", "Turchese", "Turquesa"},
    {"Or", "Gold", "Oro", "Oro"},
    {"Rose", "Pink", "Rosa", "Rosa"},
    {"Ardoise", "Slate", "Ardesia", "Pizarra"},
    {"Noir", "Black", "Nero", "Negro"},
    {"Nuit", "Night", "Notte", "Noche"},
    {"Prune", "Plum", "Prugna", "Ciruela"},
    {"Forêt", "Forest", "Foresta", "Bosque"},
    {"Couleur du fond", "Background", "Colore sfondo", "Color de fondo"},
    {"Change la couleur du fond et des cartes.", "Changes the background and card colours.", "Cambia il colore di sfondo e riquadri.", "Cambia el fondo y las tarjetas."},
};

constexpr std::size_t kTranslationIndexCapacity = 1024;
static_assert(sizeof(kTranslations) / sizeof(kTranslations[0]) < kTranslationIndexCapacity / 2,
              "Agrandir kTranslationIndexCapacity");

struct TranslationIndex {
    u32 hashes[kTranslationIndexCapacity];
    u16 entries[kTranslationIndexCapacity];
};

constexpr u32 translationHash(const char* value) {
    u32 hash = 2166136261u;
    for (const char* c = value; *c; ++c) {
        hash = (hash ^ static_cast<unsigned char>(*c)) * 16777619u;
    }
    return hash;
}

constexpr TranslationIndex makeTranslationIndex() {
    TranslationIndex index{};
    const std::size_t count = sizeof(kTranslations) / sizeof(kTranslations[0]);
    for (std::size_t entry = 0; entry < count; ++entry) {
        const u32 hash = translationHash(kTranslations[entry].fr);
        std::size_t slot = hash & (kTranslationIndexCapacity - 1);
        while (index.entries[slot] != 0) slot = (slot + 1) & (kTranslationIndexCapacity - 1);
        index.hashes[slot] = hash;
        index.entries[slot] = static_cast<u16>(entry + 1);
    }
    return index;
}

constexpr TranslationIndex kTranslationIndex = makeTranslationIndex();

const char* L(const char* fr) {
    if (gLang == 0 || !fr) return fr;
    const u32 hash = translationHash(fr);
    std::size_t slot = hash & (kTranslationIndexCapacity - 1);
    while (kTranslationIndex.entries[slot] != 0) {
        const std::size_t entryIndex = kTranslationIndex.entries[slot] - 1;
        if (kTranslationIndex.hashes[slot] == hash &&
            std::strcmp(kTranslations[entryIndex].fr, fr) == 0) {
            const Translation& t = kTranslations[entryIndex];
            return gLang == 2 ? t.it : gLang == 3 ? t.es : t.en;
        }
        slot = (slot + 1) & (kTranslationIndexCapacity - 1);
    }
    return fr;
}

// Les erreurs CIA portent un code : "Libelle (0x1234ABCD)". On traduit le libelle.
const char* localizedFailure(const char* reason) {
    const char* code = std::strstr(reason, " (0x");
    if (!code) return L(reason);
    char base[96];
    std::snprintf(base, sizeof(base), "%.*s", static_cast<int>(code - reason), reason);
    static char translated[128];
    std::snprintf(translated, sizeof(translated), "%s%s", L(base), code);
    return translated;
}

const char* localizedGenre(const char* genre) {
    return L(genre);
}


// ---------------------------------------------------------------------------
// Texte : dessin, mesure, ellipse et retour a la ligne
// ---------------------------------------------------------------------------

constexpr int kMaxWrapLines = 6;
constexpr std::size_t kWrapLineBytes = 112;
constexpr std::size_t kMaxLineBytes = 100;
constexpr std::size_t kMaxWordBytes = 64;

struct WrappedText {
    char lines[kMaxWrapLines][kWrapLineBytes];
    int count;
};

struct WrapCache {
    u32 key;
    bool valid;
    WrappedText text;
};

// Un cache par emplacement : partagés, ils se vidaient mutuellement à chaque image
// (haut et bas redécoupaient le texte en boucle).
WrapCache gDescriptionWrap{};
WrapCache gTopDescriptionWrap{};
WrapCache gModalWrap{};
WrapCache gNotesWrap{};
WrapCache gHelpWrap{};

// Les petites tailles et les positions fractionnaires rendent le texte flou
// (la police est une texture filtree). On impose une taille minimale lisible
// et on aligne chaque texte sur un pixel entier.
// La police systeme fait 30 px de haut a l'echelle 1.0. Si la hauteur finale n'est
// pas un nombre entier de pixels, chaque glyphe est re-echantillonne (filtre
// lineaire) et devient flou : on arrondit donc a un nombre entier de pixels.
// Taille voulue en pixels (hauteur de ligne utilisee par la mise en page).
int nominalPx(float scale) {
    int px = static_cast<int>(scale * 30.0f + 0.5f);
    if (px < 13) px = 13;
    return gLargeText ? px + 2 : px;
}

// Choisit la police et renvoie l'echelle qui l'affiche pixel pour pixel.
float crisp(float scale) {
    constexpr float kCellHeight[3] = {18.0f, 22.0f, 26.0f};
    const int px = nominalPx(scale);
    const int tier = px <= 13 ? 0 : (px <= 15 ? 1 : 2);
    gHubFont = gFonts[tier];
    return (gHubFont ? kCellHeight[tier] : static_cast<float>(px)) / 30.0f;
}

float lineHeight(float scale) { return static_cast<float>(nominalPx(scale)); }

bool isContinuationByte(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

void drawRect(float x, float y, float width, float height, u32 color) {
    C2D_DrawRectSolid(x, y, kDepth + gDepthOffset, width, height, color);
}

// Rectangle aux coins arrondis.
void fillRound(float x, float y, float width, float height, u32 color, float r = 7.0f) {
    if (r > width / 2.0f) r = width / 2.0f;
    if (r > height / 2.0f) r = height / 2.0f;
    drawRect(x + r, y, width - 2 * r, height, color);
    drawRect(x, y + r, r, height - 2 * r, color);
    drawRect(x + width - r, y + r, r, height - 2 * r, color);
    const float z = kDepth + gDepthOffset;
    C2D_DrawCircleSolid(x + r, y + r, z, r, color);
    C2D_DrawCircleSolid(x + width - r, y + r, z, r, color);
    C2D_DrawCircleSolid(x + r, y + height - r, z, r, color);
    C2D_DrawCircleSolid(x + width - r, y + height - r, z, r, color);
}

void drawPill(float x, float y, float width, float height, u32 color) {
    const float radius = std::min(height, width) / 2.0f;
    fillRound(x, y, width, height, color, radius);
}

// Melange opaque de deux couleurs (t = part de la premiere).
u32 mixColor(u32 front, u32 back, float t) {
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    u32 result = 0xFF000000u;
    for (int shift = 0; shift < 24; shift += 8) {
        const float a = static_cast<float>((front >> shift) & 0xFF);
        const float b = static_cast<float>((back >> shift) & 0xFF);
        result |= static_cast<u32>(b + (a - b) * t + 0.5f) << shift;
    }
    return result;
}

void copyBoundedText(char* output, std::size_t capacity, const char* input) {
    if (!output || capacity == 0) return;
    if (!input) input = "";
    std::size_t length = std::strlen(input);
    if (length >= capacity) length = capacity - 1;
    std::memcpy(output, input, length);
    output[length] = '\0';
}

void drawText(const char* value, float x, float y, float scale, u32 color) {
    if (!value || !value[0]) return;
    const float nominal = lineHeight(scale);
    scale = crisp(scale);
    x = std::floor(x + 0.5f);
    y = std::floor(y + (nominal - scale * 30.0f) / 2.0f + 0.5f);  // recentre la cellule
    C2D_Text text;
    if (gHubFont) C2D_TextFontParse(&text, gHubFont, gTextBuffer, value);
    else C2D_TextParse(&text, gTextBuffer, value);
    C2D_TextOptimize(&text);
    C2D_DrawText(&text, C2D_WithColor, x, y, kDepth - gDepthOffset, scale, scale, color);
}

// Gras simule : meme texte dessine deux fois avec 1 px d'ecart (reste net, pas de flou).
void drawBold(const char* value, float x, float y, float scale, u32 color) {
    if (!value || !value[0]) return;
    const float nominal = lineHeight(scale);
    scale = crisp(scale);
    x = std::floor(x + 0.5f);
    y = std::floor(y + (nominal - scale * 30.0f) / 2.0f + 0.5f);  // recentre la cellule
    C2D_Text text;
    if (gHubFont) C2D_TextFontParse(&text, gHubFont, gTextBuffer, value);
    else C2D_TextParse(&text, gTextBuffer, value);
    C2D_TextOptimize(&text);
    C2D_DrawText(&text, C2D_WithColor, x, y, kDepth - gDepthOffset, scale, scale, color);
    C2D_DrawText(&text, C2D_WithColor, x + 1.0f, y, kDepth - gDepthOffset, scale, scale, color);
}

// Mesurer un texte coute cher (parse + dimensions). fitText et wrapText le font des
// dizaines de fois par image : on memorise les largeurs deja calculees.
struct WidthEntry {
    u32 h1;
    u32 h2;
    float width;
    bool used;
};
constexpr std::size_t kWidthCacheSize = 512;
WidthEntry gWidthCache[kWidthCacheSize]{};

float textWidth(const char* value, float scale) {
    if (!value || !value[0]) return 0.0f;
    scale = crisp(scale);
    u32 h1 = 2166136261u;
    u32 h2 = 5381u;
    for (const char* c = value; *c; ++c) {
        h1 = (h1 ^ static_cast<unsigned char>(*c)) * 16777619u;
        h2 = h2 * 33u + static_cast<unsigned char>(*c);
    }
    const u32 scaleKey = static_cast<u32>(scale * 3000.0f + 0.5f);
    h1 ^= scaleKey * 2654435761u;
    h2 += scaleKey;
    WidthEntry& entry = gWidthCache[h1 % kWidthCacheSize];
    if (entry.used && entry.h1 == h1 && entry.h2 == h2) return entry.width;

    C2D_TextBufClear(gMeasureBuffer);
    C2D_Text text;
    if (gHubFont) C2D_TextFontParse(&text, gHubFont, gMeasureBuffer, value);
    else C2D_TextParse(&text, gMeasureBuffer, value);
    float width = 0.0f;
    float height = 0.0f;
    C2D_TextGetDimensions(&text, scale, scale, &width, &height);
    entry.h1 = h1;
    entry.h2 = h2;
    entry.width = width;
    entry.used = true;
    return width;
}

void drawCentered(const char* value, float centerX, float y, float scale, u32 color) {
    drawText(value, centerX - textWidth(value, scale) / 2.0f, y, scale, color);
}

void drawRight(const char* value, float rightX, float y, float scale, u32 color) {
    drawText(value, rightX - textWidth(value, scale), y, scale, color);
}

// Copie src dans out en coupant avec "..." si le texte depasse maxWidth.
void fitText(const char* src, float maxWidth, float scale, char* out, std::size_t capacity) {
    if (!src) src = "";
    const std::size_t sourceLength = std::strlen(src);
    std::size_t keep = sourceLength < capacity ? sourceLength : capacity - 1;
    if (keep < sourceLength) {
        while (keep > 0 && isContinuationByte(src[keep])) --keep;
    }
    std::memcpy(out, src, keep);
    out[keep] = '\0';
    if (textWidth(out, scale) <= maxWidth) return;

    std::size_t length = keep;
    char trial[200];
    while (length > 0) {
        --length;
        while (length > 0 && isContinuationByte(out[length])) --length;
        out[length] = '\0';
        std::snprintf(trial, sizeof(trial), "%s...", out);
        if (textWidth(trial, scale) <= maxWidth) {
            copyBoundedText(out, capacity, trial);
            return;
        }
    }
    out[0] = '\0';
}

void appendEllipsis(char* line, float maxWidth, float scale) {
    std::size_t length = std::strlen(line);
    while (length > kWrapLineBytes - 6) {
        --length;
        while (length > 0 && isContinuationByte(line[length])) --length;
        line[length] = '\0';
    }
    char trial[kWrapLineBytes + 8];
    for (;;) {
        std::snprintf(trial, sizeof(trial), "%s...", line);
        if (length == 0 || textWidth(trial, scale) <= maxWidth) {
            std::memcpy(line, trial, std::strlen(trial) + 1);
            return;
        }
        --length;
        while (length > 0 && isContinuationByte(line[length])) --length;
        line[length] = '\0';
    }
}

bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

// Retour a la ligne reel : on mesure chaque ligne candidate, ce qui garantit que
// le texte ne deborde jamais de son cadre. La derniere ligne est terminee par "..."
// si le texte est trop long.
void wrapText(const char* text, float maxWidth, float scale, int maxLines, WrappedText* out) {
    out->count = 0;
    if (!text || !text[0]) return;
    if (maxLines > kMaxWrapLines) maxLines = kMaxWrapLines;

    char current[kWrapLineBytes];
    char word[kWrapLineBytes];
    char candidate[kWrapLineBytes];
    current[0] = '\0';
    bool truncated = false;
    const char* cursor = text;

    while (*cursor) {
        while (*cursor && isSpace(*cursor)) ++cursor;
        if (!*cursor) break;
        std::size_t wordLength = 0;
        while (cursor[wordLength] && !isSpace(cursor[wordLength])) ++wordLength;
        std::size_t take = wordLength < kMaxWordBytes ? wordLength : kMaxWordBytes;
        if (take < wordLength) {
            while (take > 0 && isContinuationByte(cursor[take])) --take;
        }
        std::memcpy(word, cursor, take);
        word[take] = '\0';
        cursor += wordLength;

        const std::size_t currentLength = std::strlen(current);
        const std::size_t wordBytes = std::strlen(word);
        const bool candidateFitsBuffer = currentLength + (currentLength ? 1 : 0) + wordBytes < sizeof(candidate);
        if (candidateFitsBuffer && currentLength) {
            std::memcpy(candidate, current, currentLength);
            candidate[currentLength] = ' ';
            std::memcpy(candidate + currentLength + 1, word, wordBytes + 1);
        } else if (candidateFitsBuffer) {
            std::memcpy(candidate, word, wordBytes + 1);
        } else {
            candidate[0] = '\0';
        }

        if (candidateFitsBuffer && std::strlen(candidate) < kMaxLineBytes && textWidth(candidate, scale) <= maxWidth) {
            std::snprintf(current, sizeof(current), "%s", candidate);
            continue;
        }
        if (current[0]) {
            if (out->count >= maxLines) {
                truncated = true;
                break;
            }
            std::snprintf(out->lines[out->count++], kWrapLineBytes, "%s", current);
            fitText(word, maxWidth, scale, current, sizeof(current));
        } else {
            fitText(word, maxWidth, scale, current, sizeof(current));
        }
    }

    if (!truncated && current[0]) {
        if (out->count >= maxLines) truncated = true;
        else std::snprintf(out->lines[out->count++], kWrapLineBytes, "%s", current);
    }
    if (truncated && out->count > 0) appendEllipsis(out->lines[out->count - 1], maxWidth, scale);
}

u32 hashText(const char* value, u32 seed) {
    u32 hash = 2166136261u ^ seed;
    while (*value) {
        hash ^= static_cast<unsigned char>(*value++);
        hash *= 16777619u;
    }
    return hash;
}

const WrappedText& cachedWrap(WrapCache& cache, const char* text, float maxWidth, float scale, int maxLines) {
    const u32 seed = static_cast<u32>(maxWidth * 4.0f) * 31u + static_cast<u32>(scale * 1000.0f) +
                     static_cast<u32>(maxLines) * 7919u;
    const u32 key = hashText(text ? text : "", seed);
    if (!cache.valid || cache.key != key) {
        wrapText(text, maxWidth, scale, maxLines, &cache.text);
        cache.key = key;
        cache.valid = true;
    }
    return cache.text;
}

void drawWrapped(const WrappedText& wrapped, float x, float y, float step, float scale, u32 color) {
    for (int i = 0; i < wrapped.count; ++i) drawText(wrapped.lines[i], x, y + static_cast<float>(i) * step, scale, color);
}

// ---------------------------------------------------------------------------
// Formats et libelles
// ---------------------------------------------------------------------------

void formatSize(u64 bytes, char* out, std::size_t capacity) {
    constexpr u64 kKi = 1024;
    constexpr u64 kMi = kKi * 1024;
    constexpr u64 kGi = kMi * 1024;
    const bool french = gLang == 0;
    const char separator = gLang == 1 ? '.' : ',';
    if (bytes >= kMi) {
        const bool giga = bytes >= kGi;
        const u64 tenths = bytes * 10 / (giga ? kGi : kMi);
        std::snprintf(out, capacity, "%u%c%u %s", static_cast<unsigned>(tenths / 10), separator,
                      static_cast<unsigned>(tenths % 10),
                      giga ? (french ? "Go" : "GB") : (french ? "Mo" : "MB"));
    } else if (bytes >= kKi) {
        std::snprintf(out, capacity, "%u %s", static_cast<unsigned>(bytes / kKi), french ? "Ko" : "KB");
    } else {
        std::snprintf(out, capacity, "%u %s", static_cast<unsigned>(bytes), french ? "o" : "B");
    }
}

void formatDuration(u64 seconds, char* out, std::size_t capacity) {
    const u64 hours = seconds / 3600;
    const u64 minutes = (seconds / 60) % 60;
    const u64 remainingSeconds = seconds % 60;
    if (hours > 0) {
        std::snprintf(out, capacity, "%u:%02u:%02u", static_cast<unsigned>(hours),
                      static_cast<unsigned>(minutes), static_cast<unsigned>(remainingSeconds));
    } else {
        std::snprintf(out, capacity, "%u:%02u", static_cast<unsigned>(minutes),
                      static_cast<unsigned>(remainingSeconds));
    }
}

const char* statusText(GameStatus status) {
    switch (status) {
        case GameStatus::Available: return L("Disponible");
        case GameStatus::Unavailable: return L("Indisponible");
        case GameStatus::ComingSoon: return L("Bientôt");
        case GameStatus::Development: return L("En dev.");
        case GameStatus::Discontinued: return L("Arrêté");
        case GameStatus::Finished: return L("Terminé");
    }
    return L("Inconnu");
}

u32 statusColor(GameStatus status) {
    switch (status) {
        case GameStatus::Available: return kOk;
        case GameStatus::ComingSoon: return kWarn;
        case GameStatus::Development: return kInfo;
        case GameStatus::Unavailable: return kBad;
        case GameStatus::Discontinued: return kFaint;
        case GameStatus::Finished: return kOk;
    }
    return kFaint;
}

const char* compatibilityText(const char* value) {
    if (std::strcmp(value, "supported") == 0) return L("Compatible");
    if (std::strcmp(value, "unsupported") == 0) return L("Non compatible");
    return L("Non vérifié");
}

u32 compatibilityColor(const char* value) {
    if (std::strcmp(value, "supported") == 0) return kOk;
    if (std::strcmp(value, "unsupported") == 0) return kBad;
    return kFaint;
}

u32 tileColor(const char* id) { return kTilePalette[hashText(id, 7) % 6]; }

void tileInitial(const char* name, char* out) {
    out[0] = '\0';
    if (!name || !name[0]) {
        std::snprintf(out, 8, "?");
        return;
    }
    std::size_t length = 1;
    while (length < 4 && isContinuationByte(name[length])) ++length;
    std::memcpy(out, name, length);
    out[length] = '\0';
    if (length == 1 && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
}

// ---------------------------------------------------------------------------
// Fichiers
// ---------------------------------------------------------------------------

char* readSmallFile(const char* path, long maxBytes, std::size_t* outLength) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return nullptr;
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return nullptr;
    }
    const long length = std::ftell(file);
    if (length <= 0 || length > maxBytes || std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        return nullptr;
    }
    char* contents = static_cast<char*>(std::malloc(static_cast<std::size_t>(length) + 1));
    if (!contents) {
        std::fclose(file);
        return nullptr;
    }
    const std::size_t read = std::fread(contents, 1, static_cast<std::size_t>(length), file);
    std::fclose(file);
    if (read != static_cast<std::size_t>(length)) {
        std::free(contents);
        return nullptr;
    }
    contents[read] = '\0';
    *outLength = read;
    return contents;
}

// Pourquoi le catalogue integre n'a pas pu etre charge (affiche a l'ecran et dans hub.log).
char gCatalogDiagnostic[96] = "";

bool loadEmbeddedCatalog(GameCatalog* output) {
    if (!output) return false;
    if (gRomfsReady) {
        std::size_t length = 0;
        std::size_t signatureLength = 0;
        char* contents = readSmallFile("romfs:/catalog.json", 1024 * 1024, &length);
        char* signature = readSmallFile("romfs:/catalog.json.sig", 256, &signatureLength);
        if (contents && signature &&
            verifyManifestSignature(reinterpret_cast<const unsigned char*>(contents), length,
                                    reinterpret_cast<const unsigned char*>(signature), signatureLength) &&
            parseCatalogJson(contents, length, output)) {
            std::free(contents);
            std::free(signature);
            return true;
        }
        const char* reason = !contents ? "romfs: catalog.json illisible" :
                             !signature ? "romfs: signature illisible" :
                             !verifyManifestSignature(reinterpret_cast<const unsigned char*>(contents), length,
                                 reinterpret_cast<const unsigned char*>(signature), signatureLength)
                                 ? "romfs: signature refusee" : "romfs: JSON refuse";
        std::snprintf(gCatalogDiagnostic, sizeof(gCatalogDiagnostic), "%s", reason);
        logHubEvent(reason);
        std::free(contents);
        std::free(signature);
    } else {
        std::snprintf(gCatalogDiagnostic, sizeof(gCatalogDiagnostic), "romfs non monte");
        logHubEvent(gCatalogDiagnostic);
    }
    if (!verifyManifestSignature(reinterpret_cast<const unsigned char*>(kEmbeddedCatalogJson),
                                 kEmbeddedCatalogJsonLength,
                                 reinterpret_cast<const unsigned char*>(kEmbeddedCatalogSignature),
                                 kEmbeddedCatalogSignatureLength)) {
        logHubEvent("catalogue de secours: signature refusee");
        return false;
    }
    if (!parseCatalogJson(kEmbeddedCatalogJson, kEmbeddedCatalogJsonLength, output)) {
        logHubEvent("catalogue de secours: JSON refuse");
        return false;
    }
    return true;
}

bool loadEmbeddedHubManifest() {
    if (gRomfsReady) {
        std::size_t length = 0;
        std::size_t signatureLength = 0;
        char* contents = readSmallFile("romfs:/hub.json", 16 * 1024, &length);
        char* signature = readSmallFile("romfs:/hub.json.sig", 256, &signatureLength);
        if (contents && signature &&
            verifyManifestSignature(reinterpret_cast<const unsigned char*>(contents), length,
                                    reinterpret_cast<const unsigned char*>(signature), signatureLength) &&
            parseHubManifestJson(contents, length, &gHubManifest)) {
            std::free(contents);
            std::free(signature);
            return true;
        }
        std::free(contents);
        std::free(signature);
    }
    return verifyManifestSignature(reinterpret_cast<const unsigned char*>(kEmbeddedHubJson),
                                   kEmbeddedHubJsonLength,
                                   reinterpret_cast<const unsigned char*>(kEmbeddedHubSignature),
                                   kEmbeddedHubSignatureLength) &&
           parseHubManifestJson(kEmbeddedHubJson, kEmbeddedHubJsonLength, &gHubManifest);
}

bool loadInstalledGames() {
    return loadInstalledGamesFromSd(&gInstalledGames);
}

void syncInstalledCiaGames() {
    // Le thread d'installation lit et ecrit installed.json : ne pas y toucher en meme temps.
    if (getGamePackageState() != GamePackageState::Idle) return;
    if (!gCatalogLoaded || R_FAILED(amInit())) return;

    u32 titleCount = 0;
    if (R_FAILED(AM_GetTitleCount(MEDIATYPE_SD, &titleCount)) ||
        static_cast<std::size_t>(titleCount) > static_cast<std::size_t>(-1) / sizeof(u64)) {
        amExit();
        return;
    }
    u64* titleIds = titleCount ? static_cast<u64*>(std::malloc(sizeof(u64) * titleCount)) : nullptr;
    if (titleCount && !titleIds) {
        amExit();
        return;
    }
    u32 titlesRead = 0;
    if (titleCount && (R_FAILED(AM_GetTitleList(&titlesRead, MEDIATYPE_SD, titleCount, titleIds)) ||
                       titlesRead != titleCount)) {
        std::free(titleIds);
        amExit();
        return;
    }
    auto titleIsInstalled = [titleIds, titlesRead](u64 titleId) {
        for (u32 i = 0; i < titlesRead; ++i) {
            if (titleIds[i] == titleId) return true;
        }
        return false;
    };

    InstalledGameList installed{};
    const bool registryLoaded = loadInstalledGamesFromSd(&installed);
    struct stat registryInfo{};
    struct stat registryBackupInfo{};
    const bool registryExists =
        stat("sdmc:/3ds/FlashGamesHub/installed.json", &registryInfo) == 0 ||
        stat("sdmc:/3ds/FlashGamesHub/installed.json.bak", &registryBackupInfo) == 0;
    if (registryExists && !registryLoaded) {
        std::free(titleIds);
        amExit();
        return;
    }

    bool registryChanged = false;
    for (std::size_t i = installed.count; i > 0; --i) {
        const InstalledGame& entry = installed.games[i - 1];
        if (std::strcmp(entry.format, "cia") != 0 || !entry.titleId) continue;
        if (!titleIsInstalled(entry.titleId)) {
            if (unregisterInstalledGame(&installed, entry.id)) registryChanged = true;
        }
    }

    for (std::size_t i = 0; i < gCatalog.count; ++i) {
        const CatalogGame& game = gCatalog.games[i];
        if (!game.ciaTitleId || !game.version[0]) continue;
        if (!titleIsInstalled(game.ciaTitleId)) continue;

        bool alreadyRegistered = false;
        for (std::size_t j = 0; j < installed.count; ++j) {
            if (std::strcmp(installed.games[j].id, game.id) == 0) {
                alreadyRegistered = true;
                break;
            }
        }
        if (!alreadyRegistered &&
            registerInstalledGame(&installed, game.id, "0.0.0", game.ciaSizeBytes, "cia", game.ciaTitleId)) {
            registryChanged = true;
        }
    }

    std::free(titleIds);
    amExit();
    gInstalledGames = installed;
    gInstalledGamesLoaded = registryLoaded || registryChanged;
}

bool isValidGameId(const char* id) {
    if (!id || !*id || std::strlen(id) >= sizeof(gFavoriteIds[0])) return false;
    for (const char* c = id; *c; ++c) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) return false;
    }
    return true;
}

bool isFavorite(const char* id) {
    for (std::size_t i = 0; i < gFavoriteCount; ++i) {
        if (std::strcmp(gFavoriteIds[i], id) == 0) return true;
    }
    return false;
}

FILE* openSavedPreference(const char* path, const char* backupPath) {
    FILE* file = std::fopen(path, "rb");
    return file ? file : std::fopen(backupPath, "rb");
}

bool replaceSavedPreference(const char* tempPath, const char* path, const char* backupPath) {
    struct stat targetInfo{};
    const bool hadPrevious = stat(path, &targetInfo) == 0;
    if (hadPrevious) {
        if (std::remove(backupPath) != 0) {
            struct stat backupInfo{};
            if (stat(backupPath, &backupInfo) == 0) return false;
        }
        if (std::rename(path, backupPath) != 0) return false;
    }
    if (std::rename(tempPath, path) != 0) {
        if (hadPrevious) std::rename(backupPath, path);
        return false;
    }
    std::remove(backupPath);
    return true;
}

void loadFavorites() {
    FILE* file = openSavedPreference(kFavoritesPath, kFavoritesBackupPath);
    if (!file) return;
    char line[80];
    while (gFavoriteCount < kMaxFavorites && std::fgets(line, sizeof(line), file)) {
        std::size_t length = std::strlen(line);
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = '\0';
        if (!isValidGameId(line) || isFavorite(line)) continue;
        copyBoundedText(gFavoriteIds[gFavoriteCount], sizeof(gFavoriteIds[gFavoriteCount]), line);
        ++gFavoriteCount;
    }
    std::fclose(file);
}

bool saveFavorites() {
    mkdir("sdmc:/3ds", 0777);
    mkdir(kDataDirectory, 0777);
    FILE* file = std::fopen(kFavoritesTempPath, "wb");
    if (!file) return false;
    bool ok = true;
    for (std::size_t i = 0; i < gFavoriteCount; ++i) {
        if (std::fprintf(file, "%s\n", gFavoriteIds[i]) < 0) ok = false;
    }
    if (std::fclose(file) != 0) ok = false;
    if (ok) ok = replaceSavedPreference(
        kFavoritesTempPath, kFavoritesPath, kFavoritesBackupPath);
    if (!ok) std::remove(kFavoritesTempPath);
    return ok;
}

void loadSeenGameIds() {
    FILE* file = openSavedPreference(kSeenGamesPath, kSeenGamesBackupPath);
    if (!file) return;
    char line[80];
    while (gSeenGameCount < GameCatalog::kMaxGames && std::fgets(line, sizeof(line), file)) {
        std::size_t length = std::strlen(line);
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = '\0';
        if (!isValidGameId(line)) continue;
        bool duplicate = false;
        for (std::size_t i = 0; i < gSeenGameCount; ++i) {
            if (std::strcmp(gSeenGameIds[i], line) == 0) duplicate = true;
        }
        if (!duplicate) copyBoundedText(gSeenGameIds[gSeenGameCount++], sizeof(gSeenGameIds[0]), line);
    }
    std::fclose(file);
    gSeenGameListLoaded = true;
}

bool isNewGame(const char* id) {
    if (!id || !id[0] || !gSeenGameListLoaded) return false;
    for (std::size_t i = 0; i < gSeenGameCount; ++i) {
        if (std::strcmp(gSeenGameIds[i], id) == 0) return false;
    }
    return true;
}

bool saveSeenGameIds() {
    if (!gCatalogLoaded) return true;
    static bool saved = false;
    static u64 savedVersion = 0;
    const u64 version = static_cast<u64>(gCatalog.catalogVersion);
    if (saved && version == savedVersion) return true;
    bool unchanged = gSeenGameListLoaded && gSeenGameCount == gCatalog.count;
    for (std::size_t i = 0; unchanged && i < gCatalog.count; ++i) unchanged = !isNewGame(gCatalog.games[i].id);
    if (unchanged) return true;
    mkdir("sdmc:/3ds", 0777);
    mkdir(kDataDirectory, 0777);
    FILE* file = std::fopen(kSeenGamesTempPath, "wb");
    if (!file) return false;
    bool ok = true;
    for (std::size_t i = 0; i < gCatalog.count; ++i) {
        if (std::fprintf(file, "%s\n", gCatalog.games[i].id) < 0) ok = false;
    }
    if (std::fclose(file) != 0) ok = false;
    if (ok) ok = replaceSavedPreference(kSeenGamesTempPath, kSeenGamesPath, kSeenGamesBackupPath);
    if (!ok) {
        std::remove(kSeenGamesTempPath);
        return false;
    }
    gSeenGameCount = gCatalog.count;
    for (std::size_t i = 0; i < gCatalog.count; ++i) {
        copyBoundedText(gSeenGameIds[i], sizeof(gSeenGameIds[i]), gCatalog.games[i].id);
    }
    gSeenGameListLoaded = true;
    const bool written = true;
    if (written) { saved = true; savedVersion = version; }
    return written;
}

u64 installedGamesBytes();
u64 cachedDataBytes();

void readStorageStats() {
    gCachedInstalledBytes = installedGamesBytes();
    gCachedCatalogDataBytes = cachedDataBytes();
    FS_ArchiveResource resource{};
    if (R_FAILED(FSUSER_GetSdmcArchiveResource(&resource)) || resource.clusterSize == 0) {
        gStorageAvailable = false;
        return;
    }
    gStorageTotalBytes = static_cast<u64>(resource.clusterSize) * resource.totalClusters;
    gStorageFreeBytes = static_cast<u64>(resource.clusterSize) * resource.freeClusters;
    gStorageAvailable = true;
}

void refreshStorageIfChanged() {
    static u64 lastSignature = ~0ULL;
    u64 signature = gInstalledGames.count;
    for (std::size_t n = 0; n < gInstalledGames.count; ++n)
        signature = signature * 31 + gInstalledGames.games[n].sizeBytes;
    if (signature == lastSignature && gStorageAvailable) return;
    lastSignature = signature;
    readStorageStats();
}

void showToast(const char* message) {
    std::snprintf(gToast, sizeof(gToast), "%s", message);
    gToastFrames = 150;
}

// ---------------------------------------------------------------------------
// Catalogue : filtres, selection, favoris
// ---------------------------------------------------------------------------

void loadSettings() {
    loadHubSettings(&gSettings);
    kMuted = gHighContrast ? kText : kMutedDefault;
    kFaint = gHighContrast ? kText : kFaintDefault;
}

bool saveSettings() {
    return saveHubSettings(gSettings);
}

void applyAppearance() {
    const Theme& theme = kThemes[gPrefs.theme];
    kAccent = theme.accent;
    kAccentText = theme.text;
    kAccentDim = theme.dim;
    const Background& back = kBackgrounds[gPrefs.background];
    kBg = back.bg;
    kBgTop = back.top;
    kBgBottom = back.bottom;
    kBar = back.bar;
    kSurface = back.surface;
    kSurface2 = back.surface2;
    kBorder = back.border;
    kMuted = gHighContrast ? kText : kMutedDefault;
    kFaint = gHighContrast ? kText : kFaintDefault;
}

void loadUiPrefs() {
    FILE* file = openSavedPreference(kUiPrefsPath, kUiPrefsBackupPath);
    if (!file) return;
    char line[64];
    while (std::fgets(line, sizeof(line), file)) {
        int value = 0;
        if (std::sscanf(line, "theme=%d", &value) == 1) {
            if (value >= 0 && value < kThemeCount) gPrefs.theme = value;
        } else if (std::sscanf(line, "animations=%d", &value) == 1) {
            gPrefs.animations = value != 0;
        } else if (std::sscanf(line, "playable_only=%d", &value) == 1) {
            gPrefs.playableOnly = value != 0;
        } else if (std::sscanf(line, "start_library=%d", &value) == 1) {
            gPrefs.startOnLibrary = value != 0;
        } else if (std::sscanf(line, "background=%d", &value) == 1) {
            if (value >= 0 && value < kBackgroundCount) gPrefs.background = value;
        } else if (std::sscanf(line, "screen_saver=%d", &value) == 1) {
            if (value >= 0 && value < kScreenSaverCount) gPrefs.screenSaver = value;
        }
    }
    std::fclose(file);
}

bool saveUiPrefs() {
    mkdir("sdmc:/3ds", 0777);
    mkdir(kDataDirectory, 0777);
    FILE* file = std::fopen(kUiPrefsTempPath, "wb");
    if (!file) return false;
    bool ok = std::fprintf(file, "theme=%d\nanimations=%d\nplayable_only=%d\nstart_library=%d\nscreen_saver=%d\nbackground=%d\n",
                           gPrefs.theme, gPrefs.animations ? 1 : 0, gPrefs.playableOnly ? 1 : 0,
                           gPrefs.startOnLibrary ? 1 : 0, gPrefs.screenSaver, gPrefs.background) >= 0;
    if (std::fclose(file) != 0) ok = false;
    if (ok) ok = replaceSavedPreference(kUiPrefsTempPath, kUiPrefsPath, kUiPrefsBackupPath);
    if (!ok) std::remove(kUiPrefsTempPath);
    return ok;
}

void setLanguage(int language) {
    if (gLang == language) return;
    gLang = language;
    showToast(saveSettings() ? L("Langue enregistrée") : L("Échec de l'écriture sur la carte SD"));
}

void rebuildGenres() {
    gGenreCount = 0;
    if (!gCatalogLoaded) return;
    for (std::size_t i = 0; i < gCatalog.count && gGenreCount < kMaxGenres; ++i) {
        const char* genre = gCatalog.games[i].genre;
        if (!genre[0]) continue;
        bool found = false;
        for (std::size_t g = 0; g < gGenreCount; ++g) {
            if (std::strcmp(gGenres[g], genre) == 0) found = true;
        }
        if (!found) {
            std::snprintf(gGenres[gGenreCount], sizeof(gGenres[0]), "%s", genre);
            ++gGenreCount;
        }
    }
}

// Minuscule sans accent (UTF-8, lettres latines) ; avance le pointeur.
char foldNext(const char*& p) {
    const unsigned char c = static_cast<unsigned char>(*p++);
    if (c >= 'A' && c <= 'Z') return static_cast<char>(c + 32);
    if (c != 0xC3 || !*p) return static_cast<char>(c);
    const unsigned char d = static_cast<unsigned char>(*p++) | 0x20;
    if (d >= 0xA0 && d <= 0xA5) return 'a';
    if (d == 0xA7) return 'c';
    if (d >= 0xA8 && d <= 0xAB) return 'e';
    if (d >= 0xAC && d <= 0xAF) return 'i';
    if (d >= 0xB2 && d <= 0xB6) return 'o';
    if (d >= 0xB9 && d <= 0xBC) return 'u';
    return static_cast<char>(d);
}

bool containsText(const char* text, const char* query) {
    if (!query || !query[0]) return true;
    if (!text) return false;
    for (const char* start = text; *start; ++start) {
        const char* a = start;
        const char* b = query;
        while (*a && *b) {
            if (foldNext(a) != foldNext(b)) break;
            if (!*b) return true;
        }
    }
    return false;
}

bool supportsCurrentModel(const CatalogGame& game);
bool hasPackageFormat(const CatalogGame* game, const char* format);

// Installable sur cette console.
bool isPlayable(const CatalogGame& game) {
    return (game.status == GameStatus::Available || game.status == GameStatus::Development) &&
           supportsCurrentModel(game) && (hasPackageFormat(&game, "3dsx") || hasPackageFormat(&game, "cia"));
}

bool matchesFilters(const CatalogGame& game) {
    if (gPrefs.playableOnly && gConsoleModelKnown && !isPlayable(game)) return false;
    if (gFavoritesOnly && !isFavorite(game.id)) return false;
    if (gGenreFilterIndex > 0 && std::strcmp(game.genre, gGenres[gGenreFilterIndex - 1]) != 0) return false;
    // Chaque mot doit apparaitre dans au moins un champ.
    const char* cursor = gSearchQuery;
    while (*cursor) {
        while (*cursor == ' ') ++cursor;
        char word[sizeof(gSearchQuery)];
        std::size_t n = 0;
        while (*cursor && *cursor != ' ' && n + 1 < sizeof(word)) word[n++] = *cursor++;
        word[n] = '\0';
        if (n && !(containsText(game.name, word) || containsText(game.description, word) ||
                   containsText(game.genre, word) || containsText(localizedGenre(game.genre), word) ||
                   containsText(game.developer, word))) return false;
    }
    return true;
}

void clampScroll(std::size_t selection, std::size_t count, std::size_t rows, std::size_t* scroll) {
    if (count <= rows) {
        *scroll = 0;
        return;
    }
    if (selection < *scroll) *scroll = selection;
    else if (selection >= *scroll + rows) *scroll = selection + 1 - rows;
    if (*scroll > count - rows) *scroll = count - rows;
}

// "The World's Hardest Game 1", "... 2" : meme serie une fois le numero final retire.
void seriesKey(const CatalogGame& game, char* out, std::size_t capacity) {
    if (game.seriesName[0]) {
        std::snprintf(out, capacity, "%s", game.seriesName);
        return;
    }
    const char* name = game.name;
    std::snprintf(out, capacity, "%s", name ? name : "");
    std::size_t length = std::strlen(out);
    while (length && out[length - 1] == ' ') out[--length] = '\0';
    std::size_t digits = length;
    while (digits > 0 && out[digits - 1] >= '0' && out[digits - 1] <= '9') --digits;
    if (digits < length && digits > 0 && out[digits - 1] == ' ' && length - digits <= 2) {
        length = digits;
        while (length && out[length - 1] == ' ') out[--length] = '\0';
    }
}

bool sameSeries(const CatalogGame& a, const CatalogGame& b) {
    if (a.seriesId[0] && b.seriesId[0]) return std::strcmp(a.seriesId, b.seriesId) == 0;
    if (a.seriesId[0] || b.seriesId[0]) return false;
    char left[64];
    char right[64];
    seriesKey(a, left, sizeof(left));
    seriesKey(b, right, sizeof(right));
    return std::strcmp(left, right) == 0;
}

std::size_t descriptionLength(const CatalogGame& game) {
    return std::strlen(game.description) + std::strlen(game.descriptionEn);
}

std::size_t collectUniqueCatalogIndices(std::size_t* out, std::size_t capacity) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < gCatalog.count; ++i) {
        const CatalogGame& game = gCatalog.games[i];
        if (!matchesFilters(game)) continue;
        std::size_t duplicate = count;
        for (std::size_t j = 0; j < count; ++j) {
            const CatalogGame& existing = gCatalog.games[out[j]];
            if (!catalogGamesShareRelease(existing, game)) continue;
            duplicate = j;
            if (descriptionLength(game) > descriptionLength(existing)) out[j] = i;
            break;
        }
        if (duplicate == count && count < capacity) out[count++] = i;
    }
    return count;
}

std::size_t statusSortOrder(GameStatus status) {
    switch (status) {
        case GameStatus::Available:
        case GameStatus::Finished: return 0;
        case GameStatus::Development: return 1;
        case GameStatus::ComingSoon: return 2;
        case GameStatus::Unavailable: return 3;
        case GameStatus::Discontinued: return 4;
    }
    return 5;
}

// Comparaison sans tenir compte de la casse ni des accents.
int compareNames(const char* left, const char* right) {
    while (*left && *right) {
        const unsigned char a = static_cast<unsigned char>(foldNext(left));
        const unsigned char b = static_cast<unsigned char>(foldNext(right));
        if (a != b) return a < b ? -1 : 1;
    }
    return *left ? 1 : (*right ? -1 : 0);
}

void sortCatalogIndicesByStatus(std::size_t* indices, std::size_t count) {
    for (std::size_t i = 1; i < count; ++i) {
        const std::size_t current = indices[i];
        std::size_t position = i;
        while (position > 0) {
            const CatalogGame& left = gCatalog.games[current];
            const CatalogGame& right = gCatalog.games[indices[position - 1]];
            bool before = false;
            if (gStoreSortMode == 1) before = compareNames(left.name, right.name) < 0;
            else if (gStoreSortMode == 2) before = left.sizeBytes > right.sizeBytes;
            else if (gStoreSortMode == 3) {
                if (left.addedAt != right.addedAt) before = left.addedAt > right.addedAt;
                else before = current > indices[position - 1];
            }
            else before = statusSortOrder(left.status) < statusSortOrder(right.status);
            if (!before) break;
            indices[position] = indices[position - 1];
            --position;
        }
        indices[position] = current;
    }
}

void closeStoreDetail();

// Recalcule la liste filtree (une fois par changement, pas a chaque image) en
// conservant autant que possible le jeu selectionne.
void rebuildFilter() {
    if (gStoreDetailOpen) closeStoreDetail();
    else gStoreDetailGameIndex = GameCatalog::kMaxGames;
    if (gGenreFilterIndex > gGenreCount) gGenreFilterIndex = 0;
    char previousId[64]{};
    const std::size_t previousSelection = gStoreSel;
    if (gStoreSel < gFilteredCount && gFiltered[gStoreSel] < gCatalog.count) {
        std::snprintf(previousId, sizeof(previousId), "%s", gCatalog.games[gFiltered[gStoreSel]].id);
    }
    ++gFilterGeneration;
    gFilteredCount = 0;
    if (gCatalogLoaded) {
        std::size_t orderedIndices[GameCatalog::kMaxGames]{};
        const std::size_t orderedCount = collectUniqueCatalogIndices(
            orderedIndices, GameCatalog::kMaxGames);
        sortCatalogIndicesByStatus(orderedIndices, orderedCount);
        for (std::size_t item = 0; item < orderedCount; ++item) {
            const std::size_t i = orderedIndices[item];
            const CatalogGame& game = gCatalog.games[i];
            bool merged = false;
            for (std::size_t f = 0; f < gFilteredCount; ++f) {
                const CatalogGame& first = gCatalog.games[gFiltered[f]];
                if (sameSeries(first, game)) {
                    ++gGroupCount[f];
                    if (first.status != game.status) gGroupMixed[f] = true;
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                gFiltered[gFilteredCount] = i;
                gGroupCount[gFilteredCount] = 1;
                gGroupMixed[gFilteredCount] = false;
                ++gFilteredCount;
            }
        }
    }
    bool found = false;
    if (previousId[0]) {
        for (std::size_t i = 0; i < gFilteredCount; ++i) {
            if (std::strcmp(gCatalog.games[gFiltered[i]].id, previousId) == 0) {
                gStoreSel = i;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        if (gFilteredCount == 0) gStoreSel = 0;
        else gStoreSel = previousSelection < gFilteredCount ? previousSelection : gFilteredCount - 1;
    }
    clampScroll(gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
}

// Indices (dans le catalogue) des jeux de la ligne `position` de la liste.
std::size_t computeGroupMembers(std::size_t position, std::size_t* out, std::size_t capacity) {
    if (position >= gFilteredCount) return 0;
    const CatalogGame& selected = gCatalog.games[gFiltered[position]];
    std::size_t count = 0;
    for (std::size_t i = 0; i < gCatalog.count && count < capacity; ++i) {
        const CatalogGame& game = gCatalog.games[i];
        if (!matchesFilters(game) || !sameSeries(selected, game)) continue;
        bool duplicate = false;
        for (std::size_t j = 0; j < count; ++j) {
            const CatalogGame& existing = gCatalog.games[out[j]];
            if (!catalogGamesShareRelease(existing, game)) continue;
            duplicate = true;
            if (descriptionLength(game) > descriptionLength(existing)) out[j] = i;
            break;
        }
        if (!duplicate) out[count++] = i;
    }
    sortCatalogIndicesByStatus(out, count);
    // Dans une serie, l'ordre des episodes passe avant le tri de la boutique.
    std::stable_sort(out, out + count, [](std::size_t a, std::size_t b) {
        const unsigned left = gCatalog.games[a].episode ? gCatalog.games[a].episode : 0xFFFFu;
        const unsigned right = gCatalog.games[b].episode ? gCatalog.games[b].episode : 0xFFFFu;
        return left < right;
    });
    return count;
}

// Appelee plusieurs fois par image : on memorise au lieu de reparcourir le catalogue.
std::size_t groupMembers(std::size_t position, std::size_t* out, std::size_t capacity) {
    struct Entry {
        unsigned generation;
        std::size_t position, count;
        std::size_t members[kMaxGroup];
    };
    static Entry cache[8]{};
    Entry& entry = cache[position % 8];
    if (entry.generation != gFilterGeneration || entry.position != position) {
        entry.count = computeGroupMembers(position, entry.members, kMaxGroup);
        entry.position = position;
        entry.generation = gFilterGeneration;
    }
    const std::size_t count = std::min(entry.count, capacity);
    std::copy(entry.members, entry.members + count, out);
    return count;
}

// Premier episode affiche sur les boutons de la fiche : suit la selection.
std::size_t episodeWindowStart(const std::size_t* members, std::size_t count) {
    if (count <= kEpisodeSlots) return 0;
    std::size_t selected = 0;
    while (selected < count && members[selected] != gStoreDetailGameIndex) ++selected;
    const std::size_t start = selected < count && selected > 2 ? selected - 2 : 0;
    return start > count - kEpisodeSlots ? count - kEpisodeSlots : start;
}

const CatalogGame* selectedStoreGame() {
    if (gStoreSel >= gFilteredCount) return nullptr;
    return &gCatalog.games[gFiltered[gStoreSel]];
}

const CatalogGame* activeStoreGame() {
    if (gStoreDetailOpen && gStoreDetailGameIndex < gCatalog.count) return &gCatalog.games[gStoreDetailGameIndex];
    return selectedStoreGame();
}

void requestStoreScreenshot();

bool openSelectedStoreDetail() {
    if (!gCatalogLoaded || gStoreSel >= gFilteredCount) return false;
    std::size_t members[kMaxGroup]{};
    const std::size_t count = groupMembers(gStoreSel, members, kMaxGroup);
    if (count == 0) return false;
    gStoreDetailGameIndex = members[0];
    gStoreCiaFormat = gDefaultCiaFormat;
    gStoreDetailOpen = true;
    gDetailAnim = 0.0f;
    gStoreScreenshotIndex = 0;
    requestStoreScreenshot();
    return true;
}

void selectRandomStoreGame() {
    if (gFilteredCount == 0) {
        showToast(L("Aucun jeu à découvrir"));
        return;
    }
    gStoreSel = static_cast<std::size_t>(std::rand()) % gFilteredCount;
    clampScroll(gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
    openSelectedStoreDetail();
}

void closeStoreDetail() {
    gStoreDetailOpen = false;
    gStoreDetailGameIndex = GameCatalog::kMaxGames;
    gStoreScreenshotIndex = 0;
    gScreenshotLoading = false;
    gScreenshotFailed = false;
    gScreenshotPaused = false;
    gPendingScreenshotCachePath[0] = '\0';
    gStoreScreenshotSheetPath[0] = '\0';
    if (gStoreScreenshotSheet) {
        retireScreenshotSheet(gStoreScreenshotSheet);
        gStoreScreenshotSheet = nullptr;
    }
}

void requestStoreScreenshot() {
    // Ne pas joindre le thread ici : pendant un DNS ou une poignee de main TLS,
    // l'interface resterait figee plusieurs secondes.
    const bool workerBusy = cancelScreenshotCacheAsync();
    if (gStoreScreenshotSheet) {
        retireScreenshotSheet(gStoreScreenshotSheet);
        gStoreScreenshotSheet = nullptr;
    }
    gStoreScreenshotSheetPath[0] = '\0';
    gPendingScreenshotCachePath[0] = '\0';
    gScreenshotLoading = false;
    gScreenshotFailed = false;
    gScreenshotPaused = false;
    const CatalogGame* game = activeStoreGame();
    if (!gStoreDetailOpen || !game) return;
    const char* mediaPath = nullptr;
    if (game->screenshotCount > 0) {
        if (gStoreScreenshotIndex >= game->screenshotCount) gStoreScreenshotIndex = 0;
        mediaPath = game->screenshots[gStoreScreenshotIndex];
    } else if (game->cover[0]) {
        mediaPath = game->cover;
    } else {
        return;
    }

    u32 pathHash = 2166136261u;
    for (const unsigned char* c = reinterpret_cast<const unsigned char*>(mediaPath); *c; ++c)
        pathHash = (pathHash ^ *c) * 16777619u;
    char localPath[256];
    std::snprintf(localPath, sizeof(localPath), "sdmc:/3ds/FlashGamesHub/screenshots/%s-%u-%08lx.t3x",
                  game->id, static_cast<unsigned>(gStoreScreenshotIndex), static_cast<unsigned long>(pathHash));
    struct stat info{};
    if (stat(localPath, &info) == 0 && info.st_size > 0) {
        gStoreScreenshotSheet = loadValidSpriteSheet(localPath);
        if (gStoreScreenshotSheet) {
            std::snprintf(gStoreScreenshotSheetPath, sizeof(gStoreScreenshotSheetPath), "%s", localPath);
            return;
        }
        std::remove(localPath);
    }
    char embeddedPath[256];
    const char* relativePath = mediaPath[0] == '/' ? mediaPath + 1 : mediaPath;
    std::snprintf(embeddedPath, sizeof(embeddedPath), "romfs:/%s", relativePath);
    gStoreScreenshotSheet = loadValidSpriteSheet(embeddedPath);
    if (gStoreScreenshotSheet) {
        std::snprintf(gStoreScreenshotSheetPath, sizeof(gStoreScreenshotSheetPath), "%s", embeddedPath);
        return;
    }
    if (workerBusy) {
        // L'ancien telechargement s'arrete ; updateAnimation relancera celui-ci.
        gScreenshotLoading = true;
        return;
    }
    if (startScreenshotCache(mediaPath, localPath)) {
        std::snprintf(gPendingScreenshotCachePath, sizeof(gPendingScreenshotCachePath), "%s", localPath);
        gScreenshotLoading = true;
    } else {
        gScreenshotFailed = true;
        gScreenshotPaused = getGamePackageState() != GamePackageState::Idle ||
                            getCatalogUpdateState() == CatalogUpdateState::Downloading;
    }
}

bool hasCiaPackage(const CatalogGame* game) {
    return game && game->ciaUrl[0] && game->ciaSizeBytes && std::strlen(game->ciaSha256) == 64;
}

const char* selectedStoreFormat(const CatalogGame* game) {
    if (!game) return "3dsx";
    if (std::strcmp(game->downloadFormat, "cia") == 0) return "cia";
    return gStoreCiaFormat && hasCiaPackage(game) ? "cia" : game->downloadFormat;
}

bool hasPackageFormat(const CatalogGame* game, const char* format) {
    if (!game || !format) return false;
    if (std::strcmp(format, "cia") == 0) {
        if (std::strcmp(game->downloadFormat, "cia") == 0) return game->downloadUrl[0] && game->sizeBytes && game->sha256[0];
        return hasCiaPackage(game);
    }
    return std::strcmp(format, "3dsx") == 0 && std::strcmp(game->downloadFormat, "3dsx") == 0 &&
           game->downloadUrl[0] && game->sizeBytes && game->sha256[0];
}

bool supportsCurrentModel(const CatalogGame& game) {
    if (!gConsoleModelKnown) return false;
    const char* compatibility = gIsNew3DS ? game.compatibilityNew3ds : game.compatibility3ds;
    return std::strcmp(compatibility, "supported") == 0;
}

bool storeGameCanInstall(const CatalogGame* game, const char* format = nullptr) {
    return game && (game->status == GameStatus::Available || game->status == GameStatus::Development) &&
           supportsCurrentModel(*game) && hasPackageFormat(game, format ? format : selectedStoreFormat(game));
}

void toggleFavoriteId(const char* id) {
    if (!id || !id[0]) return;
    for (std::size_t i = 0; i < gFavoriteCount; ++i) {
        if (std::strcmp(gFavoriteIds[i], id) == 0) {
            for (std::size_t move = i + 1; move < gFavoriteCount; ++move) {
                std::memcpy(gFavoriteIds[move - 1], gFavoriteIds[move], sizeof(gFavoriteIds[0]));
            }
            --gFavoriteCount;
            gFavoriteIds[gFavoriteCount][0] = '\0';
            showToast(saveFavorites() ? L("Retiré des favoris") : L("Échec de l'écriture sur la carte SD"));
            if (gFavoritesOnly) rebuildFilter();
            return;
        }
    }
    if (gFavoriteCount >= kMaxFavorites) {
        showToast(L("Limite de favoris atteinte"));
        return;
    }
    copyBoundedText(gFavoriteIds[gFavoriteCount], sizeof(gFavoriteIds[0]), id);
    ++gFavoriteCount;
    showToast(saveFavorites() ? L("Ajouté aux favoris") : L("Échec de l'écriture sur la carte SD"));
}

void toggleFavorite(const CatalogGame& game) { toggleFavoriteId(game.id); }

bool groupIsFavorite(std::size_t position) {
    if (gFavoriteCount == 0) return false;  // evite un parcours du catalogue par ligne et par image
    std::size_t members[kMaxGroup];
    const std::size_t count = groupMembers(position, members, kMaxGroup);
    for (std::size_t i = 0; i < count; ++i) {
        if (isFavorite(gCatalog.games[members[i]].id)) return true;
    }
    return false;
}

// Un favori sur une ligne regroupee s'applique a tous les jeux du groupe.
void toggleGroupFavorite(std::size_t position) {
    std::size_t members[kMaxGroup];
    const std::size_t count = groupMembers(position, members, kMaxGroup);
    bool any = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (isFavorite(gCatalog.games[members[i]].id)) any = true;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const CatalogGame& game = gCatalog.games[members[i]];
        if (isFavorite(game.id) == any) toggleFavorite(game);
    }
}

// Clavier integre : aucun applet systeme lance, resultats mis a jour en direct.
struct KeyRect { float x, y, w, h; char value; };
constexpr int kKeyCount = 40;
char gFlashKey = 0;
unsigned gFlashUntil = 0;

// Une seule description des touches : le dessin et le tactile ne peuvent pas diverger.
void buildKeyboard(KeyRect (&keys)[kKeyCount]) {
    const char* rows[] = {"1234567890", "azertyuiop", "qsdfghjklm", "wxcvbn"};
    int n = 0;
    for (int row = 0; row < 4; ++row) {
        const float left = row == 3 ? 36.0f : 5.0f;
        for (int i = 0; rows[row][i]; ++i)
            keys[n++] = {left + i * 31, 48.0f + row * 37, 29, 32, rows[row][i]};
    }
    keys[n++] = {226, 159, 58, 32, '\b'};
    keys[n++] = {5, 197, 66, 36, '\f'};
    keys[n++] = {75, 197, 170, 36, ' '};
    keys[n++] = {249, 197, 66, 36, '\n'};
}

void editStoreSearch() { gSearchKeyboardOpen = true; }

void typeSearch(char value) {
    std::size_t length = std::strlen(gSearchQuery);
    if (value) {
        if (length >= 32 || (value == ' ' && (!length || gSearchQuery[length - 1] == ' '))) return;
        gSearchQuery[length++] = value;
    } else if (length) {
        do { --length; } while (length && isContinuationByte(gSearchQuery[length]));
    } else {
        return;
    }
    gSearchQuery[length] = '\0';
    rebuildFilter();
}

void drawSearchKeyboard() {
    // Champ de recherche avec loupe et curseur clignotant.
    fillRound(5, 6, 310, 34, kAccent);
    fillRound(7, 8, 306, 30, kSurface);
    C2D_DrawCircleSolid(20, 21, kDepth, 6, kMuted);
    C2D_DrawCircleSolid(20, 21, kDepth, 4, kSurface);
    C2D_DrawLine(24, 25, kMuted, 29, 30, kMuted, 2, kDepth);
    char count[32];
    std::snprintf(count, sizeof(count), L("%u résultat(s)"), static_cast<unsigned>(gFilteredCount));
    drawRight(count, 305, 16, 0.42f, gFilteredCount ? kMuted : kBad);
    const char* shown = gSearchQuery;  // fin du texte visible si la saisie est longue
    while (*shown && textWidth(shown, 0.47f) > 170.0f) ++shown;
    if (*shown) drawText(shown, 37, 16, 0.47f, kText);
    else drawText(L("Rechercher..."), 42, 16, 0.47f, kFaint);
    if ((gFrame / 30) % 2 == 0) drawRect(38 + textWidth(shown, 0.47f), 15, 2, 16, kAccent);

    KeyRect keys[kKeyCount];
    buildKeyboard(keys);
    for (const KeyRect& k : keys) {
        const bool pressed = k.value == gFlashKey && static_cast<unsigned>(gFrame) < gFlashUntil;
        const bool special = k.value == '\b' || k.value == '\f';
        const u32 fill = pressed || k.value == '\n' ? kAccent : special ? kAccentDim : kSurface2;
        const u32 ink = kWhite;
        const float y = k.y + (pressed ? 2.0f : 0.0f);
        if (!pressed) fillRound(k.x, k.y + 3, k.w, k.h, kShadow);
        fillRound(k.x, y, k.w, k.h, fill);
        const float cx = k.x + k.w / 2.0f;
        if (k.value == '\b') {  // icone "effacer"
            C2D_DrawTriangle(cx - 14, y + 16, ink, cx - 6, y + 9, ink, cx - 6, y + 23, ink, kDepth);
            drawRect(cx - 6, y + 9, 18, 14, ink);
            C2D_DrawLine(cx - 1, y + 12, fill, cx + 7, y + 20, fill, 2, kDepth);
            C2D_DrawLine(cx - 1, y + 20, fill, cx + 7, y + 12, fill, 2, kDepth);
            continue;
        }
        char label[16] = {static_cast<char>(k.value >= 'a' && k.value <= 'z' ? k.value - 32 : k.value), '\0'};
        float scale = 0.55f;
        if (k.value == '\f') std::snprintf(label, sizeof(label), "%s", L("Vider"));
        if (k.value == ' ') std::snprintf(label, sizeof(label), "%s", L("espace"));
        if (k.value == '\n') std::snprintf(label, sizeof(label), "OK");
        if (k.value == '\f' || k.value == ' ') scale = 0.44f;
        drawCentered(label, cx, y + (k.h - lineHeight(scale)) / 2.0f, scale, ink);
    }
}

void handleSearchKeyboard(u32 down) {
    if (down & (KEY_A | KEY_START)) gSearchKeyboardOpen = false;
    else if (down & KEY_B) {
        if (gSearchQuery[0]) typeSearch('\0');
        else gSearchKeyboardOpen = false;
    } else if (down & KEY_X) {
        typeSearch(' ');
    } else if (down & KEY_TOUCH) {
        touchPosition touch{};
        hidTouchRead(&touch);
        KeyRect keys[kKeyCount];
        buildKeyboard(keys);
        for (const KeyRect& k : keys) {
            if (touch.px < k.x - 1 || touch.px >= k.x + k.w + 1 ||
                touch.py < k.y - 2 || touch.py >= k.y + k.h + 3) continue;
            gFlashKey = k.value;
            gFlashUntil = static_cast<unsigned>(gFrame) + 8;
            if (k.value == '\n') gSearchKeyboardOpen = false;
            else if (k.value == '\f') { gSearchQuery[0] = '\0'; rebuildFilter(); }
            else typeSearch(k.value == '\b' ? '\0' : k.value);
            break;
        }
    }
}

void cycleGenreFilter() {
    gGenreFilterIndex = (gGenreFilterIndex + 1) % (gGenreCount + 1);
    rebuildFilter();
}

void resetFilters() {
    gSearchQuery[0] = '\0';
    gGenreFilterIndex = 0;
    gFavoritesOnly = false;
    rebuildFilter();
}

const CatalogGame* findCatalogGame(const char* id) {
    if (!id || !gCatalogLoaded) return nullptr;
    for (std::size_t i = 0; i < gCatalog.count; ++i) {
        if (std::strcmp(gCatalog.games[i].id, id) == 0) return &gCatalog.games[i];
    }
    return nullptr;
}

bool findGameUpdate(std::size_t installedIndex, const CatalogGame** catalogGame) {
    if (catalogGame) *catalogGame = nullptr;
    if (installedIndex >= gInstalledGames.count) return false;
    const InstalledGame& installed = gInstalledGames.games[installedIndex];
    const CatalogGame* current = findCatalogGame(installed.id);
    if (catalogGame) *catalogGame = current;
    return current && (current->status == GameStatus::Available || current->status == GameStatus::Development) &&
           hasPackageFormat(current, installed.format[0] ? installed.format : "3dsx") &&
           compareVersions(current->version, installed.version) > 0;
}

void invalidateUpdateCache() { gUpdateCacheValid = false; }

void refreshUpdateCache() {
    gUpdateCacheCount = 0;
    gUpdateCacheFirst = InstalledGameList::kMaxGames;
    for (std::size_t i = 0; i < gInstalledGames.count; ++i) {
        if (!findGameUpdate(i, nullptr)) continue;
        if (gUpdateCacheCount == 0) gUpdateCacheFirst = i;
        ++gUpdateCacheCount;
    }
    gUpdateCacheValid = true;
}

std::size_t countGameUpdates() {
    if (!gInstalledGamesLoaded) return 0;
    if (!gUpdateCacheValid) refreshUpdateCache();
    return gUpdateCacheCount;
}

const InstalledGame* findInstalledGame(const char* id);

bool startTrackedGameDownload(const CatalogGame* game, const char* format, bool allowDowngrade = false) {
    if (!game || !startGamePackageDownload(game, format, allowDowngrade)) return false;
    std::snprintf(gCurrentGamePackageId, sizeof(gCurrentGamePackageId), "%s", game->id);
    return true;
}

void removeFirstQueuedPackage() {
    if (gDownloadQueueCount == 0) return;
    if (gDownloadQueueCount > 1) {
        std::memmove(gDownloadQueue, gDownloadQueue + 1,
                     (gDownloadQueueCount - 1) * sizeof(gDownloadQueue[0]));
    }
    --gDownloadQueueCount;
    gDownloadQueue[gDownloadQueueCount] = QueuedPackage{};
}

bool startNextQueuedPackage() {
    if (gQueuedPackageActive || getGamePackageState() != GamePackageState::Idle) return false;
    while (gDownloadQueueCount > 0) {
        const CatalogGame* game = findCatalogGame(gDownloadQueue[0].gameId);
        if (game && startTrackedGameDownload(game, gDownloadQueue[0].format)) {
            gQueuedPackageActive = true;
            return true;
        }
        if (gQueueIsUpdateAll) ++gQueueFailures;
        removeFirstQueuedPackage();
    }
    return false;
}

bool appendQueuedPackage(const CatalogGame* game, const char* format) {
    if (!game || !format || gDownloadQueueCount >= InstalledGameList::kMaxGames) return false;
    if (gCurrentGamePackageId[0] && getGamePackageState() != GamePackageState::Idle &&
        std::strcmp(gCurrentGamePackageId, game->id) == 0) return false;
    for (std::size_t i = 0; i < gDownloadQueueCount; ++i) {
        if (std::strcmp(gDownloadQueue[i].gameId, game->id) == 0) return false;
    }
    QueuedPackage& queued = gDownloadQueue[gDownloadQueueCount++];
    std::snprintf(queued.gameId, sizeof(queued.gameId), "%s", game->id);
    std::snprintf(queued.format, sizeof(queued.format), "%s", format);
    return true;
}

bool enqueueSelectedStoreGame(bool releaseNotesConfirmed = false) {
    const CatalogGame* game = activeStoreGame();
    if (!game) {
        showToast(L("Téléchargement indisponible"));
        return false;
    }
    if (!gConsoleModelKnown || !supportsCurrentModel(*game)) {
        showToast(L("Compatibilité non vérifiée"));
        return false;
    }
    const InstalledGame* installed = findInstalledGame(game->id);
    const char* format = installed && installed->format[0] ? installed->format : selectedStoreFormat(game);
    if (!storeGameCanInstall(game, format)) {
        showToast(L("Téléchargement indisponible"));
        return false;
    }
    if (installed && compareVersions(game->version, installed->version) <= 0) {
        showToast(L("Réinstallation via A uniquement"));
        return false;
    }
    if (installed && game->releaseNotes[0] && !releaseNotesConfirmed) {
        gConfirmReleaseNotes = true;
        gConfirmReleaseNotesQueued = true;
        return true;
    }
    if (!appendQueuedPackage(game, format)) {
        showToast(L(gDownloadQueueCount >= InstalledGameList::kMaxGames
                    ? "File de téléchargements pleine" : "Jeu déjà dans la file"));
        return false;
    }
    if (!startNextQueuedPackage() && getGamePackageState() == GamePackageState::Idle &&
        gDownloadQueueCount == 0) {
        showToast(L("Téléchargement indisponible"));
        return false;
    }
    showToast(L("Jeu ajouté à la file"));
    return true;
}

bool firstGameUpdate(std::size_t* installedIndex, const CatalogGame** catalogGame) {
    if (installedIndex) *installedIndex = InstalledGameList::kMaxGames;
    if (catalogGame) *catalogGame = nullptr;
    if (!gInstalledGamesLoaded || !gCatalogLoaded) return false;
    if (!gUpdateCacheValid) refreshUpdateCache();
    if (gUpdateCacheCount == 0 || gUpdateCacheFirst >= gInstalledGames.count) return false;
    const CatalogGame* current = nullptr;
    if (!findGameUpdate(gUpdateCacheFirst, &current)) return false;
    if (installedIndex) *installedIndex = gUpdateCacheFirst;
    if (catalogGame) *catalogGame = current;
    return true;
}

void requestAllGameUpdates() {
    const std::size_t total = countGameUpdates();
    if (total == 0) {
        showToast(L("Aucune mise à jour"));
        return;
    }
    if (getGamePackageState() != GamePackageState::Idle || gDownloadQueueCount > 0) return;
    gQueueIsUpdateAll = true;
    gQueueFailures = 0;
    for (std::size_t i = 0; i < gInstalledGames.count; ++i) {
        const CatalogGame* update = nullptr;
        if (!findGameUpdate(i, &update) || !update) continue;
        const char* format = gInstalledGames.games[i].format[0] ? gInstalledGames.games[i].format : "3dsx";
        appendQueuedPackage(update, format);
    }
    if (!startNextQueuedPackage()) {
        gQueueIsUpdateAll = false;
        showToast(L("Aucune mise à jour"));
    }
}

bool hubUpdateAvailable();

void requestHubUpdate() {
    if (!hubUpdateAvailable()) {
        showToast(L("Aucune mise à jour"));
        return;
    }
    if (getGamePackageState() != GamePackageState::Idle) {
        showToast(L("Téléchargement..."));
        return;
    }
    if (!startHubUpdateDownload(&gHubManifest)) showToast(L("Téléchargement indisponible"));
}

void requestSelectedGameUpdate() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return;
    const CatalogGame* update = nullptr;
    if (!findGameUpdate(gLibrarySel, &update) || !update) {
        showToast(L("Aucune mise à jour"));
        return;
    }
    const char* format = gInstalledGames.games[gLibrarySel].format[0] ? gInstalledGames.games[gLibrarySel].format : "3dsx";
    if (getGamePackageState() != GamePackageState::Idle) {
        showToast(L(appendQueuedPackage(update, format) ? "Jeu ajouté à la file" : "Jeu déjà dans la file"));
        return;
    }
    if (!startTrackedGameDownload(update, format)) showToast(L("Téléchargement indisponible"));
}

const InstalledGame* findInstalledGame(const char* id) {
    if (!id || !id[0] || !gInstalledGamesLoaded) return nullptr;
    for (std::size_t i = 0; i < gInstalledGames.count; ++i) {
        if (std::strcmp(gInstalledGames.games[i].id, id) == 0) return &gInstalledGames.games[i];
    }
    return nullptr;
}

bool storeGameHasUpdate(const CatalogGame* game) {
    if (!game) return false;
    const InstalledGame* installed = findInstalledGame(game->id);
    if (!installed) return false;
    const char* format = installed->format[0] ? installed->format : "3dsx";
    return (game->status == GameStatus::Available || game->status == GameStatus::Development) &&
           hasPackageFormat(game, format) &&
           compareVersions(game->version, installed->version) > 0;
}

bool storeGameCanChooseFormat(const CatalogGame* game) {
    return game && !findInstalledGame(game->id) && hasCiaPackage(game) && hasPackageFormat(game, "3dsx");
}

bool storeGameAlreadyInstalled(const CatalogGame* game) {
    if (!game) return false;
    const InstalledGame* installed = findInstalledGame(game->id);
    return installed && compareVersions(game->version, installed->version) <= 0;
}

void requestSelectedStoreDownload(bool reinstallConfirmed = false, bool notesConfirmed = false) {
    const CatalogGame* game = activeStoreGame();
    if (!game) return;
    if (getGamePackageState() != GamePackageState::Idle) {
        enqueueSelectedStoreGame(notesConfirmed);  // un transfert est en cours : mise en file
        return;
    }
    if (!gConsoleModelKnown) {
        showToast(L("Modèle de console indisponible"));
        return;
    }
    if (!supportsCurrentModel(*game)) {
        showToast(L("Compatibilité non vérifiée"));
        return;
    }
    const InstalledGame* installed = findInstalledGame(game->id);
    const char* format = installed && installed->format[0] ? installed->format : selectedStoreFormat(game);
    if (!storeGameCanInstall(game, format) ||
        (!std::strcmp(format, "3dsx") && std::strcmp(game->downloadFormat, "3dsx") != 0)) {
        showToast(L("Téléchargement indisponible"));
        return;
    }
    const int installedVersionOrder = installed ? compareVersions(game->version, installed->version) : 1;
    if (installed && installedVersionOrder > 0 && game->releaseNotes[0] && !notesConfirmed) {
        gConfirmReleaseNotes = true;
        return;
    }
    if (installed && installedVersionOrder <= 0 && !reinstallConfirmed) {
        gConfirmReinstall = true;
        gConfirmReinstallOlderVersion = installedVersionOrder < 0;
        return;
    }
    if (!startTrackedGameDownload(game, format, reinstallConfirmed)) showToast(L("Téléchargement indisponible"));
}

void uninstallSelectedGame() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return;
    const InstalledGame installed = gInstalledGames.games[gLibrarySel];
    const char* format = installed.format[0] ? installed.format : "3dsx";
    if (std::strcmp(format, "cia") == 0) {
        if (!installed.titleId || R_FAILED(amInit())) {
            showToast(L("Désinstallation indisponible"));
            return;
        }
        const Result result = AM_DeleteTitle(MEDIATYPE_SD, installed.titleId);
        amExit();
        if (R_FAILED(result)) {
            logHubResult("cia uninstall", result);
            showToast(L("Échec de la désinstallation"));
            return;
        }
        if (!unregisterInstalledGame(&gInstalledGames, installed.id)) {
            showToast(L("Jeu supprimé, bibliothèque à actualiser"));
            return;
        }
        if (gInstalledGames.count == 0) {
            gLibrarySel = 0;
            gLibraryScroll = 0;
        } else if (gLibrarySel >= gInstalledGames.count) {
            gLibrarySel = gInstalledGames.count - 1;
        }
        clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
        showToast(L("Jeu désinstallé"));
        return;
    }
    char path[224];
    char pendingPath[240];
    char gameDirectory[192];
    std::snprintf(path, sizeof(path), "sdmc:/3ds/FlashGamesHub/games/%s/%s.3dsx", installed.id, installed.id);
    std::snprintf(gameDirectory, sizeof(gameDirectory), "sdmc:/3ds/FlashGamesHub/games/%s", installed.id);
    std::snprintf(pendingPath, sizeof(pendingPath), "%s.remove", path);
    struct stat fileInfo{};
    const bool fileExists = stat(path, &fileInfo) == 0;
    if (!fileExists && errno != ENOENT) {
        showToast(L("Échec de la désinstallation"));
        return;
    }
    if (!exportGameSaves(installed.id)) {
        showToast(L("Exportation des sauvegardes échouée"));
        return;
    }
    if (!fileExists) {
        // Fichier supprime a la main : sans cela l'entree resterait bloquee dans la liste.
        if (!unregisterInstalledGame(&gInstalledGames, installed.id)) {
            restoreGameSaves(installed.id);
            showToast(L("Échec de la désinstallation"));
            return;
        }
        rmdir(gameDirectory);
        if (gDeleteSavesOnUninstall) deleteGameSaveArchive(installed.id);
        gDeleteSavesOnUninstall = false;
        if (gLibrarySel >= gInstalledGames.count) gLibrarySel = gInstalledGames.count ? gInstalledGames.count - 1 : 0;
        clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
        showToast(L("Jeu retiré de la bibliothèque"));
        return;
    }
    std::remove(pendingPath);
    if (std::rename(path, pendingPath) != 0) {
        restoreGameSaves(installed.id);
        showToast(L("Échec de la désinstallation"));
        return;
    }
    const InstalledGameList previousInstalledGames = gInstalledGames;
    if (!unregisterInstalledGame(&gInstalledGames, installed.id)) {
        std::rename(pendingPath, path);
        restoreGameSaves(installed.id);
        showToast(L("Échec de la désinstallation"));
        return;
    }
    if (std::remove(pendingPath) != 0) {
        const bool fileRestored = std::rename(pendingPath, path) == 0;
        const bool registryRestored = restoreInstalledGameList(&gInstalledGames, &previousInstalledGames);
        const bool savesRestored = restoreGameSaves(installed.id);
        if (!fileRestored || !registryRestored || !savesRestored) {
            showToast(L("Restauration de la désinstallation échouée"));
            return;
        }
        showToast(L("Échec de la désinstallation"));
        return;
    }
    const bool directoryRemoved = rmdir(gameDirectory) == 0;
    const bool savesRemoved = !gDeleteSavesOnUninstall || deleteGameSaveArchive(installed.id);
    gDeleteSavesOnUninstall = false;
    if (gInstalledGames.count == 0) {
        gLibrarySel = 0;
        gLibraryScroll = 0;
    } else if (gLibrarySel >= gInstalledGames.count) {
        gLibrarySel = gInstalledGames.count - 1;
    }
    clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
    showToast(L(!savesRemoved ? "Jeu désinstallé, sauvegardes conservées" :
                directoryRemoved ? "Jeu désinstallé" : "Jeu désinstallé, dossier non supprimé"));
}

bool selectedGameHasManagedSaves() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return false;
    const InstalledGame& game = gInstalledGames.games[gLibrarySel];
    return std::strcmp(game.format, "cia") != 0;
}

bool setHomebrewLoaderTarget(const char* path) {
    // Uses the Rosalina hb:ldr handoff used by devkitPro's Homebrew Menu.
    const char* targetPath = std::strncmp(path, "sdmc:/", 6) == 0 ? path + 5 : path;
    Handle loader = 0;
    if (R_FAILED(svcConnectToPort(&loader, "hb:ldr"))) return false;
    const u32 pathSize = static_cast<u32>(std::strlen(targetPath) + 1);
    u32* command = getThreadCommandBuffer();
    command[0] = IPC_MakeHeader(2, 0, 2);
    command[1] = IPC_Desc_StaticBuffer(pathSize, 0);
    command[2] = static_cast<u32>(reinterpret_cast<uintptr_t>(targetPath));
    Result result = svcSendSyncRequest(loader);
    if (R_SUCCEEDED(result)) result = command[1];
    if (R_SUCCEEDED(result)) {
        // Format attendu par hb:ldr : argc (u32) puis les chaines ; argv[0] = chemin du jeu.
        alignas(4) u8 argv[0x300]{};
        const u32 argc = 1;
        std::memcpy(argv, &argc, sizeof(argc));
        std::snprintf(reinterpret_cast<char*>(argv + 4), sizeof(argv) - 4, "%s", path);
        command = getThreadCommandBuffer();
        command[0] = IPC_MakeHeader(3, 0, 2);
        command[1] = IPC_Desc_StaticBuffer(sizeof(argv), 1);
        command[2] = static_cast<u32>(reinterpret_cast<uintptr_t>(argv));
        result = svcSendSyncRequest(loader);
        if (R_SUCCEEDED(result)) result = command[1];
    }
    svcCloseHandle(loader);
    return R_SUCCEEDED(result);
}

void launchSelectedGame() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return;
    const InstalledGame& installed = gInstalledGames.games[gLibrarySel];
    const CatalogGame* catalogGame = findCatalogGame(installed.id);
    // Le jeu est deja installe : on ne bloque que s'il est explicitement incompatible.
    if (catalogGame && gConsoleModelKnown &&
        std::strcmp(gIsNew3DS ? catalogGame->compatibilityNew3ds : catalogGame->compatibility3ds,
                    "unsupported") == 0) {
        showToast(L("Non compatible"));
        return;
    }
    if (installed.format[0] && std::strcmp(installed.format, "cia") == 0) {
        if (getGamePackageState() != GamePackageState::Idle) {
            showToast(L("Téléchargement..."));
            return;
        }
        AM_TitleEntry info{};
        u64 titleId = installed.titleId;
        bool found = false;
        if (titleId && R_SUCCEEDED(amInit())) {
            found = R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &titleId, &info));
            amExit();
        }
        if (!found) {
            showToast(L("Titre CIA introuvable"));
            return;
        }
        const std::time_t now = std::time(nullptr);
        if (now > 0 && !markInstalledGamePlayed(&gInstalledGames, installed.id, static_cast<u64>(now)))
            showToast(L("Échec de l'écriture sur la carte SD"));
        // libctru lance le titre apres la fermeture propre du Hub.
        aptSetChainloader(titleId, MEDIATYPE_SD);
        logHubEvent("cia chainload requested");
        gQuit = true;
        return;
    }
    char path[224];
    std::snprintf(path, sizeof(path), "sdmc:/3ds/FlashGamesHub/games/%s/%s.3dsx", installed.id, installed.id);
    struct stat info{};
    if (stat(path, &info) != 0 || info.st_size <= 0) {
        showToast(L("Fichier de jeu introuvable"));
        return;
    }
    if (getGamePackageState() != GamePackageState::Idle) {
        showToast(L("Téléchargement..."));
        return;
    }
    if (!setHomebrewLoaderTarget(path)) {
        showToast(L("Chargeur Homebrew indisponible"));
        return;
    }
    const std::time_t now = std::time(nullptr);
    if (now > 0 && !markInstalledGamePlayed(&gInstalledGames, installed.id, static_cast<u64>(now))) {
        showToast(L("Échec de l'écriture sur la carte SD"));
    }
    gQuit = true;
}

bool hubUpdateAvailable() {
    return gHubManifestLoaded && gHubManifest.published &&
           compareVersions(gHubManifest.latestVersion, kHubVersion) > 0;
}

u64 installedGamesBytes() {
    u64 total = 0;
    if (!gInstalledGamesLoaded) return total;
    for (std::size_t i = 0; i < gInstalledGames.count; ++i) total += gInstalledGames.games[i].sizeBytes;
    return total;
}

// Applique `action` a tous les fichiers de cache : manifestes, signatures,
// sauvegardes .bak, ETags et captures.
template <typename Action>
void forEachCacheFile(Action action) {
    const char* names[] = {"catalog.json", "catalog.json.sig", "catalog.etag",
                           "hub.json", "hub.json.sig", "hub.etag"};
    char path[512];
    for (const char* name : names) {
        for (const char* suffix : {"", ".bak"}) {
            std::snprintf(path, sizeof(path), "%s/%s%s", kDataDirectory, name, suffix);
            action(path);
        }
    }
    char folder[128];
    std::snprintf(folder, sizeof(folder), "%s/screenshots", kDataDirectory);
    DIR* directory = opendir(folder);
    if (!directory) return;
    while (dirent* entry = readdir(directory)) {
        if (entry->d_name[0] == '.') continue;
        std::snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        action(path);
    }
    closedir(directory);
}

u64 cachedDataBytes() {
    u64 total = 0;
    forEachCacheFile([&total](const char* path) {
        struct stat info{};
        if (stat(path, &info) == 0 && info.st_size > 0) total += static_cast<u64>(info.st_size);
    });
    return total;
}

void clearCatalogCache() {
    if (getCatalogUpdateState() == CatalogUpdateState::Downloading) {
        showToast(L("Synchronisation..."));
        return;
    }
    stopScreenshotCache();
    gScreenshotLoading = false;
    gPendingScreenshotCachePath[0] = '\0';
    bool ok = true;
    forEachCacheFile([&ok](const char* path) {
        if (std::remove(path) != 0) {
            struct stat info{};
            if (stat(path, &info) == 0) ok = false;
        }
    });
    readStorageStats();
    showToast(L(ok ? "Cache vidé" : "Échec du vidage du cache"));
}

void hubStatus(const char** text, u32* color) {
    if (!gHubManifestLoaded) {
        *text = L("Manifeste indisponible");
        *color = kMuted;
    } else if (!gHubManifest.published) {
        *text = L("Aucune version publiée");
        *color = kText;
    } else if (hubUpdateAvailable()) {
        *text = L("Nouvelle version disponible");
        *color = kAccentText;
    } else {
        *text = L("Hub à jour");
        *color = kOk;
    }
}

void connectionStatus(const char** text, u32* color) {
    switch (getCatalogUpdateState()) {
        case CatalogUpdateState::Downloading:
            *text = L("Synchronisation");
            *color = kWarn;
            return;
        case CatalogUpdateState::Updated:
            *text = L("En ligne");
            *color = kOk;
            return;
        case CatalogUpdateState::Unavailable:
            *text = gCatalogLoaded ? L("Hors ligne") : L("Catalogue absent");
            if (gCatalogLoaded) {
                // Appele a chaque image : ne relire la carte SD que toutes les ~5 s.
                static std::time_t cachedAt = 0;
                static unsigned nextCheck = 0;
                if (gFrame >= nextCheck) {
                    struct stat cacheInfo{};
                    cachedAt = stat(kCachedCatalogPath, &cacheInfo) == 0 ? cacheInfo.st_mtime : 0;
                    nextCheck = gFrame + 300;
                }
                if (cachedAt > 0) {
                    const std::tm* calendar = std::localtime(&cachedAt);
                    if (calendar) {
                        static char cachedLabel[32];
                        std::snprintf(cachedLabel, sizeof(cachedLabel), L("Cache du %02u/%02u"),
                                      static_cast<unsigned>(calendar->tm_mday),
                                      static_cast<unsigned>(calendar->tm_mon + 1));
                        *text = cachedLabel;
                    }
                }
            }
            *color = gCatalogLoaded ? kFaint : kBad;
            return;
        case CatalogUpdateState::CatalogTooLarge:
            *text = L("Catalogue trop volumineux");
            *color = kBad;
            return;
        case CatalogUpdateState::InvalidCatalog:
            *text = L("Catalogue invalide");
            *color = kBad;
            return;
        case CatalogUpdateState::InvalidSignature:
            *text = L("Signature du catalogue invalide.");
            *color = kBad;
            return;
        case CatalogUpdateState::RollbackRejected:
            *text = L("Catalogue plus ancien");
            *color = kBad;
            return;
        case CatalogUpdateState::Idle:
            break;
    }
    *text = gCatalogLoaded ? L("Catalogue local") : L("Catalogue absent");
    *color = gCatalogLoaded ? kFaint : kBad;
}

void applyDownloadedCatalog() {
    // Une fenetre de confirmation vise un jeu precis : ne pas changer les listes dessous.
    if (gConfirmUninstall || gConfirmReinstall || gConfirmReleaseNotes) return;
    if (takeDownloadedCatalog(&gDownloadedCatalog)) {
        if (!gCatalogLoaded || gDownloadedCatalog.catalogVersion >= gCatalog.catalogVersion) {
            char selectedId[64]{};
            if (const CatalogGame* selected = selectedStoreGame())
                std::snprintf(selectedId, sizeof(selectedId), "%s", selected->id);
            char detailId[64]{};
            if (gStoreDetailOpen) {
                if (const CatalogGame* active = activeStoreGame())
                    std::snprintf(detailId, sizeof(detailId), "%s", active->id);
            }
            const bool detailWasOpen = gStoreDetailOpen;
            gCatalog = gDownloadedCatalog;
            gCatalogLoaded = true;
            if (!gSeenGameListLoaded && !saveSeenGameIds()) {
                showToast(L("Échec de l'écriture sur la carte SD"));
            }
            rebuildGenres();
            rebuildFilter();
            for (std::size_t i = 0; i < gFilteredCount; ++i) {
                if (std::strcmp(gCatalog.games[gFiltered[i]].id, selectedId) != 0) continue;
                gStoreSel = i;
                clampScroll(gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
                break;
            }
            if (detailWasOpen) {
                bool detailStillExists = false;
                if (detailId[0]) {
                    for (std::size_t i = 0; i < gCatalog.count; ++i) {
                        if (std::strcmp(gCatalog.games[i].id, detailId) == 0) {
                            gStoreDetailGameIndex = i;
                            gStoreDetailOpen = true;
                            detailStillExists = true;
                            requestStoreScreenshot();
                            break;
                        }
                    }
                }
                // Le jeu a ete retire du catalogue : ne pas rester sur une fiche vide.
                if (!detailStillExists) gStoreDetailOpen = false;
            }
            gDescriptionWrap.valid = false;
            gTopDescriptionWrap.valid = false;
            gModalWrap.valid = false;
            syncInstalledCiaGames();
            if (gInstalledGamesLoaded && gLibrarySel >= gInstalledGames.count) {
                gLibrarySel = gInstalledGames.count ? gInstalledGames.count - 1 : 0;
            }
            clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
            invalidateUpdateCache();
            const std::size_t pendingUpdates = countGameUpdates();
            if (!gUpdateToastShown && pendingUpdates > 0) {
                char message[64];
                std::snprintf(message, sizeof(message), L("%u mise(s) à jour disponible(s)"),
                              static_cast<unsigned>(pendingUpdates));
                showToast(message);
            }
            gUpdateToastShown = true;
        }
    }
    if (takeDownloadedHubManifest(&gDownloadedHubManifest)) {
        gHubManifest = gDownloadedHubManifest;
        gHubManifestLoaded = true;
        gNotesWrap.valid = false;
    }
}

void refreshCatalog() {
    if (getCatalogUpdateState() == CatalogUpdateState::Downloading ||
        getGamePackageState() != GamePackageState::Idle) return;
    stopScreenshotCache();
    gScreenshotLoading = false;
    gPendingScreenshotCachePath[0] = '\0';
    stopCatalogDownload();
    startCatalogDownload(gCatalogLoaded ? gCatalog.catalogVersion : 0);
}

// ---------------------------------------------------------------------------
// Composants graphiques
// ---------------------------------------------------------------------------

// Texte centre verticalement sur la ligne `centerY`.
void drawMiddle(const char* value, float x, float centerY, float scale, u32 color) {
    drawText(value, x, centerY - lineHeight(scale) / 2.0f, scale, color);
}

// Texte coupe avec "..." pour ne jamais depasser `maxWidth`.
void drawFitted(const char* value, float x, float y, float maxWidth, float scale, u32 color, bool bold = false) {
    char fitted[160];
    fitText(value, maxWidth, scale, fitted, sizeof(fitted));
    if (bold) drawBold(fitted, x, y, scale, color);
    else drawText(fitted, x, y, scale, color);
}

void drawTriangle(float x0, float y0, float x1, float y1, float x2, float y2, u32 color) {
    C2D_DrawTriangle(x0, y0, color, x1, y1, color, x2, y2, color, kDepth);
}

void drawLine(float x0, float y0, float x1, float y1, float thickness, u32 color) {
    C2D_DrawLine(x0, y0, color, x1, y1, color, thickness, kDepth);
}

void drawDot(float x, float y, float radius, u32 color) { C2D_DrawCircleSolid(x, y, kDepth, radius, color); }

// --- Icones dessinees en formes simples (aucune image a charger) ------------

void drawStar(float cx, float cy, float radius, u32 color) {
    float px[10];
    float py[10];
    for (int i = 0; i < 10; ++i) {
        const float angle = -1.5708f + static_cast<float>(i) * 0.62832f;
        const float r = (i % 2 == 0) ? radius : radius * 0.48f;
        px[i] = cx + std::cos(angle) * r;
        py[i] = cy + std::sin(angle) * r;
    }
    for (int i = 0; i < 10; ++i) drawTriangle(cx, cy, px[i], py[i], px[(i + 1) % 10], py[(i + 1) % 10], color);
}

void drawFavoriteMarker(float x, float y, bool favorite, u32 rowColor) {
    drawStar(x, y, 7.0f, favorite ? kGold : kBorder);
    if (!favorite) drawStar(x, y + 0.3f, 4.2f, rowColor);
}

void drawSearchIcon(float cx, float cy, u32 color, u32 background) {
    drawDot(cx - 1, cy - 1, 4.5f, color);
    drawDot(cx - 1, cy - 1, 2.8f, background);
    drawLine(cx + 1.5f, cy + 1.5f, cx + 5, cy + 5, 2.0f, color);
}

void drawDiceIcon(float cx, float cy, u32 color, u32 background) {
    fillRound(cx - 7, cy - 7, 14, 14, color, 3.0f);
    drawDot(cx - 3.2f, cy - 3.2f, 1.5f, background);
    drawDot(cx, cy, 1.5f, background);
    drawDot(cx + 3.2f, cy + 3.2f, 1.5f, background);
}

void drawChevron(float cx, float cy, int direction, u32 color) {  // -1 gauche, 1 droite
    const float d = static_cast<float>(direction) * 2.5f;
    drawLine(cx - d, cy - 4.5f, cx + d, cy, 2.0f, color);
    drawLine(cx + d, cy, cx - d, cy + 4.5f, 2.0f, color);
}

void drawCheck(float cx, float cy, float size, u32 color) {
    drawLine(cx - size, cy, cx - size * 0.3f, cy + size * 0.65f, 2.0f, color);
    drawLine(cx - size * 0.3f, cy + size * 0.65f, cx + size, cy - size * 0.65f, 2.0f, color);
}

void drawTabIcon(int page, float cx, float cy, u32 color, u32 background) {
    switch (page) {
        case kPageStore:  // sac
            drawDot(cx, cy - 2.5f, 4.5f, color);
            drawDot(cx, cy - 2.5f, 2.8f, background);
            fillRound(cx - 7, cy - 2, 14, 9, color, 2.0f);
            break;
        case kPageLibrary:  // manette
            fillRound(cx - 9, cy - 5, 18, 11, color, 5.0f);
            drawRect(cx - 6.5f, cy - 0.5f, 5, 2, background);
            drawRect(cx - 5, cy - 2, 2, 5, background);
            drawDot(cx + 3.5f, cy + 1.5f, 1.4f, background);
            drawDot(cx + 6.0f, cy - 1.0f, 1.4f, background);
            break;
        case kPageUpdates:  // telechargement
            drawRect(cx - 2, cy - 7, 4, 6, color);
            drawTriangle(cx - 6, cy - 1.5f, cx + 6, cy - 1.5f, cx, cy + 4, color);
            drawRect(cx - 7, cy + 5, 14, 2, color);
            break;
        case kPageStorage:  // carte SD
            drawRect(cx - 6, cy - 7, 8, 14, color);
            drawRect(cx + 2, cy - 3, 4, 10, color);
            drawTriangle(cx + 2, cy - 7, cx + 6, cy - 3, cx + 2, cy - 3, color);
            for (int i = 0; i < 3; ++i) drawRect(cx - 4 + i * 3.0f, cy - 5, 1.5f, 4, background);
            break;
        default:  // curseurs de reglage
            for (int i = 0; i < 3; ++i) {
                const float y = cy - 5 + i * 5.0f;
                drawRect(cx - 7, y - 0.5f, 14, 1.5f, color);
                drawDot(cx + (i == 1 ? 3.0f : -3.0f), y, 2.4f, color);
            }
            break;
    }
}

void drawLogo(float x, float y, float size) {
    fillRound(x, y, size, size, kAccent, size * 0.3f);
    drawTriangle(x + size * 0.36f, y + size * 0.27f, x + size * 0.36f, y + size * 0.73f,
                 x + size * 0.76f, y + size * 0.50f, kWhite);
}

void drawSpinner(float x, float y) {
    const float phase = static_cast<float>(gFrame) * 0.22f;
    for (unsigned i = 0; i < 3; ++i) {
        const float wave = std::sin(phase - static_cast<float>(i) * 0.9f);
        const u32 color = wave > 0.35f ? kAccentText : (wave > -0.25f ? kText : kFaint);
        drawDot(x + static_cast<float>(i) * 9.0f, y - wave * 2.2f, 2.6f, color);
    }
}

// --- Elements d'interface ----------------------------------------------------

// Pastille teintee : la couleur porte le statut, le texte le dit en toutes lettres.
void drawBadge(float x, float y, float width, const char* label, u32 color) {
    drawPill(x, y, width, 20, mixColor(color, kBgTop, 0.22f));
    char fitted[96];
    fitText(label, width - 24.0f, kSmall, fitted, sizeof(fitted));
    const float start = x + (width - (11.0f + textWidth(fitted, kSmall))) / 2.0f;
    drawDot(start + 3.0f, y + 10.0f, 3.0f, color);
    drawMiddle(fitted, start + 11.0f, y + 10.0f, kSmall, kText);
}

void drawLabelCentered(const char* label, float x, float y, float width, float height, float scale, u32 color) {
    char fitted[96];
    fitText(label, width - 8.0f, scale, fitted, sizeof(fitted));
    drawCentered(fitted, x + width / 2.0f, y + (height - lineHeight(scale)) / 2.0f, scale, color);
}

// Bouton principal (plein).
void drawButton(float x, float y, float width, float height, const char* label, bool enabled,
                u32 fill = kAccent) {
    fillRound(x, y + 2, width, height, kShadow);
    fillRound(x, y, width, height, enabled ? fill : kSurface2);
    drawLabelCentered(label, x, y, width, height, kSmall, enabled ? kWhite : kFaint);
}

// Bouton secondaire (contour).
void drawGhostButton(float x, float y, float width, float height, const char* label, u32 color = kText) {
    fillRound(x, y + 2, width, height, kShadow);
    fillRound(x, y, width, height, kBorder);
    fillRound(x + 1, y + 1, width - 2, height - 2, kSurface2, 6.0f);
    drawLabelCentered(label, x, y, width, height, kSmall, color);
}

// Puce de filtre : fond plein quand le filtre est actif.
void drawChip(float x, float width, bool active) {
    drawPill(x, kChipY, width, kChipHeight, active ? kAccent : kBorder);
    drawPill(x + 1, kChipY + 1, width - 2, kChipHeight - 2, active ? kAccentDim : kSurface);
}

struct Hint {
    const char* key;  // "A", "L R", "+" (croix directionnelle)...
    const char* label;
};

float hintKeyWidth(const Hint& hint) {
    if (std::strlen(hint.key) == 1) return 15.0f;
    return textWidth(hint.key, kSmall) + 9.0f;
}

// Legende des boutons de la console, repartie sur la largeur de l'ecran du haut.
void drawHintBar(const Hint* hints, int count) {
    float total = 0.0f;
    for (int i = 0; i < count; ++i) total += hintKeyWidth(hints[i]) + 4.0f + textWidth(L(hints[i].label), kSmall);
    float gap = count > 1 ? (384.0f - total) / static_cast<float>(count - 1) : 0.0f;
    gap = gap > 16.0f ? 16.0f : (gap < 4.0f ? 4.0f : gap);
    float x = 8.0f;
    constexpr float cy = 227.0f;
    for (int i = 0; i < count; ++i) {
        const Hint& hint = hints[i];
        const float keyWidth = hintKeyWidth(hint);
        const char* label = L(hint.label);
        const float labelWidth = textWidth(label, kSmall);
        if (x + keyWidth + 4.0f + labelWidth > 398.0f) break;
        if (std::strcmp(hint.key, "+") == 0) {
            drawRect(x + 5, cy - 7, 5, 15, kText);
            drawRect(x, cy - 2, 15, 5, kText);
        } else {
            if (std::strlen(hint.key) == 1) drawDot(x + 7.5f, cy, 7.5f, kText);
            else drawPill(x, cy - 7.5f, keyWidth, 15, kText);
            drawCentered(hint.key, x + keyWidth / 2.0f, cy - lineHeight(kSmall) / 2.0f, kSmall, kBar);
        }
        drawMiddle(label, x + keyWidth + 4.0f, cy, kSmall, kMuted);
        x += keyWidth + 4.0f + labelWidth + gap;
    }
}

void drawTile(float x, float y, float size, const char* id, const char* name) {
    fillRound(x, y, size, size, tileColor(id), size > 80.0f ? 10.0f : 6.0f);
    if (size > 80.0f) drawDot(x + size / 2.0f, y + size / 2.0f, size * 0.22f, mixColor(kWhite, tileColor(id), 0.18f));
    char letter[8];
    tileInitial(name, letter);
    const float scale = size > 80.0f ? kTitle : kBody;
    drawCentered(letter, x + size / 2.0f, y + (size - lineHeight(scale)) / 2.0f, scale, kWhite);
}

C2D_SpriteSheet loadTileIcon(const CatalogGame* game) {
    if (!game) return nullptr;
    const char* source = game->cover[0] ? game->cover :
                         game->screenshotCount > 0 ? game->screenshots[0] : nullptr;
    if (!source || !source[0]) return nullptr;
    // Avant : une image absente au premier essai restait absente jusqu'a l'eviction
    // du cache, meme une fois telechargee. On reessaie maintenant toutes les ~3 s.
    TileIconEntry* found = nullptr;
    for (TileIconEntry& candidate : gTileIconCache) {
        if (candidate.loaded && std::strcmp(candidate.source, source) == 0) {
            found = &candidate;
            break;
        }
    }
    if (found && (found->sheet || gFrame < found->nextRetryFrame)) return found->sheet;
    static unsigned lastLoadFrame = 0;
    if (lastLoadFrame == static_cast<unsigned>(gFrame)) return nullptr;
    lastLoadFrame = static_cast<unsigned>(gFrame);

    TileIconEntry& entry = found ? *found : gTileIconCache[gNextTileIconCacheEntry];
    if (!found) {
        if (entry.sheet) {
            if (gRetiredTileSheetCount >= kTileIconCacheSize) return nullptr;
            gRetiredTileSheets[gRetiredTileSheetCount++] = entry.sheet;
            entry.sheet = nullptr;
        }
        entry = TileIconEntry{};
        std::snprintf(entry.source, sizeof(entry.source), "%s", source);
        entry.loaded = true;
        gNextTileIconCacheEntry = (gNextTileIconCacheEntry + 1) % kTileIconCacheSize;
    }

    if (std::strncmp(source, "https://", 8) != 0) {
        const char* relative = source[0] == '/' ? source + 1 : source;
        char embeddedPath[320];
        std::snprintf(embeddedPath, sizeof(embeddedPath), "romfs:/%s", relative);
        entry.sheet = loadValidSpriteSheet(embeddedPath);
    }
    if (!entry.sheet) {
        u32 pathHash = 2166136261u;
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(source); *c; ++c)
            pathHash = (pathHash ^ *c) * 16777619u;
        char cachedPath[320];
        std::snprintf(cachedPath, sizeof(cachedPath),
                      "sdmc:/3ds/FlashGamesHub/screenshots/%s-0-%08lx.t3x",
                      game->id, static_cast<unsigned long>(pathHash));
        struct stat info{};
        if (stat(cachedPath, &info) == 0 && info.st_size > 0) {
            entry.sheet = loadValidSpriteSheet(cachedPath);
            if (!entry.sheet) std::remove(cachedPath);
        }
    }
    if (!entry.sheet) entry.nextRetryFrame = gFrame + 180;
    return entry.sheet;
}

void drawTileIcon(const CatalogGame* game, float x, float y, float size) {
    C2D_SpriteSheet sheet = loadTileIcon(game);
    if (!sheet) return;
    const C2D_Image image = C2D_SpriteSheetGetImage(sheet, 0);
    if (!image.subtex || !image.subtex->width || !image.subtex->height) return;
    const float scale = std::min(size / image.subtex->width, size / image.subtex->height);
    C2D_DrawImageAt(image, x + (size - image.subtex->width * scale) * 0.5f,
                    y + (size - image.subtex->height * scale) * 0.5f,
                    kDepth - gDepthOffset, nullptr, scale, scale);
}

void freeTileIconCache() {
    flushRetiredTileSheets();
    for (TileIconEntry& entry : gTileIconCache) {
        if (entry.sheet) C2D_SpriteSheetFree(entry.sheet);
        entry = TileIconEntry{};
    }
    gNextTileIconCacheEntry = 0;
}


// ---------------------------------------------------------------------------
// Ecran du haut
// ---------------------------------------------------------------------------

void drawTopHeader() {
    drawRect(0, 0, kTopWidth, 31, kBar);
    drawRect(0, 31, kTopWidth, 1, kBorder);
    drawLogo(9, 6, 19);
    drawBold("Flash Games Hub", 35, 15.5f - lineHeight(kBody) / 2.0f, kBody, kText);

    // Batterie (0 a 5), relue toutes les 2 s environ.
    static u8 battery = 5;
    static u8 charging = 0;
    static unsigned nextRead = 0;
    if (gFrame >= nextRead) {
        // Sans service PTM initialisé, l'appel ne doit jamais être tenté.
        if (gPowerReady) {
            PTMU_GetBatteryLevel(&battery);
            PTMU_GetBatteryChargeState(&charging);
        }
        nextRead = gFrame + 120;
    }
    drawRect(369, 10, 20, 11, kMuted);
    drawRect(389, 13, 2, 5, kMuted);
    drawRect(370, 11, 18, 9, kBar);
    drawRect(371, 12, 16.0f * (battery > 5 ? 5 : battery) / 5.0f, 7,
             charging ? kInfo : (battery <= 1 ? kBad : kOk));
    // Signal Wi-Fi (0 a 3).
    const u8 wifi = osGetWifiStrength();
    for (int i = 0; i < 3; ++i)
        drawRect(352.0f + i * 4.0f, 18.0f - i * 3.0f, 3, 3.0f + i * 3.0f, i < wifi ? kText : kBorder);
    char clock[8] = "";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* t = std::localtime(&now))
        std::snprintf(clock, sizeof(clock), "%02d:%02d", t->tm_hour, t->tm_min);
    drawRight(clock, 345, 15.5f - lineHeight(kSmall) / 2.0f, kSmall, kText);

    const char* label = "";
    u32 color = kFaint;
    connectionStatus(&label, &color);
    const float right = 336.0f - textWidth(clock, kSmall);
    char fitted[64];
    fitText(label, right - 190.0f, kSmall, fitted, sizeof(fitted));
    const float width = textWidth(fitted, kSmall);
    drawMiddle(fitted, right - width, 15.5f, kSmall, kMuted);
    drawDot(right - width - 7.0f, 16.0f, 3.2f, color);
}

void drawTopFooter(const Hint* hints, int count) {
    drawRect(0, 214, kTopWidth, 26, kBar);
    drawRect(0, 214, kTopWidth, 1, kBorder);
    const GamePackageState packageState = getGamePackageState();
    if (packageState == GamePackageState::Downloading) {
        const float fill = 400.0f * (gProgressAnim > 1.0f ? 1.0f : gProgressAnim);
        drawRect(0, 213, kTopWidth, 3, kSurface2);
        if (fill > 0.5f) drawRect(0, 213, fill, 3, kAccentText);
    }
    if (packageState == GamePackageState::Downloading ||
        packageState == GamePackageState::Verifying ||
        packageState == GamePackageState::Installing) {
        char status[160];
        if (packageState == GamePackageState::Verifying) {
            std::snprintf(status, sizeof(status), "%s", L("Vérification SHA-256..."));
        } else if (packageState == GamePackageState::Installing) {
            std::snprintf(status, sizeof(status), "%s", L("Installation en cours..."));
        } else {
            char speed[24];
            char remaining[32];
            u64 downloaded = 0;
            u64 total = 0;
            getGamePackageProgress(&downloaded, &total);
            formatSize(gDownloadBytesPerSecond, speed, sizeof(speed));
            formatDuration(gEstimatedSecondsRemaining, remaining, sizeof(remaining));
            const unsigned percent = total ? static_cast<unsigned>(downloaded * 100 / total) : 0u;
            if (gDownloadBytesPerSecond > 0) {
                std::snprintf(status, sizeof(status), L("Téléchargement %u %% · %s/s · reste %s"),
                              percent, speed, remaining);
            } else {
                std::snprintf(status, sizeof(status), "%u %% · %s", percent, L("Calcul du débit..."));
            }
        }
        drawSpinner(12, 227);
        drawFitted(status, 40, 227 - lineHeight(kSmall) / 2.0f, 352, kSmall, kText);
        return;
    }
    drawHintBar(hints, count);
}

void drawTopMessage(const char* title, const char* message) {
    drawLogo(kTopWidth / 2.0f - 20, 52, 40);
    drawCentered(title, kTopWidth / 2.0f, 106, kTitle, kText);
    WrappedText wrapped{};
    wrapText(message, 330.0f, kSmall, 2, &wrapped);
    for (int i = 0; i < wrapped.count; ++i)
        drawCentered(wrapped.lines[i], kTopWidth / 2.0f, 136.0f + i * 17.0f, kSmall, kMuted);
}

void formatGameDetails(const CatalogGame& game, const char* format, float x, float y) {
    char values[3][32] = {"", "", ""};
    if (game.version[0]) std::snprintf(values[0], sizeof(values[0]), "v%s", game.version);
    std::snprintf(values[1], sizeof(values[1]), ".%s", format);
    const u32 bytes = std::strcmp(format, "cia") == 0 ? game.ciaSizeBytes : game.sizeBytes;
    if (bytes > 0) formatSize(bytes, values[2], sizeof(values[2]));
    for (const auto& value : values) {
        if (!value[0]) continue;
        const float width = textWidth(value, kSmall) + 16.0f;
        if (x + width > 392.0f) break;
        drawPill(x, y, width, 19, kSurface2);
        drawMiddle(value, x + 8, y + 9.5f, kSmall, kText);
        x += width + 6.0f;
    }
}

void drawGameDetail(const CatalogGame& game) {
    constexpr float tile = 112.0f;
    const float enterOffset = (1.0f - gPreviewAnim) * 14.0f;
    const float tileX = 14.0f + enterOffset;
    drawTile(tileX, 42, tile, game.id, game.name);
    drawTileIcon(&game, tileX, 42, tile);
    drawBadge(tileX, 162, tile, statusText(game.status), statusColor(game.status));
    if (isFavorite(game.id)) {
        const float width = textWidth(L("Favori"), kSmall) + 16.0f;
        const float x = tileX + (tile - width) / 2.0f;
        drawStar(x + 5, 196, 6.0f, kGold);
        drawMiddle(L("Favori"), x + 16, 196, kSmall, kGold);
    }

    const float columnX = 138.0f + enterOffset;
    constexpr float columnWidth = 248.0f;
    drawFitted(game.name[0] ? game.name : game.id, columnX, 40, columnWidth, kTitle, kText, true);

    char meta[160];
    if (game.developer[0] && game.genre[0]) {
        std::snprintf(meta, sizeof(meta), "%s  ·  %s", game.developer, localizedGenre(game.genre));
    } else if (game.developer[0]) std::snprintf(meta, sizeof(meta), "%s", game.developer);
    else if (game.genre[0]) std::snprintf(meta, sizeof(meta), "%s", localizedGenre(game.genre));
    else std::snprintf(meta, sizeof(meta), "%s", L("Aucune information"));
    drawFitted(meta, columnX, 64, columnWidth, kSmall, kAccentText);

    const char* description = gLang != 0 && game.descriptionEn[0] ? game.descriptionEn : game.description;
    if (description[0]) {
        const int lines = gLargeText ? 3 : 4;
        const float step = lineHeight(kSmall) + 2.0f;
        drawWrapped(cachedWrap(gTopDescriptionWrap, description, columnWidth, kSmall, lines),
                    columnX, 84, step, kSmall, kMuted);
    } else {
        drawText(L("Aucune description."), columnX, 84, kSmall, kFaint);
    }

    // Compatibilite : la console utilisee est mise en avant.
    const char* models[2] = {"3DS", "New 3DS"};
    const char* values[2] = {game.compatibility3ds, game.compatibilityNew3ds};
    for (int i = 0; i < 2; ++i) {
        const float y = 150.0f + i * 16.0f;
        const bool current = gConsoleModelKnown && gIsNew3DS == (i == 1);
        char line[64];
        std::snprintf(line, sizeof(line), "%s : %s", models[i], compatibilityText(values[i]));
        drawDot(columnX + 3.5f, y + lineHeight(kSmall) / 2.0f, 3.2f, compatibilityColor(values[i]));
        drawText(line, columnX + 12, y, kSmall, current ? kText : kFaint);
    }
    formatGameDetails(game, selectedStoreFormat(&game), columnX, 188);
}

void drawGroupDetail(std::size_t position) {
    std::size_t members[kMaxGroup];
    const std::size_t count = groupMembers(position, members, kMaxGroup);
    if (count == 0) return;
    const CatalogGame& first = gCatalog.games[members[0]];
    const bool mixed = gGroupMixed[position];
    char title[96];
    seriesKey(first, title, sizeof(title));

    const float enterOffset = (1.0f - gPreviewAnim) * 14.0f;
    const float tileX = 14.0f + enterOffset;
    drawTile(tileX, 42, 112.0f, first.id, title);
    drawTileIcon(&first, tileX, 42, 112.0f);
    drawBadge(tileX, 162, 112.0f, mixed ? L("Divers") : statusText(first.status),
              mixed ? kInfo : statusColor(first.status));

    const float columnX = 138.0f + enterOffset;
    drawFitted(title, columnX, 40, 248, kTitle, kText, true);
    char meta[160];
    std::snprintf(meta, sizeof(meta), "%s (%u)%s%s", L("Épisodes"), static_cast<unsigned>(gGroupCount[position]),
                  first.genre[0] ? "  ·  " : "", localizedGenre(first.genre));
    drawFitted(meta, columnX, 64, 248, kSmall, kAccentText);

    const std::size_t shown = count > kEpisodeSlots ? kEpisodeSlots - 1 : count;
    if (count > shown) {
        char more[32];
        std::snprintf(more, sizeof(more), L("+ %u autres"), static_cast<unsigned>(count - shown));
        drawText(more, columnX + 6, 86.0f + static_cast<float>(shown) * 21.0f + 2.0f, kSmall, kMuted);
    }
    for (std::size_t i = 0; i < shown; ++i) {
        const CatalogGame& game = gCatalog.games[members[i]];
        const float y = 86.0f + static_cast<float>(i) * 21.0f;
        fillRound(columnX, y, 248, 19, kSurface, 5.0f);
        drawDot(columnX + 9, y + 9.5f, 3.2f, statusColor(game.status));
        const char* status = statusText(game.status);
        char fitted[96];
        fitText(game.name[0] ? game.name : game.id, 214.0f - textWidth(status, kSmall), kSmall, fitted, sizeof(fitted));
        drawMiddle(fitted, columnX + 18, y + 9.5f, kSmall, kText);
        drawRight(status, columnX + 241, y + 9.5f - lineHeight(kSmall) / 2.0f, kSmall, kMuted);
    }
}

// Fiche ouverte : la capture d'ecran occupe tout le haut.
void drawTopScreenshot(const CatalogGame& game) {
    const bool several = game.screenshotCount > 1;
    drawFitted(game.name, 14, 38, several ? 290.0f : 372.0f, kTitle, kText, true);
    if (several) {
        char countLabel[16];
        std::snprintf(countLabel, sizeof(countLabel), "%u / %u", static_cast<unsigned>(gStoreScreenshotIndex + 1),
                      static_cast<unsigned>(game.screenshotCount));
        drawPill(314, 40, 72, 19, kSurface2);
        drawChevron(323, 49.5f, -1, kText);
        drawChevron(377, 49.5f, 1, kText);
        drawCentered(countLabel, 350, 49.5f - lineHeight(kSmall) / 2.0f, kSmall, kText);
    }
    fillRound(14, 63, 372, 146, kSurface, 10.0f);
    if (gStoreScreenshotSheet) {
        const C2D_Image image = C2D_SpriteSheetGetImage(gStoreScreenshotSheet, 0);
        if (image.subtex && image.subtex->width && image.subtex->height) {
            const float scale = std::min(364.0f / image.subtex->width, 138.0f / image.subtex->height);
            C2D_DrawImageAt(image, std::floor(200.0f - image.subtex->width * scale * 0.5f + 0.5f),
                            std::floor(67.0f + (138.0f - image.subtex->height * scale) * 0.5f + 0.5f),
                            kDepth, nullptr, scale, scale);
        }
    } else if (game.screenshotCount == 0 && !game.cover[0]) {
        drawCentered(L("Aucune capture publiée"), 200, 128, kBody, kMuted);
    } else if (gScreenshotLoading) {
        drawSpinner(191, 122);
        drawCentered(L("Chargement de la capture..."), 200, 140, kSmall, kMuted);
    } else if (gScreenshotPaused) {
        drawCentered(L("Captures en pause pendant le téléchargement"), 200, 128, kSmall, kMuted);
    } else {
        drawCentered(L("Capture indisponible"), 200, 128, kBody, kMuted);
    }
}

void drawTopStore() {
    if (!gCatalogLoaded || gCatalog.count == 0) {
        if (gDownloading) {
            drawTopMessage(L("Chargement du catalogue"), L("Connexion en cours..."));
            drawSpinner(191, 180);
        }
        else if (getCatalogUpdateState() == CatalogUpdateState::CatalogTooLarge)
            drawTopMessage(L("Catalogue indisponible"), L("Le catalogue dépasse la limite de taille."));
        else if (getCatalogUpdateState() == CatalogUpdateState::InvalidCatalog)
            drawTopMessage(L("Catalogue indisponible"), L("Le catalogue reçu est invalide."));
        else if (getCatalogUpdateState() == CatalogUpdateState::InvalidSignature)
            drawTopMessage(L("Catalogue indisponible"), L("Signature du catalogue invalide."));
        else if (getCatalogUpdateState() == CatalogUpdateState::RollbackRejected)
            drawTopMessage(L("Catalogue indisponible"), L("Le catalogue distant est plus ancien; cache conservé."));
        else drawTopMessage(L("Catalogue indisponible"), L("Vérifiez la connexion Wi-Fi, puis actualisez."));
        if (!gDownloading && gCatalogDiagnostic[0])
            drawCentered(gCatalogDiagnostic, kTopWidth / 2.0f, 180, kSmall, kWarn);
        return;
    }
    const CatalogGame* game = activeStoreGame();
    if (!game) {
        drawTopMessage(L("Aucun résultat"), L("Aucun jeu ne correspond à la recherche ou aux filtres."));
        return;
    }
    if (gStoreDetailOpen) drawTopScreenshot(*game);
    else if (gGroupCount[gStoreSel] > 1) drawGroupDetail(gStoreSel);
    else drawGameDetail(*game);
}

void drawStatTile(float x, float y, float width, const char* key, const char* value, u32 valueColor = kText) {
    fillRound(x, y, width, 44, kSurface);
    drawFitted(key, x + 9, y + 4, width - 14, kSmall, kFaint);
    drawFitted(value, x + 9, y + 22, width - 14, kBody, valueColor);
}

void drawTopLibrary() {
    if (!gInstalledGamesLoaded || gInstalledGames.count == 0 || gLibrarySel >= gInstalledGames.count) {
        drawTopMessage(L("Aucun jeu installé"), L("Les jeux installés apparaîtront ici."));
        return;
    }
    const InstalledGame& installed = gInstalledGames.games[gLibrarySel];
    const CatalogGame* current = nullptr;
    const bool update = findGameUpdate(gLibrarySel, &current);
    const char* displayName = current && current->name[0] ? current->name : installed.id;

    drawTile(14, 42, 112, installed.id, displayName);
    drawTileIcon(current, 14, 42, 112);
    drawBadge(14, 162, 112, update ? L("Mise à jour") : L("À jour"), update ? kAccentText : kOk);

    drawFitted(displayName, 138, 40, 248, kTitle, kText, true);
    if (current && current->genre[0]) drawFitted(localizedGenre(current->genre), 138, 64, 248, kSmall, kAccentText);

    char size[24];
    if (installed.sizeBytes > 0) formatSize(installed.sizeBytes, size, sizeof(size));
    else std::snprintf(size, sizeof(size), "-");
    char played[24];
    std::snprintf(played, sizeof(played), "%s", L("Jamais"));
    if (installed.lastPlayed) {
        const std::time_t stamp = static_cast<std::time_t>(installed.lastPlayed);
        if (const std::tm* date = std::localtime(&stamp))
            std::snprintf(played, sizeof(played), "%02d/%02d/%04d", gLang != 1 ? date->tm_mday : date->tm_mon + 1,
                          gLang != 1 ? date->tm_mon + 1 : date->tm_mday, date->tm_year + 1900);
        // Dates recentes en clair.
        const long days = static_cast<long>(std::time(nullptr) / 86400) - static_cast<long>(stamp / 86400);
        if (days == 0) std::snprintf(played, sizeof(played), "%s", L("Aujourd'hui"));
        else if (days == 1) std::snprintf(played, sizeof(played), "%s", L("Hier"));
        else if (days > 1 && days < 30)
            std::snprintf(played, sizeof(played), L("Il y a %ld j"), days);
    }
    drawStatTile(138, 86, 120, L("Installée"), installed.version);
    drawStatTile(266, 86, 120, L("Catalogue"), current && current->version[0] ? current->version : L("Inconnue"),
                 update ? kAccentText : kText);
    drawStatTile(138, 138, 120, L("Taille"), size);
    drawStatTile(266, 138, 120, L("Dernière partie"), played);
    if (isFavorite(installed.id)) {
        drawStar(143, 197, 6.0f, kGold);
        drawMiddle(L("Favori"), 154, 197, kSmall, kGold);
    }
}

void drawTopUpdates() {
    fillRound(14, 40, 264, 168, kSurface, 10.0f);
    drawText("Flash Games Hub", 26, 46, kSmall, kFaint);
    char version[32];
    std::snprintf(version, sizeof(version), "v%s", kHubVersion);
    drawBold(version, 26, 63, kTitle, kText);

    const char* status = "";
    u32 color = kMuted;
    hubStatus(&status, &color);
    drawPill(26, 89, 240, 20, mixColor(color, kSurface, 0.22f));
    drawDot(37, 99, 3.2f, color);
    drawFitted(status, 45, 99 - lineHeight(kSmall) / 2.0f, 214, kSmall, kText);

    float y = 115.0f;
    if (gHubManifestLoaded && gHubManifest.published) {
        char line[96];
        std::snprintf(line, sizeof(line), L("Dernière version  %s"), gHubManifest.latestVersion);
        drawFitted(line, 26, y, 244, kSmall, kText);
        std::snprintf(line, sizeof(line), L("Minimum requis  %s"), gHubManifest.minimumSupportedVersion);
        drawFitted(line, 26, y + 16, 244, kSmall, kFaint);
        y += 36.0f;
    }
    if (gHubManifestLoaded && gHubManifest.releaseNotes[0]) {
        const float step = lineHeight(kSmall) + 1.0f;
        drawWrapped(cachedWrap(gNotesWrap, gHubManifest.releaseNotes, 240, kSmall, gLargeText ? 2 : 3),
                    26, y, step, kSmall, kMuted);
    } else if (!gHubManifestLoaded) {
        drawWrapped(cachedWrap(gNotesWrap, L("Connectez-vous pour vérifier les versions."), 240, kSmall, 3),
                    26, y, lineHeight(kSmall) + 1.0f, kSmall, kMuted);
    }

    fillRound(286, 40, 100, 168, kSurface, 10.0f);
    drawCentered(L("Jeux"), 336, 46, kSmall, kFaint);
    if (!gInstalledGamesLoaded) {
        drawCentered("-", 336, 98, kTitle, kFaint);
        drawCentered(L("Aucune donnée"), 336, 140, kSmall, kMuted);
        return;
    }
    const std::size_t updates = countGameUpdates();
    drawDot(336, 104, 29, updates ? kAccent : mixColor(kOk, kSurface, 0.25f));
    if (updates) {
        char number[16];
        std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(updates));
        drawCentered(number, 336, 104 - lineHeight(kTitle) / 2.0f, kTitle, kWhite);
        drawCentered(updates > 1 ? L("mises à jour") : L("mise à jour"), 336, 146, kSmall, kText);
        drawCentered(updates > 1 ? L("disponibles") : L("disponible"), 336, 162, kSmall, kMuted);
    } else {
        drawCheck(336, 104, 11, kOk);
        drawCentered(L("À jour"), 336, 146, kSmall, kText);
    }
}

void drawTopStorage() {
    if (!gStorageAvailable) {
        drawTopMessage(L("Carte SD indisponible"), L("Insérez une carte SD pour voir l'espace disponible."));
        return;
    }
    fillRound(14, 40, 372, 168, kSurface, 10.0f);
    drawText(L("CARTE SD"), 28, 46, kSmall, kFaint);

    char value[32];
    formatSize(gStorageFreeBytes, value, sizeof(value));
    drawBold(value, 28, 66, kTitle, kText);
    drawText(L("libres"), 34 + textWidth(value, kTitle), 69, kBody, kMuted);

    const u64 used = gStorageTotalBytes > gStorageFreeBytes ? gStorageTotalBytes - gStorageFreeBytes : 0;
    const unsigned percent = gStorageTotalBytes ? static_cast<unsigned>(used * 100 / gStorageTotalBytes) : 0;
    const float ratio = gStorageTotalBytes ? static_cast<float>(used) / static_cast<float>(gStorageTotalBytes) : 0.0f;
    drawPill(28, 96, 344, 14, kSurface2);
    if (ratio > 0.0f) {
        float fill = 344.0f * ratio;
        if (fill < 14.0f) fill = 14.0f;
        // Barre segmentée : jeux (accent), cache (bleu), reste de la carte (gris).
        drawPill(28, 96, fill, 14, kOther);
        if (gStorageTotalBytes) {
            auto segment = [&](u64 bytes) {
                float w = 344.0f * static_cast<float>(bytes) / static_cast<float>(gStorageTotalBytes);
                if (bytes > 0 && w < 14.0f) w = 14.0f;
                return w > fill ? fill : w;
            };
            const float cacheEnd = segment(gCachedInstalledBytes + gCachedCatalogDataBytes);
            const float gamesEnd = segment(gCachedInstalledBytes);
            if (cacheEnd > 0.0f) drawPill(28, 96, cacheEnd, 14, kInfo);
            if (gamesEnd > 0.0f) drawPill(28, 96, gamesEnd, 14, kAccent);
        }
    }

    char usedText[32];
    char totalText[32];
    char line[64];
    formatSize(used, usedText, sizeof(usedText));
    formatSize(gStorageTotalBytes, totalText, sizeof(totalText));
    std::snprintf(line, sizeof(line), L("%s utilisés (%u %%)"), usedText, percent);
    drawText(line, 28, 116, kSmall, percent >= 90 ? kBad : (percent >= 75 ? kWarn : kMuted));
    std::snprintf(line, sizeof(line), L("Total %s"), totalText);
    drawRight(line, 372, 116, kSmall, kMuted);
    drawRect(28, 142, 344, 1, kBorder);

    const u64 known = gCachedInstalledBytes + gCachedCatalogDataBytes;
    const u64 otherBytes = used > known ? used - known : 0;
    const char* names[3] = {L("Jeux"), L("Cache"), L("Autre")};
    const u64 sizes[3] = {gCachedInstalledBytes, gCachedCatalogDataBytes, otherBytes};
    const u32 colors[3] = {kAccent, kInfo, kOther};
    for (int i = 0; i < 3; ++i) {
        const float lx = 28.0f + static_cast<float>(i) * 118.0f;
        char sizeText[24];
        formatSize(sizes[i], sizeText, sizeof(sizeText));
        drawDot(lx + 4.0f, 158.0f, 4.0f, colors[i]);
        drawMiddle(names[i], lx + 13.0f, 158.0f, kSmall, kMuted);
        drawBold(sizeText, lx + 13.0f, 170.0f, kBody, kText);
    }
}

struct SettingInfo {
    const char* title;
    const char* help;
};
constexpr SettingInfo kSettingInfo[kSettingsCount] = {
    {"Langue", "Choisissez la langue de l'interface."},
    {"Page de démarrage", "Page affichée au lancement de l'application."},
    {"Vérification auto", "Cherche les nouveautés à chaque démarrage."},
    {"Veille des écrans", "Éteint les écrans pendant un téléchargement."},
    {"Réinitialiser les réglages", "Remet tout par défaut, sauf la langue."},
    {"Couleur du thème", "Change la couleur d'accent de l'application."},
    {"Couleur du fond", "Change la couleur du fond et des cartes."},
    {"Contraste élevé", "Rend les textes secondaires plus lisibles."},
    {"Texte agrandi", "Agrandit les textes de l'interface."},
    {"Animations", "Glissements et transitions de l'interface."},
    {"Format par défaut", "Format proposé pour les nouveaux jeux."},
    {"Tri boutique", "Ordre des jeux dans la boutique."},
    {"Jeux affichés", "Jouables : masque les jeux non installables ici."},
};

int settingCategory(int row) {
    int category = 0;
    while (category + 1 < kCategoryCount && row >= kCategoryFirst[category + 1]) ++category;
    return category;
}

const char* settingValue(int row) {
    switch (row) {
        case kSetLanguage: {
            static const char* const names[4] = {"Français", "English", "Italiano", "Español"};
            return names[gLang >= 0 && gLang < 4 ? gLang : 0];
        }
        case kSetStartPage: return gPrefs.startOnLibrary ? L("Jeux") : L("Boutique");
        case kSetAutoCheck: return gAutoCheckUpdates ? L("Activée") : L("Désactivée");
        case kSetScreenSaver: {
            static const char* const delays[kScreenSaverCount] = {"", "30 s", "1 min", "3 min"};
            return gPrefs.screenSaver == 0 ? L("Désactivée") : delays[gPrefs.screenSaver];
        }
        case kSetTheme: return L(kThemes[gPrefs.theme].name);
        case kSetBackground: return L(kBackgrounds[gPrefs.background].name);
        case kSetContrast: return gHighContrast ? L("Activée") : L("Désactivée");
        case kSetLargeText: return gLargeText ? L("Activée") : L("Désactivée");
        case kSetAnimations: return gPrefs.animations ? L("Activée") : L("Désactivée");
        case kSetFormat: return gDefaultCiaFormat ? ".cia" : ".3dsx";
        case kSetSort:
            return gStoreSortMode == 1 ? L("Nom") : gStoreSortMode == 2 ? L("Taille") :
                   gStoreSortMode == 3 ? L("Date") : L("Statut");
        case kSetPlayableOnly: return gPrefs.playableOnly ? L("Jouables") : L("Tous");
        default: return "";
    }
}

void drawTopSettings() {
    const SettingInfo& info = kSettingInfo[gSettingsSel];
    fillRound(14, 40, 372, 168, kSurface, 10.0f);
    drawText(L(kCategoryLabels[settingCategory(gSettingsSel)]), 28, 46, kSmall, kFaint);
    drawFitted(L(info.title), 28, 68, 344, kTitle, kText, true);
    drawWrapped(cachedWrap(gHelpWrap, L(info.help), 344, kSmall, 3), 28, 96, lineHeight(kSmall) + 3.0f,
                kSmall, kMuted);
    const char* value = settingValue(gSettingsSel);
    if (value[0]) {
        drawPill(28, 142, textWidth(value, kBody) + 28.0f, 24, kAccentDim);
        drawMiddle(value, 42, 154, kBody, kText);
    }
    char line[64];
    std::snprintf(line, sizeof(line), "Flash Games Hub  v%s%s", kHubVersion,
                  !gConsoleModelKnown ? "" : gIsNew3DS ? "  ·  New 3DS" : "  ·  3DS");
    drawText(line, 28, 184, kSmall, kFaint);
}

void drawTopScreen() {
    C2D_TargetClear(gTop, kBg);
    C2D_SceneBegin(gTop);
    C2D_DrawRectangle(0, 0, kDepth, kTopWidth, kScreenHeight, kBgTop, kBgTop, kBgBottom, kBgBottom);
    drawTopHeader();

    switch (gCurrentPage) {
        case kPageStore: {
            drawTopStore();
            if (gStoreDetailOpen) {
                const CatalogGame* active = activeStoreGame();
                const bool dual = storeGameCanChooseFormat(active);
                const Hint hints[] = {{"A", "Télécharger"}, {"B", "Retour"}, {"X", "File"},
                                      {dual ? "Y" : "SELECT", dual ? "Format" : "Favori"}};
                drawTopFooter(hints, 4);
            } else {
                const Hint hints[] = {{"A", "Ouvrir"}, {"X", "Chercher"}, {"Y", "Genre"},
                                      {"SELECT", "Favoris"}};
                drawTopFooter(hints, 4);
            }
            break;
        }
        case kPageLibrary: {
            drawTopLibrary();
            Hint hints[4];
            int count = 0;
            hints[count++] = {"A", "Lancer"};
            if (findGameUpdate(gLibrarySel, nullptr)) hints[count++] = {"X", "Màj"};
            hints[count++] = {"Y", "Favori"};
            hints[count++] = {"SELECT", "Désinstaller"};
            drawTopFooter(hints, count);
            break;
        }
        case kPageUpdates: {
            drawTopUpdates();
            if (hubUpdateAvailable()) {
                const Hint hints[] = {{"A", "Màj Hub"}, {"X", "Actualiser"}, {"Y", "Tout màj"}, {"L R", "Onglets"}};
                drawTopFooter(hints, 4);
            } else {
                const Hint hints[] = {{"A", firstGameUpdate(nullptr, nullptr) ? "Màj Jeux" : "Actualiser"},
                                      {"L R", "Onglets"}, {"START", "Quitter"}};
                drawTopFooter(hints, 3);
            }
            break;
        }
        case kPageSettings: {
            drawTopSettings();
            const Hint hints[] = {{"+", "Choisir"}, {"A", "Modifier"}, {"L R", "Onglets"}, {"START", "Quitter"}};
            drawTopFooter(hints, 4);
            break;
        }
        default: {
            drawTopStorage();
            const Hint hints[] = {{"A", "Vider le cache"}, {"L R", "Onglets"}, {"START", "Quitter"}};
            drawTopFooter(hints, 3);
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Ecran du bas
// ---------------------------------------------------------------------------

void drawTabBar() {
    drawRect(0, 0, kBottomWidth, kTabBarHeight, kBar);
    drawRect(0, kTabBarHeight, kBottomWidth, 1, kBorder);
    drawPill(gTabIndicator + 12.0f, 3.0f, kTabWidth - 24.0f, 19.0f, kAccentDim);
    drawRect(gTabIndicator + 14.0f, kTabBarHeight - 2.0f, kTabWidth - 28.0f, 2, kAccentText);
    for (int i = 0; i < kPageCount; ++i) {
        const float x = static_cast<float>(i) * kTabWidth;
        const bool active = i == gCurrentPage;
        drawTabIcon(i, x + kTabWidth / 2.0f, 12.5f, active ? kText : kFaint, active ? kAccentDim : kBar);
        drawCentered(L(kTabLabels[i]), x + kTabWidth / 2.0f, 29.0f - lineHeight(kSmall) / 2.0f, kSmall,
                     active ? kText : kMuted);
    }
    const unsigned pending = static_cast<unsigned>(countGameUpdates()) + (hubUpdateAvailable() ? 1u : 0u);
    if (pending > 0) {
        const float bx = 2.0f * kTabWidth + kTabWidth - 16.0f;
        drawDot(bx, 9.0f, 7.0f, kBad);
        char count[8];
        std::snprintf(count, sizeof(count), "%u", pending > 9 ? 9u : pending);
        drawCentered(count, bx, 9.0f - lineHeight(kSmall) / 2.0f, kSmall, kWhite);
    }
}

// Vrai quand le bas de l'ecran peut accueillir des boutons (ni message, ni transfert).
bool footerIsIdle() {
    const GamePackageState state = getGamePackageState();
    return gToastFrames == 0 && !gDownloading && state != GamePackageState::Downloading &&
           state != GamePackageState::Verifying && state != GamePackageState::Installing;
}

void drawBusyBar() {
    drawPill(8, 232, 304, 5, kSurface2);
    constexpr float segment = 80.0f;
    const float position = std::fmod(static_cast<float>(gFrame) * 4.0f, 304.0f + segment) - segment;
    const float from = position < 0.0f ? 0.0f : position;
    const float to = position + segment > 304.0f ? 304.0f : position + segment;
    if (to - from > 5.0f) drawPill(8 + from, 232, to - from, 5, kAccentText);
}

void drawBottomFooter(const char* idleText) {
    drawRect(0, kFooterY, kBottomWidth, kScreenHeight - kFooterY, kBar);
    drawRect(0, kFooterY, kBottomWidth, 1, kBorder);
    const GamePackageState packageState = getGamePackageState();
    const bool packageDownloading = packageState == GamePackageState::Downloading;
    if (gToastFrames > 0) {
        char fitted[128];
        fitText(gToast, 280.0f, kSmall, fitted, sizeof(fitted));
        const float pillW = textWidth(fitted, kSmall) + 30.0f;
        // Apparition en glissant, disparition en fondu.
        const float fade = gToastFrames < 24 ? static_cast<float>(gToastFrames) / 24.0f : 1.0f;
        const float rise = gPrefs.animations && gToastFrames > 138 ? static_cast<float>(gToastFrames - 138) : 0.0f;
        drawPill(8, 213 + rise, pillW, 22, mixColor(kAccentDim, kBar, fade));
        drawDot(19, 224 + rise, 3.2f, mixColor(kAccentText, kBar, fade));
        drawMiddle(fitted, 27, 224 + rise, kSmall, mixColor(kText, kBar, fade));
    } else if (packageState == GamePackageState::Verifying) {
        drawText(L("Vérification SHA-256..."), 10, 212, kSmall, kText);
        drawBusyBar();
    } else if (packageState == GamePackageState::Installing) {
        drawText(L("Installation CIA..."), 10, 212, kSmall, kText);
        drawBusyBar();
    } else if (packageDownloading) {
        u64 downloaded = 0;
        u64 total = 0;
        getGamePackageProgress(&downloaded, &total);
        const u64 boundedDownloaded = total && downloaded > total ? total : downloaded;
        const unsigned percent = total ? static_cast<unsigned>((boundedDownloaded * 100) / total) : 0;
        char progress[160];
        char speed[24];
        char remaining[32];
        formatSize(gDownloadBytesPerSecond, speed, sizeof(speed));
        formatDuration(gEstimatedSecondsRemaining, remaining, sizeof(remaining));
        char estimate[40];
        if (gDownloadBytesPerSecond > 0 && gEstimatedSecondsRemaining > 0) {
            std::snprintf(estimate, sizeof(estimate), L("Reste %s"), remaining);
        } else {
            std::snprintf(estimate, sizeof(estimate), "%s", L("Calcul du débit..."));
        }
        if (gCurrentPage == kPageUpdates) {
            std::snprintf(progress, sizeof(progress), "%u %% · %s", percent, L("B : annuler"));
        } else if (gDownloadBytesPerSecond > 0) {
            std::snprintf(progress, sizeof(progress), "%u %% · %s/s · %s", percent, speed, estimate);
        } else {
            std::snprintf(progress, sizeof(progress), "%u %% · %s", percent, estimate);
        }
        drawFitted(progress, 10, 212, kCancelX - 18.0f, kSmall, kText);
        // Bouton d'annulation toujours accessible au toucher (le .part est conservé).
        drawPill(kCancelX, kCancelY, kCancelW, kCancelH, kSurface2);
        drawLabelCentered(L("Annuler"), kCancelX, kCancelY, kCancelW, kCancelH, kSmall, kText);
        drawPill(8, 233, 304, 5, kSurface2);
        if (gProgressAnim > 0.005f) {
            float fill = 304.0f * gProgressAnim;
            if (fill < 6.0f) fill = 6.0f;
            drawPill(8, 233, fill, 5, kAccentText);
        }
    } else if (gDownloading) {
        drawSpinner(16, 224);
        drawMiddle(L("Synchronisation..."), 44, 224, kSmall, kMuted);
    } else if (idleText) {
        drawMiddle(idleText, 10, 224, kSmall, kMuted);
    }
}

void drawScrollbar(float top, float height, std::size_t count, std::size_t rows, float scrollAnim) {
    if (count <= rows) return;
    drawPill(311, top, 4, height, kSurface2);
    float thumb = height * static_cast<float>(rows) / static_cast<float>(count);
    if (thumb < 14.0f) thumb = 14.0f;
    float ratio = scrollAnim / static_cast<float>(count - rows);
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 1.0f) ratio = 1.0f;
    drawPill(311, top + (height - thumb) * ratio, 4, thumb, kFaint);
}

void drawPanelMessage(const char* title, const char* message) {
    fillRound(6, 71, 308, 133, kSurface, 10.0f);
    drawCentered(title, 160, 82, kTitle, kText);
    WrappedText wrapped{};
    wrapText(message, 280.0f, kSmall, 3, &wrapped);
    for (int i = 0; i < wrapped.count; ++i)
        drawCentered(wrapped.lines[i], 160, 110 + i * 17, kSmall, kMuted);
}

void drawBottomStoreDetail() {
    const CatalogGame* game = activeStoreGame();
    if (!game) {
        drawBottomFooter(nullptr);
        return;
    }
    fillRound(6, 43, 308, 123, kSurface, 10.0f);
    drawFitted(game->name, 16, 46, 254, kBody, kText, true);
    drawFavoriteMarker(294, 56, isFavorite(game->id), kSurface);
    drawDot(20, 73, 3.2f, statusColor(game->status));
    {
        const InstalledGame* owned = findInstalledGame(game->id);
        const char* shownFormat = owned && owned->format[0] ? owned->format : selectedStoreFormat(game);
        const u32 bytes = std::strcmp(shownFormat, "cia") == 0 ? game->ciaSizeBytes : game->sizeBytes;
        char size[24] = "";
        if (bytes > 0) formatSize(bytes, size, sizeof(size));
        char line[128];
        std::snprintf(line, sizeof(line), "%s%s%s%s%s", statusText(game->status),
                      game->version[0] ? "  ·  v" : "", game->version, size[0] ? "  ·  " : "", size);
        drawFitted(line, 28, 73 - lineHeight(kSmall) / 2.0f, 276, kSmall, kMuted);
    }

    std::size_t members[kMaxGroup]{};
    const std::size_t count = gStoreSel < gFilteredCount ? groupMembers(gStoreSel, members, kMaxGroup) : 0;
    float descriptionY = 84.0f;
    if (count > 1) {
        const std::size_t start = episodeWindowStart(members, count);
        for (std::size_t slot = 0; slot < kEpisodeSlots && start + slot < count; ++slot) {
            const std::size_t i = start + slot;
            const float x = kEpisodeX + static_cast<float>(slot) * kEpisodePitch;
            const CatalogGame& episode = gCatalog.games[members[i]];
            char episodeLabel[16];
            std::snprintf(episodeLabel, sizeof(episodeLabel), L("Ép. %u"),
                          episode.episode ? episode.episode : static_cast<unsigned>(i + 1));
            const bool selected = members[i] == gStoreDetailGameIndex;
            fillRound(x, kEpisodeY, kEpisodePitch - 4.0f, 20, selected ? kAccent : kSurface2, 6.0f);
            drawLabelCentered(episodeLabel, x, kEpisodeY, kEpisodePitch - 4.0f, 20, kSmall,
                              selected ? kWhite : kMuted);
        }
        descriptionY = 108.0f;
    }

    const bool pager = game->screenshotCount > 1;
    const float step = lineHeight(kSmall) + 1.0f;
    const float bottom = pager ? kPagerY - 1.0f : 165.0f;
    int lines = static_cast<int>((bottom - descriptionY) / step);
    if (lines > 5) lines = 5;
    const char* localizedDescription = gLang != 0 && game->descriptionEn[0] ? game->descriptionEn : game->description;
    const char* description = localizedDescription[0] ? localizedDescription : L("Aucune description.");
    drawWrapped(cachedWrap(gDescriptionWrap, description, 286, kSmall, lines), 16, descriptionY, step, kSmall, kMuted);

    if (pager) {
        char label[48];
        std::snprintf(label, sizeof(label), L("Capture %u / %u"), static_cast<unsigned>(gStoreScreenshotIndex + 1),
                      static_cast<unsigned>(game->screenshotCount));
        fillRound(12, kPagerY, 296, 19, kSurface2, 6.0f);
        drawChevron(26, kPagerY + 9.5f, -1, kText);
        drawChevron(294, kPagerY + 9.5f, 1, kText);
        drawLabelCentered(label, 40, kPagerY, 240, 19, kSmall, kText);
    }

    const bool dualFormat = storeGameCanChooseFormat(game);
    const InstalledGame* installed = findInstalledGame(game->id);
    const char* format = installed && installed->format[0] ? installed->format : selectedStoreFormat(game);
    const bool cia = std::strcmp(format, "cia") == 0;
    const bool canInstall = storeGameCanInstall(game, format);
    const GamePackageState packageState = getGamePackageState();

    fillRound(kDetailBackX, kDetailButtonY + 2, kDetailBackW, kDetailButtonH, kShadow);
    fillRound(kDetailBackX, kDetailButtonY, kDetailBackW, kDetailButtonH, kSurface2);
    drawChevron(kDetailBackX + kDetailBackW / 2.0f, kDetailButtonY + kDetailButtonH / 2.0f, -1, kText);
    if (dualFormat) {
        drawGhostButton(kDetailFormatX, kDetailButtonY, kDetailFormatW, kDetailButtonH,
                        gStoreCiaFormat ? ".cia" : ".3dsx");
    }
    const float queueX = dualFormat ? kDetailFormatX + kDetailFormatW + 4.0f : kDetailFormatX;
    drawGhostButton(queueX, kDetailButtonY, kDetailQueueW, kDetailButtonH, L("+ File"));

    // Le libelle explique aussi pourquoi le bouton est grise.
    const bool installable = game->status == GameStatus::Available || game->status == GameStatus::Development;
    const char* action = packageState == GamePackageState::Downloading ? L("Téléchargement...") :
                         packageState == GamePackageState::Installing ? L("Installation CIA...") :
                         storeGameHasUpdate(game) ? L("Mettre à jour") :
                         storeGameAlreadyInstalled(game) ? L("Réinstaller") :
                         !installable ? statusText(game->status) :
                         gConsoleModelKnown && !supportsCurrentModel(*game)
                             ? compatibilityText(gIsNew3DS ? game->compatibilityNew3ds : game->compatibility3ds) :
                         cia ? L("Installer CIA") :
                         dualFormat ? L("Télécharger") : L("Télécharger .3dsx");
    const float actionX = queueX + kDetailQueueW + 4.0f;
    drawButton(actionX, kDetailButtonY, 314.0f - actionX, kDetailButtonH, action,
               canInstall && packageState == GamePackageState::Idle);

    char queueLabel[48];
    std::snprintf(queueLabel, sizeof(queueLabel), L("File : %u paquet(s)"),
                  static_cast<unsigned>(gDownloadQueueCount));
    drawBottomFooter(queueLabel);
}

bool filtersActive() { return gSearchQuery[0] || gGenreFilterIndex > 0 || gFavoritesOnly; }

void drawListRow(float y, bool selected) {
    if (!selected) fillRound(6, y, 302, kRowVisibleHeight, kSurface);
}

void drawListHighlight(float top, float rowHeight) {
    // Surbrillance unique qui glisse d'une ligne a l'autre (au lieu de sauter).
    fillRound(6, top, 302, kRowVisibleHeight, kAccentText);
    fillRound(8, top + 1, 299, kRowVisibleHeight - 2, kSurface2, 6.0f);
    fillRound(8, top + 5, 3, kRowVisibleHeight - 10, kAccent, 1.5f);  // repere de selection
    (void)rowHeight;
}

void drawBottomStore() {
    if (gStoreDetailOpen) {
        drawBottomStoreDetail();
        return;
    }
    const float chipCy = kChipY + kChipHeight / 2.0f;
    char label[96];

    drawChip(kGenreChipX, kGenreChipW, gGenreFilterIndex > 0);
    fitText(gGenreFilterIndex == 0 ? L("Genre") : localizedGenre(gGenres[gGenreFilterIndex - 1]),
            kGenreChipW - 30.0f, kSmall, label, sizeof(label));
    drawMiddle(label, kGenreChipX + 11, chipCy, kSmall, kText);
    drawTriangle(kGenreChipX + kGenreChipW - 17, chipCy - 2, kGenreChipX + kGenreChipW - 9, chipCy - 2,
                 kGenreChipX + kGenreChipW - 13, chipCy + 3, kMuted);

    drawChip(kSearchChipX, kSearchChipW, gSearchQuery[0] != 0);
    drawSearchIcon(kSearchChipX + 14, chipCy, kMuted, gSearchQuery[0] ? kAccentDim : kSurface);
    fitText(gSearchQuery[0] ? gSearchQuery : L("Rechercher"), kSearchChipW - 32.0f, kSmall, label, sizeof(label));
    drawMiddle(label, kSearchChipX + 25, chipCy, kSmall, gSearchQuery[0] ? kText : kMuted);

    drawChip(kFavChipX, kSmallChipW, gFavoritesOnly);
    drawStar(kFavChipX + kSmallChipW / 2.0f, chipCy, 7.5f, gFavoritesOnly ? kGold : kMuted);
    drawChip(kRandomChipX, kSmallChipW, false);
    drawDiceIcon(kRandomChipX + kSmallChipW / 2.0f, chipCy, kMuted, kSurface);

    if (!gCatalogLoaded || gCatalog.count == 0) {
        const CatalogUpdateState state = getCatalogUpdateState();
        const char* message = state == CatalogUpdateState::CatalogTooLarge
            ? L("Le catalogue dépasse la limite de taille.")
            : state == CatalogUpdateState::InvalidCatalog
                ? L("Le catalogue reçu est invalide.")
            : state == CatalogUpdateState::InvalidSignature
                ? L("Signature du catalogue invalide.")
                : state == CatalogUpdateState::RollbackRejected
                    ? L("Le catalogue distant est plus ancien; cache conservé.")
                : L("Aucun catalogue valide n'est chargé.");
        drawPanelMessage(L("Catalogue indisponible"), message);
        if (gDownloading) drawSpinner(150, 176);
        else drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH, L("Réessayer"), true);
        drawBottomFooter(nullptr);
        return;
    }
    if (gFilteredCount == 0) {
        const bool hiddenBySetting = gPrefs.playableOnly && !filtersActive();
        drawPanelMessage(L("Aucun résultat"), hiddenBySetting ? L("Seuls les jeux jouables sont affichés.")
                                                              : L("Modifiez la recherche ou les filtres."));
        drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH,
                   hiddenBySetting ? L("Tout afficher") : L("Réinitialiser"), true);
        drawBottomFooter(nullptr);
        return;
    }

    for (std::size_t row = 0; row < kStoreRows && gStoreScroll + row < gFilteredCount; ++row)
        drawListRow(kStoreListTop + static_cast<float>(row) * kStoreRowHeight, gStoreScroll + row == gStoreSel);
    {
        float highlight = gStoreSelAnim - static_cast<float>(gStoreScroll);
        if (highlight < 0.0f) highlight = 0.0f;
        if (highlight > static_cast<float>(kStoreRows - 1)) highlight = static_cast<float>(kStoreRows - 1);
        drawListHighlight(kStoreListTop + highlight * kStoreRowHeight, kStoreRowHeight);
    }
    for (std::size_t row = 0; row < kStoreRows; ++row) {
        const std::size_t position = gStoreScroll + row;
        if (position >= gFilteredCount) break;
        const CatalogGame& game = gCatalog.games[gFiltered[position]];
        const bool selected = position == gStoreSel;
        const float y = kStoreListTop + static_cast<float>(row) * kStoreRowHeight;
        const float cy = y + kRowVisibleHeight / 2.0f;
        const u32 rowColor = selected ? kSurface2 : kSurface;

        const std::size_t members = gGroupCount[position];
        char title[96];
        if (members > 1) seriesKey(game, title, sizeof(title));
        else std::snprintf(title, sizeof(title), "%s", game.name);
        drawTile(10, y + 3, 25, game.id, title);
        drawTileIcon(&game, 10, y + 3, 25.0f);

        const bool mixed = members > 1 && gGroupMixed[position];
        const bool isInstalled = members <= 1 && findInstalledGame(game.id) != nullptr;
        const bool hasUpdate = isInstalled && storeGameHasUpdate(&game);
        const char* status = mixed ? L("Divers") :
                             hasUpdate ? L("Mise à jour") :
                             isInstalled ? L("Installé") :
                             game.status == GameStatus::Available ? "" : statusText(game.status);
        const float statusWidth = textWidth(status, kSmall);
        constexpr float statusRight = 276.0f;
        if (hasUpdate) {
            drawPill(statusRight - statusWidth - 12.0f, cy - 9.0f, statusWidth + 16.0f, 18, kAccent);
            drawMiddle(status, statusRight - statusWidth - 4.0f, cy, kSmall, kWhite);
        } else if (status[0]) {
            drawMiddle(status, statusRight - statusWidth, cy, kSmall, kMuted);
            if (isInstalled) drawCheck(statusRight - statusWidth - 10.0f, cy, 4.5f, kOk);
            else drawDot(statusRight - statusWidth - 8.0f, cy + 0.5f, 3.2f, mixed ? kInfo : statusColor(game.status));
        }

        const float textWidthLimit = statusRight - statusWidth - 18.0f - 41.0f;
        drawFitted(title, 41, y + 2, textWidthLimit, kBody, kText);
        char sub[128];
        if (members > 1) {
            std::snprintf(sub, sizeof(sub), "%s (%u)", L("Épisodes"), static_cast<unsigned>(members));
        } else if (isNewGame(game.id)) {
            std::snprintf(sub, sizeof(sub), "%s · %s", L("Nouveau"), localizedGenre(game.genre));
        } else {
            std::snprintf(sub, sizeof(sub), "%s", localizedGenre(game.genre));
        }
        drawFitted(sub, 41, y + 16, textWidthLimit, kSmall, selected ? kMuted : kFaint);
        drawFavoriteMarker(293, cy, groupIsFavorite(position), rowColor);
    }
    drawScrollbar(kStoreListTop, static_cast<float>(kStoreRows) * kStoreRowHeight - 3.0f, gFilteredCount, kStoreRows,
                  gStoreScrollAnim);

    char count[48];
    std::snprintf(count, sizeof(count), L("Jeu %u sur %u"), static_cast<unsigned>(gStoreSel + 1),
                  static_cast<unsigned>(gFilteredCount));
    drawBottomFooter(count);
    if (filtersActive() && footerIsIdle())
        drawGhostButton(kResetX, kFooterButtonY, kResetW, kFooterButtonH, L("Réinitialiser"));
}

std::size_t mostRecentlyPlayedIndex() {
    std::size_t recent = InstalledGameList::kMaxGames;
    for (std::size_t i = 0; i < gInstalledGames.count; ++i) {
        if (gInstalledGames.games[i].lastPlayed &&
            (recent == InstalledGameList::kMaxGames ||
             gInstalledGames.games[i].lastPlayed > gInstalledGames.games[recent].lastPlayed)) {
            recent = i;
        }
    }
    return recent;
}

void drawBottomLibrary() {
    const std::size_t recent = mostRecentlyPlayedIndex();
    if (recent < gInstalledGames.count) {
        const InstalledGame& game = gInstalledGames.games[recent];
        const CatalogGame* catalogGame = findCatalogGame(game.id);
        fillRound(6, 43, 308, 25, kAccentDim);
        drawDot(20, 55.5f, 8.5f, kAccent);
        drawTriangle(17.5f, 51, 17.5f, 60, 25, 55.5f, kWhite);
        const char* resume = L("Reprendre");
        drawMiddle(resume, 34, 55.5f, kSmall, kAccentText);
        const float nameX = 42.0f + textWidth(resume, kSmall);
        char label[96];
        fitText(catalogGame && catalogGame->name[0] ? catalogGame->name : game.id,
                292.0f - nameX, kSmall, label, sizeof(label));
        drawMiddle(label, nameX, 55.5f, kSmall, kText);
        drawChevron(302, 55.5f, 1, kText);
    } else {
        fillRound(6, 43, 308, 25, kSurface);
        drawMiddle(L("Aucun jeu récemment joué"), 16, 55.5f, kSmall, kFaint);
    }
    if (!gInstalledGamesLoaded || gInstalledGames.count == 0) {
        drawPanelMessage(L("Aucun jeu installé"), L("Les jeux installés apparaîtront ici."));
        drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH, L("Découvrir des jeux"), true);
        drawBottomFooter(nullptr);
        return;
    }
    for (std::size_t row = 0; row < kLibraryRows && gLibraryScroll + row < gInstalledGames.count; ++row)
        drawListRow(kLibraryListTop + static_cast<float>(row) * kLibraryRowHeight, gLibraryScroll + row == gLibrarySel);
    {
        float highlight = gLibrarySelAnim - static_cast<float>(gLibraryScroll);
        if (highlight < 0.0f) highlight = 0.0f;
        if (highlight > static_cast<float>(kLibraryRows - 1)) highlight = static_cast<float>(kLibraryRows - 1);
        drawListHighlight(kLibraryListTop + highlight * kLibraryRowHeight, kLibraryRowHeight);
    }
    for (std::size_t row = 0; row < kLibraryRows; ++row) {
        const std::size_t index = gLibraryScroll + row;
        if (index >= gInstalledGames.count) break;
        const InstalledGame& installed = gInstalledGames.games[index];
        const CatalogGame* current = nullptr;
        const bool update = findGameUpdate(index, &current);
        const bool selected = index == gLibrarySel;
        const float y = kLibraryListTop + static_cast<float>(row) * kLibraryRowHeight;
        const float cy = y + kRowVisibleHeight / 2.0f;
        const u32 rowColor = selected ? kSurface2 : kSurface;
        const char* name = current && current->name[0] ? current->name : installed.id;
        drawTile(10, y + 3, 25, installed.id, name);
        drawTileIcon(current, 10, y + 3, 25.0f);

        const char* status = update ? L("Mise à jour") : L("À jour");
        const float statusWidth = textWidth(status, kSmall);
        constexpr float statusRight = 276.0f;
        if (update) drawPill(statusRight - statusWidth - 12.0f, cy - 9.0f, statusWidth + 16.0f, 18, kAccent);
        drawMiddle(status, statusRight - statusWidth - (update ? 4.0f : 0.0f), cy, kSmall,
                   update ? kWhite : kFaint);

        const float textWidthLimit = statusRight - statusWidth - 18.0f - 41.0f;
        drawFitted(name, 41, y + 2, textWidthLimit, kBody, kText);
        char details[64];
        char size[24];
        if (installed.sizeBytes > 0) {
            formatSize(installed.sizeBytes, size, sizeof(size));
            std::snprintf(details, sizeof(details), "v%s  ·  %s", installed.version, size);
        } else {
            std::snprintf(details, sizeof(details), "v%s", installed.version);
        }
        drawFitted(details, 41, y + 16, textWidthLimit, kSmall, selected ? kMuted : kFaint);
        drawFavoriteMarker(293, cy, isFavorite(installed.id), rowColor);
    }
    drawScrollbar(kLibraryListTop, static_cast<float>(kLibraryRows) * kLibraryRowHeight - 3.0f, gInstalledGames.count,
                  kLibraryRows, gLibraryScrollAnim);

    char count[48];
    std::snprintf(count, sizeof(count), L("%u jeu(x)"), static_cast<unsigned>(gInstalledGames.count));
    drawBottomFooter(count);
    if (footerIsIdle()) {
        drawGhostButton(kRemoveX, kFooterButtonY, kRemoveW, kFooterButtonH, L("Désinstaller"), kBad);
        drawButton(kLaunchX, kFooterButtonY, kLaunchW, kFooterButtonH, L("Lancer"), true);
    }
}

void drawBottomUpdates() {
    const char* status = "";
    u32 statusTint = kMuted;
    hubStatus(&status, &statusTint);
    const bool hubUpdate = hubUpdateAvailable();
    const float textLimit = hubUpdate ? kHubButtonX - 24.0f : 290.0f;

    fillRound(6, 43, 308, 63, kSurface, 10.0f);
    drawText("Flash Games Hub", 16, 46, kSmall, kFaint);
    drawFitted(status, 16, 65, textLimit, kSmall, statusTint == kMuted ? kText : statusTint, true);
    char line[96];
    if (gHubManifestLoaded && gHubManifest.published) {
        std::snprintf(line, sizeof(line), "v%s  \xE2\x80\xBA  v%s", kHubVersion, gHubManifest.latestVersion);
        if (!hubUpdate) std::snprintf(line, sizeof(line), L("Installée %s"), kHubVersion);
    } else {
        std::snprintf(line, sizeof(line), L("Installée %s"), kHubVersion);
    }
    drawFitted(line, 16, 85, textLimit, kSmall, kMuted);

    const GamePackageState packageState = getGamePackageState();
    if (hubUpdate) {
        drawButton(kHubButtonX, kHubButtonY, kHubButtonW, kHubButtonH, L("Mettre à jour"),
                   packageState == GamePackageState::Idle);
    }

    fillRound(6, 111, 308, 54, kSurface, 10.0f);
    drawText(L("Jeux installés"), 16, 113, kSmall, kFaint);
    if (!gInstalledGamesLoaded) {
        drawText(L("Aucune donnée"), 16, 130, kSmall, kMuted);
    } else {
        const std::size_t updates = countGameUpdates();
        if (updates == 0) std::snprintf(line, sizeof(line), "%s", L("Tout est à jour"));
        else std::snprintf(line, sizeof(line), L("%u mise(s) à jour disponible(s)"), static_cast<unsigned>(updates));
        drawFitted(line, 16, 130, 290, kSmall, updates ? kAccentText : kText, true);
    }
    std::size_t updateIndex = InstalledGameList::kMaxGames;
    const CatalogGame* updateGame = nullptr;
    if (firstGameUpdate(&updateIndex, &updateGame) && updateGame) {
        char updateLine[112];
        std::snprintf(updateLine, sizeof(updateLine), "%.72s  %.11s \xE2\x80\xBA %.11s", updateGame->name,
                      gInstalledGames.games[updateIndex].version, updateGame->version);
        drawFitted(updateLine, 16, 147, 290, kSmall, kMuted);
    }

    drawGhostButton(kRefreshButtonX, kRefreshButtonY, kRefreshButtonW, kRefreshButtonH,
                    gDownloading ? L("Actualisation...") : L("Actualiser"), gDownloading ? kFaint : kText);
    const bool hasUpdate = firstGameUpdate(nullptr, nullptr);
    const char* updateButtonLabel =
        packageState == GamePackageState::Downloading || packageState == GamePackageState::Installing
            ? L("Téléchargement...")
            : hasUpdate ? (countGameUpdates() > 1 ? L("Tout mettre à jour") : L("Mettre à jour"))
                        : L("Aucune mise à jour");
    drawButton(kGameUpdateButtonX, kRefreshButtonY, kGameUpdateButtonW, kRefreshButtonH,
               updateButtonLabel, hasUpdate && packageState == GamePackageState::Idle);
    drawBottomFooter(nullptr);
}

void drawBottomStorage() {
    if (!gStorageAvailable) {
        drawPanelMessage(L("Carte SD indisponible"), L("Les mesures s'afficheront ici."));
        drawBottomFooter(nullptr);
        return;
    }
    fillRound(6, 43, 308, 123, kSurface, 10.0f);
    const u64 used = gStorageTotalBytes > gStorageFreeBytes ? gStorageTotalBytes - gStorageFreeBytes : 0;
    const char* labels[5] = {L("Espace libre"), L("Espace utilisé"), L("Capacité totale"), L("Jeux installés"), L("Cache catalogue")};
    const u64 values[5] = {gStorageFreeBytes, used, gStorageTotalBytes, gCachedInstalledBytes, gCachedCatalogDataBytes};
    for (int i = 0; i < 5; ++i) {
        const float y = 46.0f + static_cast<float>(i) * 24.0f;
        char value[32];
        formatSize(values[i], value, sizeof(value));
        drawMiddle(labels[i], 16, y + 11, kSmall, kMuted);
        drawRight(value, 304, y + 11 - lineHeight(kSmall) / 2.0f, kSmall, kText);
        if (i < 4) drawRect(16, y + 22, 288, 1, kBorder);
    }
    drawButton(kClearCacheX, kClearCacheY, kClearCacheW, kClearCacheH, L("Vider le cache"), true);
    drawBottomFooter(nullptr);
}

void drawSwitch(float x, float y, bool on) {
    drawPill(x, y, 36.0f, 18.0f, on ? kAccent : kBorder);
    drawDot(on ? x + 27.0f : x + 9.0f, y + 9.0f, 7.0f, on ? kWhite : kMuted);
}

void drawSegmented(float y, const char* left, const char* right, bool rightActive) {
    drawPill(kSegmentX, y, kSegmentW, 19, kBg);
    const float half = kSegmentW / 2.0f;
    drawPill(kSegmentX + 1.0f + (rightActive ? half - 1.0f : 0.0f), y + 1.0f, half, 17, kAccent);
    drawLabelCentered(left, kSegmentX, y, half, 19, kSmall, rightActive ? kMuted : kWhite);
    drawLabelCentered(right, kSegmentX + half, y, half, 19, kSmall, rightActive ? kWhite : kMuted);
}

void drawSelector(float y, float cy, const char* value) {
    drawPill(kSegmentX, y, kSegmentW, 19, kBg);
    drawChevron(kSegmentX + 10, cy, -1, kMuted);
    drawChevron(kSegmentX + kSegmentW - 10, cy, 1, kMuted);
    drawLabelCentered(value, kSegmentX + 16, y, kSegmentW - 32, 19, kSmall, kText);
}

void drawBottomSettings() {
    const int category = settingCategory(gSettingsSel);
    for (int i = 0; i < kCategoryCount; ++i) {
        const float x = kCategoryX + static_cast<float>(i) * kCategoryPitch;
        drawChip(x, kCategoryW, i == category);
        drawLabelCentered(L(kCategoryLabels[i]), x, kChipY, kCategoryW, kChipHeight, kSmall,
                          i == category ? kText : kMuted);
    }
    for (int row = kCategoryFirst[category]; row < kCategoryFirst[category + 1]; ++row) {
        const float y = kSettingsTop + static_cast<float>(row - kCategoryFirst[category]) * kSettingsRowHeight;
        if (row == gSettingsSel) {
            fillRound(6, y, 308, kSettingsRowHeight - 2, kAccentText);
            fillRound(8, y + 1, 305, kSettingsRowHeight - 4, kSurface2, 6.0f);
        } else {
            fillRound(6, y, 308, kSettingsRowHeight - 2, kSurface);
        }
        const float cy = y + (kSettingsRowHeight - 2) / 2.0f;
        const float titleWidth = row == kSetReset ? 280.0f : kSegmentX - 24.0f;
        drawFitted(L(kSettingInfo[row].title), 16, cy - lineHeight(kSmall) / 2.0f, titleWidth, kSmall,
                   row == kSetReset ? kBad : kText);
        switch (row) {
            case kSetAutoCheck: drawSwitch(270, cy - 9, gAutoCheckUpdates); break;
            case kSetContrast: drawSwitch(270, cy - 9, gHighContrast); break;
            case kSetLargeText: drawSwitch(270, cy - 9, gLargeText); break;
            case kSetAnimations: drawSwitch(270, cy - 9, gPrefs.animations); break;
            case kSetFormat: drawSegmented(cy - 9.5f, ".3dsx", ".cia", gDefaultCiaFormat); break;
            case kSetReset: drawChevron(300, cy, 1, kMuted); break;
            default: drawSelector(cy - 9.5f, cy, settingValue(row)); break;
        }
    }
    drawBottomFooter(nullptr);
}

// Bouton de fenetre avec le bouton physique correspondant.
void drawModalButton(float x, const char* key, const char* label, u32 fill) {
    fillRound(x, kModalButtonY + 2, kModalButtonW, kModalButtonH, kShadow);
    fillRound(x, kModalButtonY, kModalButtonW, kModalButtonH, fill);
    const float cy = kModalButtonY + kModalButtonH / 2.0f;
    char fitted[64];
    fitText(label, kModalButtonW - 36.0f, kSmall, fitted, sizeof(fitted));
    const float start = x + (kModalButtonW - (21.0f + textWidth(fitted, kSmall))) / 2.0f;
    drawDot(start + 8, cy, 8, kWhite);
    drawCentered(key, start + 8, cy - lineHeight(kSmall) / 2.0f, kSmall, kBar);
    drawMiddle(fitted, start + 21, cy, kSmall, kWhite);
}

void drawModal(const char* title, const char* message, const char* cancelLabel, const char* confirmLabel,
               u32 confirmFill = kAccent) {
    drawRect(0, 0, kBottomWidth, kScreenHeight, C2D_Color32(0, 0, 0, 200));
    fillRound(10, 46, 300, 158, kBorder, 11.0f);
    fillRound(11, 47, 298, 156, kSurface, 10.0f);
    drawFitted(title, 160.0f - std::min(280.0f, textWidth(title, kBody)) / 2.0f, 54, 280, kBody, kText, true);
    const WrappedText& wrapped = cachedWrap(gModalWrap, message, 272, kSmall, gLargeText ? 2 : 4);
    for (int i = 0; i < wrapped.count; ++i)
        drawCentered(wrapped.lines[i], 160, 80 + i * (lineHeight(kSmall) + 3.0f), kSmall, kText);
    drawModalButton(kModalCancelX, "B", cancelLabel, kSurface2);
    drawModalButton(kModalConfirmX, "A", confirmLabel, confirmFill);
}

bool modalOpen() {
    return gConfirmUninstall || gConfirmReinstall || gConfirmReleaseNotes || gConfirmQuit || gConfirmReset;
}

void drawBottomScreen() {
    C2D_TargetClear(gBottom, kBg);
    C2D_SceneBegin(gBottom);
    C2D_DrawRectangle(0, 0, kDepth, kBottomWidth, kScreenHeight, kBgTop, kBgTop, kBgBottom, kBgBottom);
    // Clavier en plein ecran (une confirmation reste prioritaire).
    if (gSearchKeyboardOpen && !modalOpen()) {
        drawSearchKeyboard();
        return;
    }
    drawTabBar();
    switch (gCurrentPage) {
        case kPageStore: drawBottomStore(); break;
        case kPageLibrary: drawBottomLibrary(); break;
        case kPageUpdates: drawBottomUpdates(); break;
        case kPageSettings: drawBottomSettings(); break;
        default: drawBottomStorage(); break;
    }
    if (gConfirmUninstall) {
        // On nomme le jeu : l'utilisateur sait exactement ce qu'il supprime.
        const char* name = "";
        if (gLibrarySel < gInstalledGames.count) {
            const CatalogGame* game = findCatalogGame(gInstalledGames.games[gLibrarySel].id);
            name = game && game->name[0] ? game->name : gInstalledGames.games[gLibrarySel].id;
        }
        drawModal(L("Confirmer la désinstallation"), name, L("Annuler"), L("Désinstaller"), kBadFill);
        if (selectedGameHasManagedSaves()) {
            drawGhostButton(kModalToggleX, kModalToggleY, kModalToggleW, kModalToggleH,
                            L(gDeleteSavesOnUninstall ? "Y : supprimer les sauvegardes" :
                                                        "Y : conserver les sauvegardes"),
                            gDeleteSavesOnUninstall ? kBad : kText);
        } else {
            drawCentered(L("Sauvegardes CIA gérées par le système"), 160, kModalToggleY + 6, kSmall, kMuted);
        }
    } else if (gConfirmReinstall) {
        const CatalogGame* game = activeStoreGame();
        const InstalledGame* installed = game ? findInstalledGame(game->id) : nullptr;
        const bool cia = installed && std::strcmp(installed->format, "cia") == 0;
        drawModal(L("Réinstallation"),
                  L(cia ? "La sauvegarde de ce jeu CIA peut être effacée. Continuer ?" :
                    gConfirmReinstallOlderVersion ? "Catalogue plus ancien. Continuer ?" :
                                                    "Voulez-vous réinstaller cette application ?"),
                  L("Non"), L("Oui"), cia ? kBadFill : kAccent);
    } else if (gConfirmReleaseNotes) {
        const CatalogGame* game = activeStoreGame();
        drawModal(L("Notes de version"), game ? game->releaseNotes : "",
                  L("Annuler"), L("Mettre à jour"));
    } else if (gConfirmQuit) {
        drawModal(L("Quitter l'application ?"), L("Le téléchargement sera interrompu. Vous pourrez le reprendre."),
                  L("Annuler"), L("Quitter"), kBadFill);
    } else if (gConfirmReset) {
        drawModal(L("Réinitialiser les réglages"), L("Remettre les réglages par défaut ?"),
                  L("Annuler"), L("Réinitialiser"));
    }
}

// ---------------------------------------------------------------------------
// Entrees
// ---------------------------------------------------------------------------

void changePage(int direction) {
    if (gCurrentPage == kPageStore && (gCurrentPage + kPageCount + direction) % kPageCount != kPageStore &&
        !saveSeenGameIds()) {
        showToast(L("Échec de l'écriture sur la carte SD"));
    }
    gCurrentPage = (gCurrentPage + kPageCount + direction) % kPageCount;
    if (gCurrentPage != kPageStore) closeStoreDetail();
    if (gCurrentPage == kPageStorage) refreshStorageIfChanged();
}

void goToPage(int page) {
    if (page < 0 || page >= kPageCount) return;
    if (gCurrentPage == kPageStore && page != kPageStore && !saveSeenGameIds()) {
        showToast(L("Échec de l'écriture sur la carte SD"));
    }
    gCurrentPage = page;
    if (gCurrentPage != kPageStore) closeStoreDetail();
    if (gCurrentPage == kPageStorage) refreshStorageIfChanged();
}

// Modifie le reglage `row`. direction : -1 gauche, 1 droite, 0 bouton A / toucher.
// Pour les interrupteurs : gauche = desactiver, droite = activer, 0 = inverser.
void activateSetting(int row, int direction) {
    if (row == kSetLanguage) {
        setLanguage((gLang + (direction < 0 ? 3 : 1)) % 4);
        return;
    }
    if (row == kSetReset) {
        if (direction == 0) gConfirmReset = true;
        return;
    }
    auto toggled = [direction](bool value) { return direction ? direction > 0 : !value; };
    auto cycled = [direction](int value, int count) {
        return (value + (direction < 0 ? count - 1 : 1)) % count;
    };
    bool uiPreference = true;  // enregistre dans ui.txt, sinon dans settings.txt
    switch (row) {
        case kSetStartPage: gPrefs.startOnLibrary = toggled(gPrefs.startOnLibrary); break;
        case kSetScreenSaver: gPrefs.screenSaver = cycled(gPrefs.screenSaver, kScreenSaverCount); break;
        case kSetTheme: gPrefs.theme = cycled(gPrefs.theme, kThemeCount); applyAppearance(); break;
        case kSetBackground:
            gPrefs.background = cycled(gPrefs.background, kBackgroundCount);
            applyAppearance();
            break;
        case kSetAnimations: gPrefs.animations = toggled(gPrefs.animations); break;
        case kSetPlayableOnly:
            gPrefs.playableOnly = toggled(gPrefs.playableOnly);
            rebuildFilter();
            break;
        case kSetAutoCheck:
            gAutoCheckUpdates = toggled(gAutoCheckUpdates);
            uiPreference = false;
            break;
        case kSetFormat:
            gDefaultCiaFormat = toggled(gDefaultCiaFormat);
            gStoreCiaFormat = gDefaultCiaFormat;
            uiPreference = false;
            break;
        case kSetSort:
            gStoreSortMode = cycled(gStoreSortMode, 4);
            rebuildFilter();
            uiPreference = false;
            break;
        case kSetContrast:
            gHighContrast = toggled(gHighContrast);
            applyAppearance();
            uiPreference = false;
            break;
        case kSetLargeText:
            gLargeText = toggled(gLargeText);
            // Les retours a la ligne doivent etre recalcules avec la nouvelle taille.
            gDescriptionWrap.valid = gTopDescriptionWrap.valid = false;
            gModalWrap.valid = gNotesWrap.valid = gHelpWrap.valid = false;
            uiPreference = false;
            break;
        default: return;
    }
    const bool saved = uiPreference ? saveUiPrefs() : saveSettings();
    showToast(saved ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
}

void resetSettings() {
    const int language = gLang;
    gSettings = HubSettings{};
    gLang = language;
    gPrefs = UiPrefs{};
    gStoreCiaFormat = gDefaultCiaFormat;
    applyAppearance();
    gDescriptionWrap.valid = gTopDescriptionWrap.valid = false;
    gModalWrap.valid = gNotesWrap.valid = gHelpWrap.valid = false;
    rebuildFilter();
    const bool settingsSaved = saveSettings();
    const bool prefsSaved = saveUiPrefs();
    showToast(settingsSaved && prefsSaved ? L("Réglages réinitialisés") : L("Échec de l'écriture sur la carte SD"));
}

void moveSelection(int direction) {
    if (gCurrentPage == kPageSettings) {
        gSettingsSel = (gSettingsSel + kSettingsCount + (direction < 0 ? -1 : 1)) % kSettingsCount;
        return;
    }
    if (gCurrentPage == kPageStore && gStoreDetailOpen) {
        if (gStoreSel >= gFilteredCount || gGroupCount[gStoreSel] < 2) return;
        std::size_t members[kMaxGroup]{};
        const std::size_t count = groupMembers(gStoreSel, members, kMaxGroup);
        if (count == 0) return;
        std::size_t current = 0;
        while (current < count && members[current] != gStoreDetailGameIndex) ++current;
        if (current == count) current = 0;
        current = (current + count + (direction < 0 ? count - 1 : 1)) % count;
        gStoreDetailGameIndex = members[current];
        gStoreScreenshotIndex = 0;
        requestStoreScreenshot();
        return;
    }
    if (gCurrentPage == kPageStore && gFilteredCount > 0) {
        gStoreSel = (gStoreSel + (direction < 0 ? gFilteredCount - 1 : 1)) % gFilteredCount;
        clampScroll(gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
    } else if (gCurrentPage == kPageLibrary && gInstalledGamesLoaded && gInstalledGames.count > 0) {
        gLibrarySel = (gLibrarySel + (direction < 0 ? gInstalledGames.count - 1 : 1)) % gInstalledGames.count;
        clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
    }
}

// Saute d'un ecran entier dans la boutique ou la bibliotheque (sans boucler).
void jumpSelection(int direction) {
    auto jump = [direction](std::size_t* sel, std::size_t count, std::size_t rows, std::size_t* scroll) {
        if (count == 0) return;
        if (direction < 0) *sel = *sel > rows ? *sel - rows : 0;
        else *sel = *sel + rows < count ? *sel + rows : count - 1;
        clampScroll(*sel, count, rows, scroll);
    };
    if (gCurrentPage == kPageSettings) activateSetting(gSettingsSel, direction);
    else if (gCurrentPage == kPageStore) jump(&gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
    else if (gCurrentPage == kPageLibrary && gInstalledGamesLoaded)
        jump(&gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
}

bool inside(const touchPosition& touch, float x, float y, float width, float height) {
    return touch.px >= x && touch.px < x + width && touch.py >= y && touch.py < y + height;
}

void cancelConfirmation() {
    if (gConfirmQuit || gConfirmReset) {
        gConfirmQuit = gConfirmReset = false;
        return;
    }
    const bool uninstall = gConfirmUninstall;
    const bool releaseNotes = gConfirmReleaseNotes;
    gConfirmUninstall = false;
    gConfirmReinstall = false;
    gConfirmReleaseNotes = false;
    gConfirmReleaseNotesQueued = false;
    gDeleteSavesOnUninstall = false;
    gConfirmReinstallOlderVersion = false;
    showToast(L(uninstall ? "Désinstallation annulée" :
                releaseNotes ? "Mise à jour annulée" : "Réinstallation annulée"));
}

void acceptConfirmation() {
    if (gConfirmQuit) {
        gConfirmQuit = false;
        // L'installation a pu commencer pendant que la fenetre etait ouverte.
        if (getGamePackageState() == GamePackageState::Installing) showToast(L("Installation en cours..."));
        else gQuit = true;
        return;
    }
    if (gConfirmReset) {
        gConfirmReset = false;
        resetSettings();
        return;
    }
    const bool uninstall = gConfirmUninstall;
    const bool releaseNotes = gConfirmReleaseNotes;
    gConfirmUninstall = false;
    gConfirmReinstall = false;
    gConfirmReleaseNotes = false;
    const bool queueAfterNotes = gConfirmReleaseNotesQueued;
    gConfirmReleaseNotesQueued = false;
    if (uninstall) {
        uninstallSelectedGame();
        gDeleteSavesOnUninstall = false;
        return;
    }
    if (releaseNotes) {
        if (queueAfterNotes) enqueueSelectedStoreGame(true);
        else requestSelectedStoreDownload(false, true);
        return;
    }
    gConfirmReinstallOlderVersion = false;
    requestSelectedStoreDownload(true);
}

// Annule le téléchargement en cours (le .part reste pour une reprise) et vide la file,
// sinon le paquet suivant démarrerait aussitôt.
void cancelCurrentDownload() {
    if (!cancelGamePackageDownload()) return;
    std::memset(gDownloadQueue, 0, sizeof(gDownloadQueue));
    gDownloadQueueCount = 0;
    gQueuedPackageActive = false;
    gQueueIsUpdateAll = false;
    showToast(L("Téléchargement annulé"));
}

void handleStoreTouch(const touchPosition& touch) {
    if (!gCatalogLoaded || gCatalog.count == 0) {
        if (!gDownloading && inside(touch, kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH)) refreshCatalog();
        return;
    }
    if (gStoreDetailOpen) {
        const CatalogGame* game = activeStoreGame();
        const bool canChooseFormat = storeGameCanChooseFormat(game);
        const float queueX = canChooseFormat ? kDetailFormatX + kDetailFormatW + 4.0f : kDetailFormatX;
        const float actionX = queueX + kDetailQueueW + 4.0f;
        if (game && inside(touch, 274, 43, 40, 26)) {
            toggleFavoriteId(game->id);
        } else if (inside(touch, kDetailBackX, kDetailButtonY, kDetailBackW, kDetailButtonH)) {
            closeStoreDetail();
        } else if (canChooseFormat &&
                   inside(touch, kDetailFormatX, kDetailButtonY, kDetailFormatW, kDetailButtonH)) {
            gStoreCiaFormat = !gStoreCiaFormat;
        } else if (inside(touch, queueX, kDetailButtonY, kDetailQueueW, kDetailButtonH)) {
            enqueueSelectedStoreGame();
        } else if (inside(touch, actionX, kDetailButtonY, 314.0f - actionX, kDetailButtonH)) {
            requestSelectedStoreDownload();
        } else if (gStoreSel < gFilteredCount && gGroupCount[gStoreSel] > 1 &&
                   inside(touch, kEpisodeX, kEpisodeY, 6 * kEpisodePitch, 20)) {
            std::size_t members[kMaxGroup]{};
            const std::size_t count = groupMembers(gStoreSel, members, kMaxGroup);
            const std::size_t slot = static_cast<std::size_t>((touch.px - kEpisodeX) / kEpisodePitch);
            const std::size_t episode = episodeWindowStart(members, count) + slot;
            if (slot < kEpisodeSlots && episode < count) {
                gStoreDetailGameIndex = members[episode];
                gStoreScreenshotIndex = 0;
                requestStoreScreenshot();
            }
        } else if (game && game->screenshotCount > 1 && inside(touch, 12, kPagerY, 296, 22)) {
            gStoreScreenshotIndex = (gStoreScreenshotIndex + (touch.px < 160 ? game->screenshotCount - 1 : 1)) % game->screenshotCount;
            requestStoreScreenshot();
        }
        return;
    }
    if (inside(touch, kGenreChipX, kChipY, kGenreChipW, kChipHeight)) {
        cycleGenreFilter();
    } else if (inside(touch, kSearchChipX, kChipY, kSearchChipW, kChipHeight)) {
        editStoreSearch();
    } else if (inside(touch, kFavChipX, kChipY, kSmallChipW, kChipHeight)) {
        gFavoritesOnly = !gFavoritesOnly;
        rebuildFilter();
    } else if (inside(touch, kRandomChipX, kChipY, kSmallChipW, kChipHeight)) {
        selectRandomStoreGame();
    } else if (gFilteredCount == 0) {
        if (inside(touch, kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH)) {
            if (gPrefs.playableOnly && !filtersActive()) activateSetting(kSetPlayableOnly, -1);
            else resetFilters();
        }
    } else if (filtersActive() && footerIsIdle() &&
               inside(touch, kResetX, kFooterButtonY, kResetW, kFooterButtonH)) {
        resetFilters();
    } else if (inside(touch, 0, kStoreListTop, kBottomWidth, static_cast<float>(kStoreRows) * kStoreRowHeight)) {
        const std::size_t row = static_cast<std::size_t>((touch.py - kStoreListTop) / kStoreRowHeight);
        const std::size_t position = gStoreScroll + row;
        if (position < gFilteredCount) {
            gStoreSel = position;
            if (touch.px >= kFavoriteHitX) toggleGroupFavorite(position);
            else openSelectedStoreDetail();
        }
    }
}

void requestUninstall() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return;
    if (getGamePackageState() != GamePackageState::Idle) showToast(L("Téléchargement..."));
    else gConfirmUninstall = true;
}

void handleLibraryTouch(const touchPosition& touch) {
    if (!gInstalledGamesLoaded || gInstalledGames.count == 0) {
        if (inside(touch, kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH)) goToPage(kPageStore);
        return;
    }
    if (footerIsIdle() && inside(touch, kRemoveX, kFooterButtonY, kRemoveW, kFooterButtonH)) {
        requestUninstall();
        return;
    }
    if (footerIsIdle() && inside(touch, kLaunchX, kFooterButtonY, kLaunchW, kFooterButtonH)) {
        launchSelectedGame();
        return;
    }
    if (inside(touch, 6, 43, 308, 27)) {
        const std::size_t recent = mostRecentlyPlayedIndex();
        if (recent < gInstalledGames.count) {
            gLibrarySel = recent;
            clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
            launchSelectedGame();
        }
        return;
    }
    if (inside(touch, 0, kLibraryListTop, kBottomWidth, static_cast<float>(kLibraryRows) * kLibraryRowHeight)) {
        const std::size_t row = static_cast<std::size_t>((touch.py - kLibraryListTop) / kLibraryRowHeight);
        const std::size_t index = gLibraryScroll + row;
        if (index < gInstalledGames.count) {
            if (touch.px >= kFavoriteHitX) {
                gLibrarySel = index;
                toggleFavoriteId(gInstalledGames.games[index].id);
            } else if (gLibrarySel == index) {
                launchSelectedGame();
            } else {
                gLibrarySel = index;
            }
        }
    }
}

void handleTouch(const touchPosition& touch) {
    if (gToastFrames == 0 && getGamePackageState() == GamePackageState::Downloading &&
        inside(touch, kCancelX, kCancelY, kCancelW, kCancelH)) {
        cancelCurrentDownload();
        return;
    }
    if (touch.py < kTabBarHeight) {
        goToPage(static_cast<int>(touch.px / kTabWidth));
        return;
    }
    if (gCurrentPage == kPageStore) handleStoreTouch(touch);
    else if (gCurrentPage == kPageLibrary) handleLibraryTouch(touch);
    else if (gCurrentPage == kPageUpdates) {
        if (hubUpdateAvailable() && inside(touch, kHubButtonX, kHubButtonY, kHubButtonW, kHubButtonH)) {
            requestHubUpdate();
        } else if (inside(touch, kRefreshButtonX, kRefreshButtonY, kRefreshButtonW, kRefreshButtonH)) {
            if (!gDownloading) refreshCatalog();
        } else if (inside(touch, kGameUpdateButtonX, kRefreshButtonY, kGameUpdateButtonW, kRefreshButtonH)) {
            requestAllGameUpdates();
        }
    } else if (gCurrentPage == kPageStorage) {
        if (inside(touch, kClearCacheX, kClearCacheY, kClearCacheW, kClearCacheH)) clearCatalogCache();
    } else if (gCurrentPage == kPageSettings) {
        for (int i = 0; i < kCategoryCount; ++i) {
            if (inside(touch, kCategoryX + static_cast<float>(i) * kCategoryPitch, kChipY, kCategoryW, kChipHeight)) {
                gSettingsSel = kCategoryFirst[i];
                return;
            }
        }
        const int category = settingCategory(gSettingsSel);
        const int rows = kCategoryFirst[category + 1] - kCategoryFirst[category];
        if (inside(touch, 6, kSettingsTop, 308, static_cast<float>(rows) * kSettingsRowHeight)) {
            gSettingsSel = kCategoryFirst[category] + static_cast<int>((touch.py - kSettingsTop) / kSettingsRowHeight);
            int direction = 0;
            // Sur les selecteurs, on vise directement la moitie touchee.
            const bool twoSided = gSettingsSel == kSetLanguage || gSettingsSel == kSetStartPage ||
                                  gSettingsSel == kSetFormat || gSettingsSel == kSetPlayableOnly ||
                                  gSettingsSel == kSetTheme || gSettingsSel == kSetSort ||
                                  gSettingsSel == kSetBackground ||
                                  gSettingsSel == kSetScreenSaver;
            if (twoSided && touch.px >= kSegmentX) direction = touch.px < kSegmentX + kSegmentW / 2.0f ? -1 : 1;
            activateSetting(gSettingsSel, direction);
        }
    }
}

// Retroeclairage des deux ecrans (economie de batterie pendant un telechargement).
void setScreensOff(bool off) {
    if (off == gScreensOff || R_FAILED(gspLcdInit())) return;
    if (off) GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH);
    else GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
    gspLcdExit();
    gScreensOff = off;
}

// Menu HOME, veille ou fermeture : toujours rendre les ecrans.
void onAptEvent(APT_HookType type, void*) {
    if (type == APTHOOK_ONSUSPEND || type == APTHOOK_ONSLEEP || type == APTHOOK_ONEXIT) setScreensOff(false);
}

void handleInput() {
    hidScanInput();
    const u32 down = hidKeysDown();
    const u32 held = hidKeysHeld();
    if (down || held) gLastInputTime = osGetTime();
    if (gScreensOff) {
        // Le premier appui rallume seulement : il ne declenche aucune action.
        if (down) setScreensOff(false);
        return;
    }

    if (gSearchKeyboardOpen && !modalOpen()) {
        handleSearchKeyboard(down);
        return;
    }

    if (modalOpen()) {
        if (gConfirmUninstall && selectedGameHasManagedSaves() && (down & KEY_Y)) {
            gDeleteSavesOnUninstall = !gDeleteSavesOnUninstall;
        } else if (down & KEY_A) acceptConfirmation();
        else if (down & KEY_B) cancelConfirmation();
        else if (down & KEY_TOUCH) {
            touchPosition touch{};
            hidTouchRead(&touch);
            if (gConfirmUninstall && selectedGameHasManagedSaves() &&
                inside(touch, kModalToggleX, kModalToggleY, kModalToggleW, kModalToggleH)) {
                gDeleteSavesOnUninstall = !gDeleteSavesOnUninstall;
            } else if (inside(touch, kModalConfirmX, kModalButtonY, kModalButtonW, kModalButtonH)) acceptConfirmation();
            else if (inside(touch, kModalCancelX, kModalButtonY, kModalButtonW, kModalButtonH)) cancelConfirmation();
        }
        return;
    }

    if (down & KEY_START) {
        const GamePackageState state = getGamePackageState();
        if (state == GamePackageState::Installing) showToast(L("Installation en cours..."));
        else if (state == GamePackageState::Downloading || state == GamePackageState::Verifying) gConfirmQuit = true;
        else gQuit = true;
        return;
    }
    if (down & KEY_L) changePage(-1);
    if (down & KEY_R) changePage(1);
    if (gCurrentPage == kPageStore && gStoreDetailOpen) {
        const CatalogGame* game = activeStoreGame();
        if (game && game->screenshotCount > 1 && (down & (KEY_LEFT | KEY_RIGHT))) {
            gStoreScreenshotIndex = (gStoreScreenshotIndex + ((down & KEY_LEFT) ? game->screenshotCount - 1 : 1)) %
                                    game->screenshotCount;
            requestStoreScreenshot();
        }
    } else if (down & (KEY_LEFT | KEY_RIGHT)) {
        jumpSelection((down & KEY_LEFT) ? -1 : 1);
    }

    // Haut / bas avec repetition quand on maintient la touche.
    int move = 0;
    if (down & KEY_UP) {
        move = -1;
        gHoldFrames = 0;
    } else if (down & KEY_DOWN) {
        move = 1;
        gHoldFrames = 0;
    } else if (held & (KEY_UP | KEY_DOWN)) {
        ++gHoldFrames;
        if (gHoldFrames > 18 && gHoldFrames % 4 == 0) move = (held & KEY_UP) ? -1 : 1;
    } else {
        gHoldFrames = 0;
    }
    if (move != 0) moveSelection(move);
    // ZL / ZR (New 3DS) : debut / fin de la liste.
    if ((down & (KEY_ZL | KEY_ZR)) && !gStoreDetailOpen) {
        const bool first = (down & KEY_ZL) != 0;
        if (gCurrentPage == kPageStore && gFilteredCount > 0) {
            gStoreSel = first ? 0 : gFilteredCount - 1;
            clampScroll(gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
        } else if (gCurrentPage == kPageLibrary && gInstalledGamesLoaded && gInstalledGames.count > 0) {
            gLibrarySel = first ? 0 : gInstalledGames.count - 1;
            clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
        }
    }

    if (gCurrentPage == kPageStore) {
        if (gStoreDetailOpen) {
            if (down & KEY_A) requestSelectedStoreDownload();
            if (down & KEY_B) closeStoreDetail();
            if (down & KEY_X) enqueueSelectedStoreGame();
            if (down & KEY_Y) {
                const CatalogGame* game = activeStoreGame();
                if (storeGameCanChooseFormat(game)) {
                    gStoreCiaFormat = !gStoreCiaFormat;
                    showToast(L(gStoreCiaFormat ? "Format .cia" : "Format .3dsx"));
                }
            }
            if (down & KEY_SELECT) {
                const CatalogGame* game = activeStoreGame();
                if (game) toggleFavoriteId(game->id);
            }
        } else {
            if (down & KEY_A) {
                const CatalogGame* game = selectedStoreGame();
                if (game) openSelectedStoreDetail();
                else if (!gCatalogLoaded && !gDownloading) refreshCatalog();
            }
            if (down & KEY_X) editStoreSearch();
            // Le format se choisit dans la fiche (il y est remis a la valeur par defaut a l'ouverture).
            if (down & KEY_Y) cycleGenreFilter();
            if (down & KEY_B) {
                if (gFilteredCount == 0 && gPrefs.playableOnly && !filtersActive()) activateSetting(kSetPlayableOnly, -1);
                else resetFilters();
            }
            if (down & KEY_SELECT) {
                gFavoritesOnly = !gFavoritesOnly;
                rebuildFilter();
            }
        }
    } else if (gCurrentPage == kPageLibrary) {
        if (down & KEY_A) {
            if (!gInstalledGamesLoaded || gInstalledGames.count == 0) goToPage(kPageStore);
            else launchSelectedGame();
        }
        if (down & KEY_X) requestSelectedGameUpdate();
        if (down & KEY_Y && gInstalledGamesLoaded && gLibrarySel < gInstalledGames.count) {
            toggleFavoriteId(gInstalledGames.games[gLibrarySel].id);
        }
        if (down & KEY_SELECT) requestUninstall();
        if (down & KEY_B) goToPage(kPageStore);
    } else if (gCurrentPage == kPageUpdates) {
        if ((down & KEY_B) && getGamePackageState() == GamePackageState::Downloading) {
            cancelCurrentDownload();
            return;
        }
        if (down & KEY_A) {
            if (hubUpdateAvailable()) requestHubUpdate();
            else if (firstGameUpdate(nullptr, nullptr)) requestAllGameUpdates();
            else if (!gDownloading) refreshCatalog();
        }
        if (down & KEY_X) {
            if (!gDownloading) refreshCatalog();
        }
        if (down & KEY_Y) {
            if (firstGameUpdate(nullptr, nullptr)) requestAllGameUpdates();
        }
    } else if (gCurrentPage == kPageStorage) {
        if (down & KEY_A) clearCatalogCache();
    } else if (gCurrentPage == kPageSettings) {
        if (down & KEY_A) activateSetting(gSettingsSel, 0);
        // Raccourcis historiques conserves ; la ligne concernee est affichee.
        const int shortcut = (down & KEY_Y) ? kSetAutoCheck : (down & KEY_X) ? kSetFormat :
                             (down & KEY_SELECT) ? kSetSort : -1;
        if (shortcut >= 0) activateSetting(gSettingsSel = shortcut, 0);
    }

    if (down & KEY_TOUCH) {
        touchPosition touch{};
        hidTouchRead(&touch);
        handleTouch(touch);
    }
}

void updateAnimation() {
    ++gFrame;
    // Pas de mode stereo : decaler la profondeur selon le curseur 3D faisait echouer
    // le test de profondeur, et le texte disparaissait derriere les cartes.
    gDepthOffset = 0.0f;
    if (gToastFrames > 0) --gToastFrames;
    GamePackageResult packageResult{};
    if (takeGamePackageResult(&packageResult)) {
        invalidateUpdateCache();
        const char* failureReason = getGamePackageError();
        const bool installed = packageResult.state == GamePackageState::Installed;
        if (packageResult.isHubUpdate) {
            if (installed) {
                showToast(L("Hub mis à jour"));
                if (!envIsHomebrew() && packageResult.titleId != 0) {
                    gRelaunchTitleId = packageResult.titleId;
                    gQuit = true;
                }
            } else {
                showToast(failureReason[0] ? localizedFailure(failureReason) : L("Échec de la mise à jour du Hub"));
            }
        } else if (packageResult.state == GamePackageState::Installed) {
            if (gQueuedPackageActive) {
                removeFirstQueuedPackage();
                gQueuedPackageActive = false;
            }
            gInstalledGamesLoaded = loadInstalledGames();
            syncInstalledCiaGames();
            if (gInstalledGamesLoaded && gLibrarySel >= gInstalledGames.count) gLibrarySel = 0;
            clampScroll(gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
            invalidateUpdateCache();
        } else {
            if (!packageResult.isHubUpdate && gQueuedPackageActive) {
                removeFirstQueuedPackage();
                gQueuedPackageActive = false;
            }
            if (!packageResult.isHubUpdate) {
                showToast(failureReason[0] ? localizedFailure(failureReason) : L("Échec de l'installation"));
            }
            syncInstalledCiaGames();  // une reinstallation ratee a pu retirer le titre
        }
        gCurrentGamePackageId[0] = '\0';
        if (!installed && !packageResult.isHubUpdate && gQueueIsUpdateAll) ++gQueueFailures;
        const bool hadQueuedPackage = gDownloadQueueCount > 0;
        if (!gQuit && !gQueuedPackageActive && hadQueuedPackage && startNextQueuedPackage()) {
            if (installed) showToast(L("Téléchargement suivant"));
        } else if (gQueueIsUpdateAll && !packageResult.isHubUpdate && gDownloadQueueCount == 0) {
            // Bilan reel : un dernier succes ne doit pas masquer les echecs precedents.
            gQueueIsUpdateAll = false;
            if (gQueueFailures == 0) {
                showToast(L("Mises à jour terminées"));
            } else {
                char message[64];
                std::snprintf(message, sizeof(message), L("Terminé : %u échec(s)"),
                              gQueueFailures);
                showToast(message);
            }
        } else if (!packageResult.isHubUpdate && installed) {
            showToast(L("Jeu installé"));
        }
    }
    ScreenshotCacheResult screenshotResult{};
    if (takeScreenshotCacheResult(&screenshotResult)) {
        const bool currentRequest = gPendingScreenshotCachePath[0] &&
                                    std::strcmp(gPendingScreenshotCachePath, screenshotResult.localPath) == 0;
        if (gStoreDetailOpen && currentRequest && screenshotResult.state == ScreenshotCacheState::Ready) {
            gStoreScreenshotSheet = loadValidSpriteSheet(screenshotResult.localPath);
            if (gStoreScreenshotSheet) {
                std::snprintf(gStoreScreenshotSheetPath, sizeof(gStoreScreenshotSheetPath), "%s", screenshotResult.localPath);
            } else {
                gScreenshotFailed = true;
            }
        } else if (gStoreDetailOpen && currentRequest) {
            gScreenshotFailed = true;
        }
        gScreenshotLoading = false;
        gPendingScreenshotCachePath[0] = '\0';
        if (gStoreDetailOpen && !currentRequest) requestStoreScreenshot();
    }
    gDownloading = getCatalogUpdateState() == CatalogUpdateState::Downloading;
    if (gScreenshotPaused && gStoreDetailOpen && !gDownloading &&
        getGamePackageState() == GamePackageState::Idle) requestStoreScreenshot();
    // Veille des ecrans : uniquement pendant un transfert, rallumes des qu'il se termine.
    const bool transferring = getGamePackageState() != GamePackageState::Idle;
    const int saverSeconds = kScreenSaverSeconds[gPrefs.screenSaver];
    if (gScreensOff && !transferring) {
        setScreensOff(false);
        gLastInputTime = osGetTime();
    } else if (!gScreensOff && transferring && saverSeconds > 0 && !modalOpen() &&
               osGetTime() - gLastInputTime >= static_cast<u64>(saverSeconds) * 1000) {
        setScreensOff(true);
    }
    // Pendant l'ecriture d'un CIA, le bouton HOME est desactive : l'interrompre pourrait corrompre l'installation.
    const bool installingNow = getGamePackageState() == GamePackageState::Installing;
    if (installingNow != gHomeBlocked) {
        aptSetHomeAllowed(!installingNow);
        gHomeBlocked = installingNow;
    }
    // Fermer la console pendant un telechargement couperait le Wi-Fi.
    aptSetSleepAllowed(getGamePackageState() == GamePackageState::Idle);
    auto smoothTo = [](float& current, float target, float speed) {
        if (!gPrefs.animations) speed = 1.0f;
        current += (target - current) * speed;
        if (std::fabs(target - current) < 0.02f) current = target;
    };
    const float target = static_cast<float>(gCurrentPage) * kTabWidth;
    smoothTo(gDetailAnim, gStoreDetailOpen ? 1.0f : 0.0f, 0.25f);
    if (gPreviewKey != gStoreSel) {
        gPreviewKey = gStoreSel;
        gPreviewAnim = 0.0f;
    }
    smoothTo(gPreviewAnim, 1.0f, 0.22f);
    gTabIndicator += (target - gTabIndicator) * (gPrefs.animations ? 0.35f : 1.0f);
    if (std::fabs(target - gTabIndicator) < 0.5f) gTabIndicator = target;
    smoothTo(gStoreScrollAnim, static_cast<float>(gStoreScroll), 0.30f);
    smoothTo(gLibraryScrollAnim, static_cast<float>(gLibraryScroll), 0.30f);
    smoothTo(gStoreSelAnim, static_cast<float>(gStoreSel), 0.35f);
    smoothTo(gLibrarySelAnim, static_cast<float>(gLibrarySel), 0.35f);
    if (getGamePackageState() == GamePackageState::Downloading) {
        u64 downloaded = 0;
        u64 total = 0;
        getGamePackageProgress(&downloaded, &total);
        const u64 boundedDownloaded = total && downloaded > total ? total : downloaded;
        const float targetProgress = total > 0
            ? static_cast<float>(boundedDownloaded) / static_cast<float>(total) : 0.0f;
        gProgressAnim += (targetProgress - gProgressAnim) * 0.25f;
        const u64 now = osGetTime();
        if (!gProgressSampleReady) {
            gProgressSampleBytes = downloaded;
            gProgressSampleTime = now;
            gProgressLastByteTime = now;
            gProgressSampleReady = true;
        } else if (now > gProgressSampleTime && now - gProgressSampleTime >= 1000) {
            const u64 elapsed = now - gProgressSampleTime;
            const u64 received = downloaded > gProgressSampleBytes ? downloaded - gProgressSampleBytes : 0;
            if (received > 0) {
                const u64 sampleSpeed = received * 1000 / elapsed;
                gDownloadBytesPerSecond = gDownloadBytesPerSecond > 0
                    ? (gDownloadBytesPerSecond * 3 + sampleSpeed) / 4
                    : sampleSpeed;
                gProgressLastByteTime = now;
            } else if (now - gProgressLastByteTime >= 4000) {
                gDownloadBytesPerSecond = 0;
            }
            gProgressSampleBytes = downloaded;
            gProgressSampleTime = now;
        }
        gEstimatedSecondsRemaining = gDownloadBytesPerSecond > 0 && total > downloaded
            ? (total - downloaded + gDownloadBytesPerSecond - 1) / gDownloadBytesPerSecond
            : 0;
    } else {
        gProgressAnim = 0.0f;
        gProgressSampleReady = false;
        gProgressSampleBytes = 0;
        gProgressSampleTime = 0;
        gProgressLastByteTime = 0;
        gDownloadBytesPerSecond = 0;
        gEstimatedSecondsRemaining = 0;
    }
}

// ---------------------------------------------------------------------------
// Initialisation
// ---------------------------------------------------------------------------

bool initializeGraphics() {
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        return false;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        gfxExit();
        return false;
    }
    C2D_Prepare();

    gTextBuffer = C2D_TextBufNew(32768);
    gMeasureBuffer = C2D_TextBufNew(2048);
    gTop = C3D_RenderTargetCreate(kScreenHeight, kTopWidth, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    gBottom = C3D_RenderTargetCreate(kScreenHeight, kBottomWidth, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (!gTextBuffer || !gMeasureBuffer || !gTop || !gBottom) {
        if (gBottom) C3D_RenderTargetDelete(gBottom);
        if (gTop) C3D_RenderTargetDelete(gTop);
        if (gMeasureBuffer) C2D_TextBufDelete(gMeasureBuffer);
        if (gTextBuffer) C2D_TextBufDelete(gTextBuffer);
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        return false;
    }

    constexpr u32 transferFlags = GX_TRANSFER_FLIP_VERT(0) |
                                  GX_TRANSFER_OUT_TILED(0) |
                                  GX_TRANSFER_RAW_COPY(0) |
                                  GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                  GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8);
    C3D_RenderTargetSetOutput(gTop, GFX_TOP, GFX_LEFT, transferFlags);
    C3D_RenderTargetSetOutput(gBottom, GFX_BOTTOM, GFX_LEFT, transferFlags);
    return true;
}

void drawStartupStatus(const char* status) {
    static int step = 0;
    constexpr int kSteps = 11;  // nombre d'appels dans main()
    if (step < kSteps) ++step;
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TextBufClear(gTextBuffer);
    C2D_TargetClear(gTop, kBg);
    C2D_SceneBegin(gTop);
    C2D_DrawRectangle(0, 0, kDepth, kTopWidth, kScreenHeight,
                      kBgTop, kBgTop, kBgBottom, kBgBottom);
    drawLogo(176, 56, 48);
    drawCentered("Flash Games Hub", 200, 116, kTitle, kText);
    drawPill(100, 152, 200, 6, kSurface2);
    drawPill(100, 152, 200.0f * step / kSteps, 6, kAccentText);
    drawCentered(L(status), 200, 168, kSmall, kMuted);
    C2D_TargetClear(gBottom, kBg);
    C2D_SceneBegin(gBottom);
    drawCentered(L("Démarrage en cours..."), 160, 112, kSmall, kMuted);
    C3D_FrameEnd(0);
    gspWaitForVBlank();
    // Le journal SD est volontairement desactive : une carte bloquee ne doit pas
    // ajouter d'attente ni empecher l'affichage du premier ecran.
}

void shutdownGraphics() {
    // Pendant une fermeture par HOME, l'application n'a plus le GPU : attendre
    // l'image suivante bloquerait indefiniment.
    if (!aptShouldClose()) C3D_FrameSync();
    retireScreenshotSheet(gStoreScreenshotSheet);
    gStoreScreenshotSheet = nullptr;
    flushRetiredScreenshots();
    freeTileIconCache();
    C3D_RenderTargetDelete(gBottom);
    C3D_RenderTargetDelete(gTop);
    C2D_TextBufDelete(gMeasureBuffer);
    C2D_TextBufDelete(gTextBuffer);
    for (C2D_Font& font : gFonts) {
        if (font) C2D_FontFree(font);
        font = nullptr;
    }
    C2D_Fini();
    C3D_Fini();
    gfxExit();
}

} // namespace

int main() {
    if (!initializeGraphics()) return 1;
    drawStartupStatus("Initialisation...");
    // L maintenu au lancement : ignore le cache SD et le reseau.
    hidScanInput();
    const bool safeMode = (hidKeysHeld() & KEY_L) != 0;
    osSetSpeedupEnable(true);  // New 3DS : verifications et affichage plus rapides
    const bool powerReady = R_SUCCEEDED(ptmuInit());
    gPowerReady = powerReady;
    gConsoleModelKnown = R_SUCCEEDED(APT_CheckNew3DS(&gIsNew3DS));
    gRomfsReady = R_SUCCEEDED(romfsInit());
    if (gRomfsReady) {
        gFonts[0] = C2D_FontLoad("romfs:/fonts/ui8.bcfnt");
        gFonts[1] = C2D_FontLoad("romfs:/fonts/ui9.bcfnt");
        gFonts[2] = C2D_FontLoad("romfs:/fonts/ui11.bcfnt");
    }
    drawStartupStatus("Ouverture des données...");
    drawStartupStatus("Lecture des paramètres...");
    loadSettings();
    loadUiPrefs();
    applyAppearance();
    gStoreCiaFormat = gDefaultCiaFormat;
    std::srand(static_cast<unsigned>(osGetTime()));
    drawStartupStatus("Lecture des favoris...");
    loadFavorites();
    drawStartupStatus("Lecture de la bibliothèque...");
    gInstalledGamesLoaded = loadInstalledGames();
    drawStartupStatus("Lecture du manifeste Hub...");
    if (!safeMode && loadCachedHubManifest(&gHubManifest)) {
        gHubManifestLoaded = true;
    } else {
        gHubManifestLoaded = loadEmbeddedHubManifest();
    }
    drawStartupStatus("Vérification du catalogue SD...");
    const bool hasCachedCatalog = !safeMode && loadCachedCatalog(&gCachedCatalog);
    drawStartupStatus("Vérification du catalogue intégré...");
    const bool hasEmbeddedCatalog = loadEmbeddedCatalog(&gCatalog);
    if (hasCachedCatalog && (!hasEmbeddedCatalog || gCachedCatalog.catalogVersion >= gCatalog.catalogVersion)) {
        gCatalog = gCachedCatalog;
        gCatalogLoaded = true;
    } else {
        gCatalogLoaded = hasEmbeddedCatalog;
    }
    drawStartupStatus("Lecture de l'historique...");
    loadSeenGameIds();
    if (!gSeenGameListLoaded && gCatalogLoaded && !saveSeenGameIds()) {
        showToast(L("Échec de l'écriture sur la carte SD"));
    }
    rebuildGenres();
    rebuildFilter();
    drawStartupStatus("Calcul du stockage...");
    refreshStorageIfChanged();
    if (safeMode) showToast(L("Mode sans échec"));

    // Sans aucun catalogue local, on telecharge meme si la verification auto est desactivee.
    if (!safeMode && (gAutoCheckUpdates || !gCatalogLoaded)) startCatalogDownload(gCatalogLoaded ? gCatalog.catalogVersion : 0);

    drawStartupStatus("Vérification des jeux installés...");
    syncInstalledCiaGames();
    if (gPrefs.startOnLibrary) {
        goToPage(kPageLibrary);
        gTabIndicator = static_cast<float>(kPageLibrary) * kTabWidth;
    }
    gLastInputTime = osGetTime();
    aptHookCookie aptCookie;
    aptHook(&aptCookie, onAptEvent, nullptr);
    while (aptMainLoop() && !gQuit) {
        applyDownloadedCatalog();
        handleInput();
        updateAnimation();
        if (hidKeysDown()) invalidateUpdateCache();  // recalcul seulement apres une action
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        flushRetiredTileSheets();
        flushRetiredScreenshots();
        C2D_TextBufClear(gTextBuffer);
        drawTopScreen();
        drawBottomScreen();
        C3D_FrameEnd(0);
    }

    setScreensOff(false);
    aptUnhook(&aptCookie);
    // Les nouveautes vues sont memorisees aussi quand on quitte depuis la boutique.
    if (gCurrentPage == kPageStore) saveSeenGameIds();
    stopScreenshotCache();
    stopCatalogDownload();
    if (gHomeBlocked) aptSetHomeAllowed(true);
    shutdownGraphics();
    if (powerReady) ptmuExit();
    if (gRomfsReady) romfsExit();
    if (gRelaunchTitleId != 0) aptSetChainloader(gRelaunchTitleId, MEDIATYPE_SD);
    return 0;
}

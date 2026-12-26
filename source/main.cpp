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

enum Page : int {
    kPageStore = 0,
    kPageLibrary,
    kPageUpdates,
    kPageStorage,
    kPageSettings,
};

constexpr const char* kTabLabels[kPageCount] = {"Boutique", "Jeux", "Màj", "Stockage", "Réglages"};

// Palette : un fond sombre neutre, une seule couleur d'accent, des couleurs
// d'etat reservees aux statuts.
constexpr u32 kBg = C2D_Color32(13, 17, 28, 255);
constexpr u32 kBgTop = C2D_Color32(24, 33, 56, 255);
constexpr u32 kBgBottom = C2D_Color32(10, 13, 22, 255);
constexpr u32 kShadow = C2D_Color32(7, 8, 11, 255);
constexpr u32 kSurface = C2D_Color32(28, 36, 56, 255);
constexpr u32 kSurface2 = C2D_Color32(39, 44, 62, 255);
constexpr u32 kBorder = C2D_Color32(70, 84, 118, 255);
constexpr u32 kText = C2D_Color32(246, 248, 252, 255);
constexpr u32 kMutedDefault = C2D_Color32(196, 204, 222, 255);
constexpr u32 kFaintDefault = C2D_Color32(158, 168, 192, 255);
u32 kMuted = kMutedDefault;
u32 kFaint = kFaintDefault;
constexpr u32 kAccent = C2D_Color32(82, 168, 255, 255);
constexpr u32 kAccentDim = C2D_Color32(28, 52, 88, 255);
constexpr u32 kOnAccent = C2D_Color32(8, 18, 32, 255);
constexpr u32 kWhite = C2D_Color32(255, 255, 255, 235);
constexpr u32 kOk = C2D_Color32(96, 198, 132, 255);
constexpr u32 kWarn = C2D_Color32(240, 186, 78, 255);
constexpr u32 kInfo = C2D_Color32(116, 156, 240, 255);
constexpr u32 kBad = C2D_Color32(228, 100, 100, 255);
constexpr u32 kOther = C2D_Color32(92, 100, 128, 255);

constexpr u32 kTilePalette[6] = {
    C2D_Color32(206, 108, 84, 255), C2D_Color32(86, 142, 206, 255), C2D_Color32(92, 166, 126, 255),
    C2D_Color32(164, 122, 196, 255), C2D_Color32(204, 160, 80, 255), C2D_Color32(80, 160, 170, 255),
};

// Mise en page de l'ecran du bas.
constexpr float kTabBarHeight = 32.0f;
constexpr float kTabWidth = 64.0f;
constexpr float kFooterY = 208.0f;
constexpr float kChipY = 40.0f;
constexpr float kChipHeight = 22.0f;
constexpr float kStoreListTop = 70.0f;
constexpr float kStoreRowHeight = 27.0f;
constexpr std::size_t kStoreRows = 5;
constexpr float kStoreDetailBackX = 16.0f;
constexpr float kStoreDetailFormatX = 76.0f;
constexpr float kStoreDetailDownloadX = 166.0f;
constexpr float kStoreDetailButtonY = 174.0f;
constexpr float kStoreDetailButtonH = 26.0f;
constexpr float kLibraryListTop = 70.0f;
constexpr float kLibraryRowHeight = 27.0f;
constexpr std::size_t kLibraryRows = 5;
constexpr float kFavoriteHitX = 274.0f;
constexpr float kPanelButtonX = 95.0f;
constexpr float kPanelButtonY = 142.0f;
constexpr float kPanelButtonW = 130.0f;
constexpr float kPanelButtonH = 26.0f;
constexpr float kRefreshButtonX = 10.0f;
constexpr float kRefreshButtonY = 164.0f;
constexpr float kRefreshButtonW = 300.0f;
constexpr float kRefreshButtonH = 32.0f;
constexpr float kGameUpdateButtonX = 166.0f;
constexpr float kGameUpdateButtonW = 144.0f;
constexpr float kLangFrX = 22.0f;
constexpr float kLangEnX = 162.0f;
constexpr float kLangY = 62.0f;
constexpr float kLangW = 128.0f;
constexpr float kLangH = 18.0f;
constexpr float kClearCacheX = 10.0f;
constexpr float kClearCacheY = 174.0f;
constexpr float kClearCacheW = 300.0f;
constexpr float kClearCacheH = 26.0f;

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
bool gDeleteSavesOnUninstall = false;
bool gStoreDetailOpen = false;
std::size_t gStoreDetailGameIndex = GameCatalog::kMaxGames;
std::size_t gStoreScreenshotIndex = 0;

int gCurrentPage = kPageStore;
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

// Les textes de l'interface sont ecrits en francais dans le code ; L() renvoie la
// version anglaise quand la langue choisie est l'anglais.
struct Translation {
    const char* fr;
    const char* en;
};
constexpr Translation kTranslations[] = {
    {"Disponible", "Available"},
    {"Indisponible", "Unavailable"},
    {"Bientôt", "Coming soon"},
    {"En dev.", "In dev."},
    {"En développement", "In development"},
    {"Terminé", "Finished"},
    {"Arrêté", "Discontinued"},
    {"Inconnu", "Unknown"},
    {"Compatible", "Compatible"},
    {"Non compatible", "Incompatible"},
    {"Non vérifié", "Unverified"},
    {"Retiré des favoris", "Removed from favorites"},
    {"Échec de l'écriture sur la carte SD", "SD card write failed"},
    {"Limite de favoris atteinte", "Favorites limit reached"},
    {"Ajouté aux favoris", "Added to favorites"},
    {"Nom, genre ou description", "Name, genre or description"},
    {"Annuler", "Cancel"},
    {"Cache catalogue  %s", "Catalog cache  %s"},
    {"Capture indisponible", "Screenshot unavailable"},
    {"Téléchargement indisponible", "Download unavailable"},
    {"Jeu ajouté à la file", "Game added to queue"},
    {"Jeu déjà dans la file", "Game is already queued"},
    {"File de téléchargements pleine", "Download queue is full"},
    {"File terminée", "Queue finished"},
    {"File", "Queue"},
    {"File : %u paquet(s)", "Queue: %u package(s)"},
    {"Réinstallation via A uniquement", "Use A to confirm a reinstall"},
    {"Format", "Format"},
    {"Genre", "Genre"},
    {"Effacer", "Clear"},
    {"Chercher", "Search"},
    {"Manifeste indisponible", "Manifest unavailable"},
    {"Aucune version publiée", "No published version"},
    {"Nouvelle version disponible", "New version available"},
    {"Hub à jour", "Hub up to date"},
    {"Synchronisation", "Syncing"},
    {"En ligne", "Online"},
    {"Hors ligne", "Offline"},
    {"Cache du %02u/%02u", "Cached %02u/%02u"},
    {"Catalogue absent", "No catalog"},
    {"Catalogue local", "Local catalog"},
    {"Aucune information", "No information"},
    {"Aucune description.", "No description."},
    {"Favori", "Favorite"},
    {"Chargement du catalogue", "Loading catalog"},
    {"Connexion en cours...", "Connecting..."},
    {"Catalogue indisponible", "Catalog unavailable"},
    {"Vérifiez la connexion Wi-Fi, puis actualisez.", "Check your Wi-Fi connection, then refresh."},
    {"Aucun résultat", "No results"},
    {"Aucun jeu ne correspond à la recherche ou aux filtres.", "No game matches the search or filters."},
    {"Aucun jeu installé", "No installed games"},
    {"Les jeux installés apparaîtront ici.", "Installed games will appear here."},
    {"Mise à jour", "Update"},
    {"À jour", "Up to date"},
    {"VERSION INSTALLÉE", "INSTALLED VERSION"},
    {"VERSION DU CATALOGUE", "CATALOG VERSION"},
    {"Inconnue", "Unknown"},
    {"TAILLE SUR LA CARTE SD", "SIZE ON SD CARD"},
    {"Dernière version  %s", "Latest version  %s"},
    {"Minimum requis  %s", "Minimum required  %s"},
    {"Connectez-vous pour vérifier les versions.", "Connect to check versions."},
    {"JEUX", "GAMES"},
    {"mises à jour", "updates"},
    {"mise à jour", "update"},
    {"disponible", "available"},
    {"Aucune donnée", "No data"},
    {"Carte SD indisponible", "SD card unavailable"},
    {"Insérez une carte SD pour voir l'espace disponible.", "Insert an SD card to see free space."},
    {"CARTE SD", "SD CARD"},
    {"libres", "free"},
    {"%s utilisés (%u %%)", "%s used (%u %%)"},
    {"Jeux installés  %s", "Installed games  %s"},
    {"Genre : %s", "Genre: %s"},
    {"Tous", "All"},
    {"Rechercher", "Search"},
    {"Favoris", "Favorites"},
    {"Réessayer", "Retry"},
    {"Réinitialiser", "Reset"},
    {"Aucun catalogue valide n'est chargé.", "No valid catalog is loaded."},
    {"Le catalogue dépasse la limite de taille.", "The catalog exceeds the size limit."},
    {"Le catalogue reçu est invalide.", "The downloaded catalog is invalid."},
    {"Signature du catalogue invalide.", "Catalog signature is invalid."},
    {"Le catalogue distant est plus ancien; cache conservé.", "The remote catalog is older; cached catalog kept."},
    {"Catalogue trop volumineux", "Catalog too large"},
    {"Catalogue invalide", "Invalid catalog"},
    {"Aucun jeu à découvrir", "No games to discover"},
    {"Modifiez la recherche ou les filtres.", "Change the search or filters."},
    {"Jeu %u sur %u", "Game %u of %u"},
    {"%u jeu(x) installé(s)", "%u installed game(s)"},
    {"Installée %s  ·  Dernière %s", "Installed %s  ·  Latest %s"},
    {"Installée %s", "Installed %s"},
    {"JEUX INSTALLÉS", "INSTALLED GAMES"},
    {"Tout est à jour", "Everything is up to date"},
    {"%u mise(s) à jour disponible(s)", "%u update(s) available"},
    {"Actualisation...", "Refreshing..."},
    {"Actualiser", "Refresh"},
    {"Télécharger la mise à jour", "Download update"},
    {"Notes de version", "Release notes"},
    {"Télécharger", "Download"},
    {"Installer CIA", "Install CIA"},
    {"Format .3dsx", ".3dsx format"},
    {"Format .cia", ".cia format"},
    {"Installation CIA...", "Installing CIA..."},
    {"Vérification SHA-256...", "Verifying SHA-256..."},
    {"Fiche du jeu", "Game details"},
    {"Retour", "Back"},
    {"Épisodes", "Episodes"},
    {"Captures d’écran", "Screenshots"},
    {"Aucune capture publiée", "No screenshots published"},
    {"Chargement de la capture...", "Loading screenshot..."},
    {"Ouvrir la fiche", "Open details"},
    {"Télécharger .3dsx", "Download .3dsx"},
    {"Jeu installé", "Game installed"},
    {"Échec de l'installation", "Installation failed"},
    {"Désinstallation indisponible", "Uninstall unavailable"},
    {"Jeu supprimé, bibliothèque à actualiser", "Game removed; refresh library"},
    {"Boutique", "Store"},
    {"A classer", "Uncategorized"},
    {"Arcade / labyrinthe", "Arcade / maze"},
    {"Total %s", "Total %s"},
    {"Ép. %u", "Ep. %u"},
    {"Titre CIA introuvable", "CIA title not found"},
    {"Lancement CIA impossible", "Cannot launch CIA"},
    {"Compatibilité non vérifiée", "Compatibility is unverified"},
    {"Modèle de console indisponible", "Console model unavailable"},
    {"Clavier de recherche indisponible", "Search keyboard unavailable"},
    {"Téléchargement terminé", "Download complete"},
    {"Téléchargement  %u %%", "Downloading  %u %%"},
    {"Reste %s", "%s left"},
    {"Calcul du débit...", "Calculating speed..."},
    {"Jeu déjà installé", "Game already installed"},
    {"Déjà installé", "Already installed"},
    {"Installer", "Install"},
    {"Réinstallation", "Reinstall"},
    {"Réinstaller", "Reinstall"},
    {"Voulez-vous réinstaller cette application ?", "Do you want to reinstall this app?"},
    {"Catalogue plus ancien. Continuer ?", "Older catalog version. Continue?"},
    {"Oui", "Yes"},
    {"Non", "No"},
    {"Réinstallation annulée", "Reinstallation cancelled"},
    {"Mise à jour annulée", "Update cancelled"},
    {"Une version plus récente est déjà installée", "A newer version is already installed"},
    {"Mettre à jour", "Update"},
    {"Hub mis à jour", "Hub updated"},
    {"Échec de la mise à jour du Hub", "Hub update failed"},
    {"Màj Hub", "Update Hub"},
    {"Màj Jeux", "Update Games"},
    {"Captures", "Screenshots"},
    {"Téléchargement...", "Downloading..."},
    {"Aucune mise à jour", "No update available"},
    {"Mise à jour installée", "Update installed"},
    {"Échec, version précédente conservée", "Failed; previous version kept"},
    {"Cache catalogue", "Catalog cache"},
    {"Vider le cache", "Clear cache"},
    {"Cache vidé", "Cache cleared"},
    {"Échec du vidage du cache", "Failed to clear cache"},
    {"Fichier vérifié", "File verified"},
    {"Espace libre", "Free space"},
    {"Espace utilisé", "Used space"},
    {"Capacité totale", "Total capacity"},
    {"Jeux installés", "Installed games"},
    {"Les mesures s'afficheront ici.", "Measurements will appear here."},
    {"Synchronisation...", "Syncing..."},
    {"Jeux", "Games"},
    {"Màj", "Updates"},
    {"Stockage", "Storage"},
    {"Réglages", "Settings"},
    {"Onglets", "Tabs"},
    {"Quitter", "Quit"},
    {"Divers", "Mixed"},
    {"LANGUE", "LANGUAGE"},
    {"Vérification auto", "Auto-check updates"},
    {"Format par défaut", "Default format"},
    {"Tri boutique", "Store sorting"},
    {"Contraste élevé", "High contrast"},
    {"Texte agrandi", "Larger text"},
    {"Réglages enregistrés", "Settings saved"},
    {"Hasard", "Random"},
    {"Reprendre", "Resume"},
    {"Toucher", "Tap"},
    {"Y : conserver les sauvegardes", "Y: keep saves"},
    {"Y : supprimer les sauvegardes", "Y: delete saves"},
    {"Sauvegardes CIA gérées par le système", "CIA saves are managed by the system"},
    {"Exportation des sauvegardes échouée", "Save export failed"},
    {"Restauration des sauvegardes impossible", "Could not restore saves"},
    {"Jeu désinstallé, sauvegardes conservées", "Game uninstalled; saves kept"},
    {"Aucun jeu récemment joué", "No recently played game"},
    {"Découvrir des jeux", "Browse games"},
    {"Activée", "On"},
    {"Désactivée", "Off"},
    {"Nom", "Name"},
    {"Taille", "Size"},
    {"Date", "Date"},
    {"Nouveau", "New"},
    {"Statut", "Status"},
    {"Langue", "Language"},
    {"Langue enregistrée", "Language saved"},
    {"Choisissez la langue de l'interface.", "Choose the interface language."},
    {"Appuyez sur A ou touchez un bouton pour changer.", "Press A or tap a button to change."},
    {"Chargeur Homebrew indisponible", "Homebrew loader unavailable"},
    {"Fichier de jeu introuvable", "Game file not found"},
    {"A pour confirmer la désinstallation", "Press A to confirm uninstall"},
    {"Désinstallation annulée", "Uninstall cancelled"},
    {"Jeu désinstallé", "Game uninstalled"},
    {"Échec de la désinstallation", "Uninstall failed"},
    {"Jeu désinstallé, dossier non supprimé", "Game uninstalled; folder could not be removed"},
    {"Restauration de la désinstallation échouée", "Uninstall rollback failed"},
    {"Aucun fichier de jeu trouvé", "Game file not found"},
    {"Lancer", "Launch"},
    {"Retirer", "Remove"},
    {"Désinstaller", "Uninstall"},
    {"Confirmer la désinstallation", "Confirm uninstall"},
    {"Tout mettre à jour", "Update all"},
    {"Tout màj", "Update all"},
    {"Mises à jour terminées", "Updates finished"},
    {"Mise à jour suivante...", "Next update..."},
    {"Installation en cours...", "Installation in progress..."},
    {"Liste des jeux installés illisible", "Installed games list unreadable"},
    {"Jeu indisponible", "Game unavailable"},
    {"Format inconnu", "Unknown format"},
    {"Pas de version .3dsx", "No .3dsx version"},
    {"Informations du jeu incomplètes", "Incomplete game information"},
    {"Format différent de l'installation", "Format differs from installed one"},
    {"Déjà à jour", "Already up to date"},
    {"Annulé", "Cancelled"},
    {"Espace SD insuffisant", "Not enough SD space"},
    {"Espace SD indisponible", "SD free space unavailable"},
    {"Téléchargement échoué", "Download failed"},
    {"Écriture SD impossible", "SD write failed"},
    {"Taille du fichier inattendue", "Unexpected file size"},
    {"Fichier corrompu (SHA-256)", "Corrupted file (SHA-256)"},
    {"Fichier introuvable sur le serveur", "File not found on server"},
    {"Erreur de certificat HTTPS", "HTTPS certificate error"},
    {"Connexion trop lente", "Connection too slow"},
    {"Connexion impossible", "Cannot connect"},
    {"Installation impossible", "Installation failed"},
    {"Service AM indisponible", "AM service unavailable"},
    {"CIA invalide", "Invalid CIA"},
    {"CIA d'un autre jeu", "CIA belongs to another game"},
    {"Démarrage de l'installation refusé", "Install start refused"},
    {"Le système a refusé le CIA", "System rejected the CIA"},
    {"Écriture de l'installation échouée", "Install write failed"},
    {"Lecture du CIA impossible", "Could not read the CIA"},
    {"Mémoire insuffisante", "Not enough memory"},
    {"Finalisation du CIA échouée", "Could not finalize the CIA"},
    {"Installé, liste non mise à jour", "Installed, list not updated"},
    {"Impossible de remplacer l'ancienne version", "Cannot replace old version"},
    {"Liste des jeux non mise à jour", "Games list not updated"},
    {"Manifeste du Hub invalide", "Invalid Hub manifest"},
    {"B : annuler", "B: cancel"},
    {"Téléchargement suivant", "Next download"},
    {"Mode sans échec", "Safe mode"},
    {"Téléchargement %u %% · %s/s · reste %s", "Downloading %u %% · %s/s · %s left"},
    {"Catalogue plus ancien", "Older catalog"},
    {"Installé", "Installed"},
    {"Autre", "Other"},
    {"Téléchargement annulé", "Download cancelled"},
    {"Annulé — reprise possible", "Cancelled — can resume"},
    {"Tampon de téléchargement indisponible", "Download buffer unavailable"},
    {"Buffer SD indisponible", "SD buffer unavailable"},
    {"Vérification SHA indisponible", "SHA verification unavailable"},
};

constexpr std::size_t kTranslationIndexCapacity = 512;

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
            return kTranslations[entryIndex].en;
        }
        slot = (slot + 1) & (kTranslationIndexCapacity - 1);
    }
    return fr;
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

// Les petites tailles et les positions fractionnaires rendent le texte flou
// (la police est une texture filtree). On impose une taille minimale lisible
// et on aligne chaque texte sur un pixel entier.
// La police systeme fait 30 px de haut a l'echelle 1.0. Si la hauteur finale n'est
// pas un nombre entier de pixels, chaque glyphe est re-echantillonne (filtre
// lineaire) et devient flou : on arrondit donc a un nombre entier de pixels.
// Taille voulue en pixels (hauteur de ligne utilisee par la mise en page).
int nominalPx(float scale) {
    if (gLargeText) scale *= 1.12f;
    const int px = static_cast<int>(scale * 30.0f + 0.5f);
    return px < 13 ? 13 : px;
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

// Rectangle aux coins legerement arrondis.
void fillRound(float x, float y, float width, float height, u32 color) {
    float r = 7.0f;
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

// Les surfaces recoivent automatiquement ombre et lisere.
void drawCard(float x, float y, float width, float height, u32 color) {
    if (color != kSurface) {
        fillRound(x, y, width, height, color);
        return;
    }
    fillRound(x, y, width, height, kBorder);
    fillRound(x + 1, y + 1, width - 2, height - 2, color);
}

void drawCardOutlined(float x, float y, float width, float height, u32 fill, u32 border) {
    fillRound(x, y + 3, width, height, kShadow);
    fillRound(x, y, width, height, border);
    fillRound(x + 1, y + 1, width - 2, height - 2, fill);
}

void drawPill(float x, float y, float width, float height, u32 color) {
    const float radius = height / 2.0f;
    drawRect(x + radius, y, width - height, height, color);
    C2D_DrawCircleSolid(x + radius, y + radius, kDepth + gDepthOffset, radius, color);
    C2D_DrawCircleSolid(x + width - radius, y + radius, kDepth + gDepthOffset, radius, color);
}

// Applique un facteur d'opacité (0..1) à une couleur C2D_Color32.
u32 withAlpha(u32 color, float factor) {
    if (factor < 0.0f) factor = 0.0f;
    if (factor > 1.0f) factor = 1.0f;
    const u32 alpha = static_cast<u32>(static_cast<float>(color >> 24) * factor);
    return (color & 0x00FFFFFFu) | (alpha << 24);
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
    if (bytes >= kGi) {
        const u64 tenths = bytes * 10 / kGi;
        std::snprintf(out, capacity, gLang == 0 ? "%u,%u Go" : "%u.%u GB",
                      static_cast<unsigned>(tenths / 10), static_cast<unsigned>(tenths % 10));
    } else if (bytes >= kMi) {
        const u64 tenths = bytes * 10 / kMi;
        std::snprintf(out, capacity, gLang == 0 ? "%u,%u Mo" : "%u.%u MB",
                      static_cast<unsigned>(tenths / 10), static_cast<unsigned>(tenths % 10));
    } else if (bytes >= kKi) {
        std::snprintf(out, capacity, gLang == 0 ? "%u Ko" : "%u KB", static_cast<unsigned>(bytes / kKi));
    } else {
        std::snprintf(out, capacity, gLang == 0 ? "%u o" : "%u B", static_cast<unsigned>(bytes));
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

bool matchesFilters(const CatalogGame& game) {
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

void sortCatalogIndicesByStatus(std::size_t* indices, std::size_t count) {
    for (std::size_t i = 1; i < count; ++i) {
        const std::size_t current = indices[i];
        std::size_t position = i;
        while (position > 0) {
            const CatalogGame& left = gCatalog.games[current];
            const CatalogGame& right = gCatalog.games[indices[position - 1]];
            bool before = false;
            if (gStoreSortMode == 1) before = std::strcmp(left.name, right.name) < 0;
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
std::size_t groupMembers(std::size_t position, std::size_t* out, std::size_t capacity) {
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
    return count;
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
    std::size_t members[6]{};
    const std::size_t count = groupMembers(gStoreSel, members, 6);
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
    std::size_t members[16];
    const std::size_t count = groupMembers(position, members, 16);
    for (std::size_t i = 0; i < count; ++i) {
        if (isFavorite(gCatalog.games[members[i]].id)) return true;
    }
    return false;
}

// Un favori sur une ligne regroupee s'applique a tous les jeux du groupe.
void toggleGroupFavorite(std::size_t position) {
    std::size_t members[16];
    const std::size_t count = groupMembers(position, members, 16);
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
    std::snprintf(count, sizeof(count), "%u %s%s", static_cast<unsigned>(gFilteredCount),
                  gLang == 1 ? "result" : "résultat", gFilteredCount > 1 ? "s" : "");
    drawRight(count, 305, 16, 0.42f, gFilteredCount ? kMuted : kBad);
    const char* shown = gSearchQuery;  // fin du texte visible si la saisie est longue
    while (*shown && textWidth(shown, 0.47f) > 170.0f) ++shown;
    if (*shown) drawText(shown, 37, 16, 0.47f, kText);
    else drawText(gLang == 1 ? "Search..." : "Rechercher...", 42, 16, 0.47f, kFaint);
    if ((gFrame / 30) % 2 == 0) drawRect(38 + textWidth(shown, 0.47f), 15, 2, 16, kAccent);

    KeyRect keys[kKeyCount];
    buildKeyboard(keys);
    for (const KeyRect& k : keys) {
        const bool pressed = k.value == gFlashKey && static_cast<unsigned>(gFrame) < gFlashUntil;
        const bool special = k.value == '\b' || k.value == '\f';
        const u32 fill = pressed || k.value == '\n' ? kAccent : special ? kAccentDim : kSurface2;
        const u32 ink = pressed || k.value == '\n' ? kOnAccent : kText;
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
        if (k.value == '\f') std::snprintf(label, sizeof(label), "%s", gLang == 1 ? "Clear" : "Vider");
        if (k.value == ' ') std::snprintf(label, sizeof(label), "%s", gLang == 1 ? "space" : "espace");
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
    startNextQueuedPackage();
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
    if (getGamePackageState() != GamePackageState::Idle) return;
    if (!startHubUpdateDownload(&gHubManifest)) showToast(L("Téléchargement indisponible"));
}

void requestSelectedGameUpdate() {
    if (!gInstalledGamesLoaded || gLibrarySel >= gInstalledGames.count) return;
    if (getGamePackageState() != GamePackageState::Idle) return;
    const CatalogGame* update = nullptr;
    if (!findGameUpdate(gLibrarySel, &update) || !update) {
        showToast(L("Aucune mise à jour"));
        return;
    }
    const char* format = gInstalledGames.games[gLibrarySel].format[0] ? gInstalledGames.games[gLibrarySel].format : "3dsx";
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
    if (getGamePackageState() != GamePackageState::Idle) return;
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
    if (!fileExists) {
        showToast(L("Aucun fichier de jeu trouvé"));
        return;
    }
    if (!exportGameSaves(installed.id)) {
        showToast(L("Exportation des sauvegardes échouée"));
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
    if (getGamePackageState() != GamePackageState::Idle) return;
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
        *color = kAccent;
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

void drawSpinner(float x, float y) {
    const float phase = static_cast<float>(gFrame) * 0.22f;
    for (unsigned i = 0; i < 3; ++i) {
        const float wave = std::sin(phase - static_cast<float>(i) * 0.9f);
        const float offsetY = -wave * 2.2f;
        const u32 color = wave > 0.35f ? kAccent : (wave > -0.25f ? kText : kFaint);
        C2D_DrawCircleSolid(x + static_cast<float>(i) * 9.0f, y + offsetY, kDepth, 2.6f, color);
    }
}

void drawDotLabel(float x, float y, u32 dot, const char* label, float scale, u32 color) {
    C2D_DrawCircleSolid(x + 3.5f, y + lineHeight(scale) / 2.0f, kDepth, 3.2f, dot);
    drawText(label, x + 12.0f, y, scale, color);
}

void drawStatusPill(float x, float y, float width, const char* label, u32 dot) {
    drawPill(x, y, width, 20, kSurface2);
    const float textScale = 0.33f;
    const float contentWidth = 12.0f + textWidth(label, textScale);
    const float start = x + (width - contentWidth) / 2.0f;
    C2D_DrawCircleSolid(start + 3.5f, y + 10.0f, kDepth, 3.2f, dot);
    drawText(label, start + 12.0f, y + (20.0f - lineHeight(textScale)) / 2.0f, textScale, kText);
}

void drawButton(float x, float y, float width, float height, const char* label, bool enabled) {
    fillRound(x, y + 3, width, height, kShadow);
    fillRound(x, y, width, height, enabled ? kAccent : kSurface2);
    const float scale = 0.42f;
    drawCentered(label, x + width / 2.0f, y + (height - lineHeight(scale)) / 2.0f, scale,
                 enabled ? kOnAccent : kFaint);
}

void drawChip(float x, float y, float width, const char* label, bool active, bool strong) {
    const u32 fill = strong ? kAccent : (active ? kAccentDim : kSurface2);
    const u32 color = strong ? kOnAccent : (active ? kAccent : kMuted);
    drawPill(x, y + 2, width, kChipHeight, kShadow);
    drawPill(x, y, width, kChipHeight, active || strong ? kAccent : kBorder);
    drawPill(x + 1, y + 1, width - 2, kChipHeight - 2, fill);
    char fitted[64];
    fitText(label, width - 16.0f, 0.34f, fitted, sizeof(fitted));
    drawCentered(fitted, x + width / 2.0f, y + (kChipHeight - lineHeight(0.34f)) / 2.0f, 0.34f, color);
}

struct Hint {
    const char* key;
    const char* label;
};

float drawHint(float x, float y, const Hint& hint) {
    const float keyWidth = textWidth(hint.key, 0.30f) + 10.0f;
    const char* label = L(hint.label);
    drawCard(x, y, keyWidth, 14, kSurface2);
    drawText(hint.key, x + 5.0f, y + 2.0f, 0.30f, kText);
    drawText(label, x + keyWidth + 5.0f, y + 1.5f, 0.32f, kMuted);
    return x + keyWidth + 5.0f + textWidth(label, 0.32f) + 14.0f;
}

void drawTile(float x, float y, float size, const char* id, const char* name) {
    drawCard(x, y, size, size, tileColor(id));
    char letter[8];
    tileInitial(name, letter);
    const float scale = size > 80.0f ? 1.5f : 0.9f;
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
    C2D_DrawRectangle(0, 0, kDepth, kTopWidth, 34, kSurface2, kSurface2, kSurface, kSurface);
    drawRect(0, 34, kTopWidth, 1, kBorder);
    C2D_DrawRectangle(0, 35, kDepth, kTopWidth, 2, kAccent, kAccentDim, kAccent, kAccentDim);
    drawCard(16, 8, 18, 18, kAccent);
    drawCentered("F", 25, 9.5f, 0.5f, kOnAccent);
    drawBold("Flash Games Hub", 44, 9, 0.55f, kText);

    const char* label = "";
    u32 color = kFaint;
    connectionStatus(&label, &color);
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
    drawRect(362, 11, 20, 11, kFaint);
    drawRect(382, 14, 2, 5, kFaint);
    drawRect(363, 12, 18, 9, kSurface);
    drawRect(364, 13, 16.0f * (battery > 5 ? 5 : battery) / 5.0f, 7,
             charging ? kInfo : (battery <= 1 ? kBad : kOk));
    // Signal Wi-Fi (0 a 3).
    const u8 wifi = osGetWifiStrength();
    for (int i = 0; i < 3; ++i)
        drawRect(345.0f + i * 4.0f, 19.0f - i * 3.0f, 3, 3.0f + i * 3.0f, i < wifi ? kText : kBorder);
    char clock[8] = "";
    const std::time_t now = std::time(nullptr);
    if (const std::tm* t = std::localtime(&now))
        std::snprintf(clock, sizeof(clock), "%02d:%02d", t->tm_hour, t->tm_min);
    drawRight(clock, 339, 11, 0.36f, kText);

    const float scale = 0.30f;
    const float right = 331.0f - textWidth(clock, 0.36f);
    char fitted[64];
    fitText(label, right - 200.0f, scale, fitted, sizeof(fitted));
    const float width = textWidth(fitted, scale);
    drawText(fitted, right - width, 12.0f, scale, kMuted);
    C2D_DrawCircleSolid(right - width - 8.0f, 17.0f, kDepth, 3.4f, color);
}

void drawTopFooter(const Hint* hints, int count) {
    drawRect(20, 216, 360, 1, kBorder);
    const GamePackageState packageState = getGamePackageState();
    if (packageState == GamePackageState::Downloading) {
        // Barre de progression sur l'ecran du haut (comme sur l'ecran du bas).
        float fill = 360.0f * gProgressAnim;
        if (fill > 360.0f) fill = 360.0f;
        drawRect(20, 215, 360, 3, kSurface2);
        if (fill > 0.5f) drawRect(20, 215, fill, 3, kAccent);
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
            std::snprintf(status, sizeof(status), L("Téléchargement %u %% · %s/s · reste %s"),
                          total ? static_cast<unsigned>(downloaded * 100 / total) : 0u,
                          speed, remaining);
        }
        char fitted[160];
        fitText(status, 350, 0.32f, fitted, sizeof(fitted));
        drawText(fitted, 24, 222, 0.32f, kMuted);
        return;
    }
    float x = 20.0f;
    for (int i = 0; i < count; ++i) x = drawHint(x, 222, hints[i]);
}

void drawTopMessage(const char* title, const char* message) {
    // Pastille d'état au-dessus du message (état vide / erreur).
    C2D_DrawCircleSolid(kTopWidth / 2.0f, 64, kDepth, 20, kSurface2);
    C2D_DrawCircleSolid(kTopWidth / 2.0f, 64, kDepth, 17, kSurface);
    C2D_DrawCircleSolid(kTopWidth / 2.0f - 9.0f, 64, kDepth, 2.6f, kFaint);
    C2D_DrawCircleSolid(kTopWidth / 2.0f, 64, kDepth, 2.6f, kAccent);
    C2D_DrawCircleSolid(kTopWidth / 2.0f + 9.0f, 64, kDepth, 2.6f, kFaint);
    drawCentered(title, kTopWidth / 2.0f, 98, 0.6f, kText);
    drawCentered(message, kTopWidth / 2.0f, 128, 0.38f, kMuted);
}

void drawGameDetail(const CatalogGame& game) {
    constexpr float tile = 104.0f;
    const float enterOffset = (1.0f - gPreviewAnim) * 14.0f;
    const float tileX = 20.0f + enterOffset;
    drawTile(tileX, 50, tile, game.id, game.name);
    if (gStoreScreenshotSheet) {
        const C2D_Image image = C2D_SpriteSheetGetImage(gStoreScreenshotSheet, 0);
        if (image.subtex && image.subtex->width && image.subtex->height) {
            const float scale = std::min(tile / image.subtex->width, tile / image.subtex->height);
            C2D_DrawImageAt(image, tileX + (tile - image.subtex->width * scale) * 0.5f,
                            50.0f + (tile - image.subtex->height * scale) * 0.5f,
                            kDepth - gDepthOffset, nullptr, scale, scale);
        }
    }
    drawStatusPill(tileX, 162, tile, statusText(game.status), statusColor(game.status));

    const float columnX = 138.0f + enterOffset;
    constexpr float columnWidth = 242.0f;
    char fitted[128];
    fitText(game.name[0] ? game.name : game.id, columnWidth, 0.62f, fitted, sizeof(fitted));
    drawBold(fitted, columnX, 47, 0.62f, kText);

    char meta[160];
    if (game.developer[0] && game.genre[0]) {
        std::snprintf(meta, sizeof(meta), "%s  ·  %s", game.developer, localizedGenre(game.genre));
    } else if (game.developer[0]) std::snprintf(meta, sizeof(meta), "%s", game.developer);
    else if (game.genre[0]) std::snprintf(meta, sizeof(meta), "%s", localizedGenre(game.genre));
    else std::snprintf(meta, sizeof(meta), "%s", L("Aucune information"));
    fitText(meta, columnWidth, 0.36f, fitted, sizeof(fitted));
    drawText(fitted, columnX, 75, 0.36f, kAccent);

    const char* localizedDescription = gLang == 1 && game.descriptionEn[0] ? game.descriptionEn : game.description;
    if (localizedDescription[0]) {
        drawWrapped(cachedWrap(gTopDescriptionWrap, localizedDescription, columnWidth, 0.37f, 4), columnX, 97, 15.0f, 0.37f, kMuted);
    } else {
        drawText(L("Aucune description."), columnX, 97, 0.37f, kFaint);
    }

    drawDotLabel(columnX, 160, compatibilityColor(game.compatibility3ds), "3DS", 0.33f, kMuted);
    drawText(compatibilityText(game.compatibility3ds), columnX + 40, 160, 0.33f, kText);
    drawDotLabel(columnX, 176, compatibilityColor(game.compatibilityNew3ds), "New 3DS", 0.33f, kMuted);
    drawText(compatibilityText(game.compatibilityNew3ds), columnX + 66, 176, 0.33f, kText);

    char details[128];
    char size[24];
    const char* selectedFormat = selectedStoreFormat(&game);
    const u32 selectedBytes = std::strcmp(selectedFormat, "cia") == 0 ? game.ciaSizeBytes : game.sizeBytes;
    std::snprintf(details, sizeof(details), "%s  ·  .%s", game.version[0] ? game.version : "", selectedFormat);
    if (selectedBytes > 0) {
        formatSize(selectedBytes, size, sizeof(size));
        const std::size_t used = std::strlen(details);
        std::snprintf(details + used, sizeof(details) - used, "  ·  %s", size);
    }
    drawText(details, columnX, 194, 0.33f, kMuted);
    if (isFavorite(game.id)) {
        C2D_DrawCircleSolid(380.0f - textWidth(L("Favori"), 0.33f) - 8.0f, 199.0f, kDepth, 3.4f, kAccent);
        drawRight(L("Favori"), 380, 194, 0.33f, kAccent);
    }
}

void drawGroupDetail(std::size_t position) {
    std::size_t members[6];
    const std::size_t count = groupMembers(position, members, 6);
    if (count == 0) return;
    const CatalogGame& first = gCatalog.games[members[0]];
    const bool mixed = gGroupMixed[position];
    char title[96];
    seriesKey(first, title, sizeof(title));

    const float enterOffset = (1.0f - gPreviewAnim) * 14.0f;
    const float tileX = 20.0f + enterOffset;
    drawTile(tileX, 50, 104.0f, first.id, title);
    drawTileIcon(&first, tileX, 50, 104.0f);
    drawStatusPill(tileX, 162, 104.0f, mixed ? L("Divers") : statusText(first.status),
                   mixed ? kInfo : statusColor(first.status));

    const float columnX = 138.0f + enterOffset;
    char fitted[128];
    fitText(title, 242, 0.62f, fitted, sizeof(fitted));
    drawBold(fitted, columnX, 47, 0.62f, kText);

    char meta[160];
    std::snprintf(meta, sizeof(meta), "%s (%u)%s%s", L("Tous"), static_cast<unsigned>(gGroupCount[position]),
                  first.genre[0] ? "  ·  " : "", localizedGenre(first.genre));
    fitText(meta, 242, 0.36f, fitted, sizeof(fitted));
    drawText(fitted, columnX, 75, 0.36f, kAccent);

    for (std::size_t i = 0; i < count; ++i) {
        const CatalogGame& game = gCatalog.games[members[i]];
        const float y = 100.0f + static_cast<float>(i) * 18.0f;
        C2D_DrawCircleSolid(columnX + 3.5f, y + 7.0f, kDepth, 3.2f, statusColor(game.status));
        fitText(game.name[0] ? game.name : game.id, 150, 0.37f, fitted, sizeof(fitted));
        drawText(fitted, columnX + 12.0f, y, 0.37f, kText);
        drawRight(statusText(game.status), 380, y, 0.37f, kMuted);
    }
}

void drawTopStore() {
    if (!gCatalogLoaded || gCatalog.count == 0) {
        if (gDownloading) {
            drawTopMessage(L("Chargement du catalogue"), L("Connexion en cours..."));
            drawSpinner(191, 152);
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
            drawCentered(gCatalogDiagnostic, kTopWidth / 2.0f, 150, 0.34f, kWarn);
        return;
    }
    const CatalogGame* game = activeStoreGame();
    if (!game) {
        drawTopMessage(L("Aucun résultat"), L("Aucun jeu ne correspond à la recherche ou aux filtres."));
        return;
    }
    if (gStoreDetailOpen) {
        drawCardOutlined(20, 48, 360, 162, kSurface, kBorder);
        char fitted[128];
        fitText(game->name, 330, 0.56f, fitted, sizeof(fitted));
        drawText(fitted, 34, 58, 0.56f, kText);
        drawCard(34, 82, 332, 112, kSurface2);
        if (gStoreScreenshotSheet) {
            const C2D_Image image = C2D_SpriteSheetGetImage(gStoreScreenshotSheet, 0);
            if (image.subtex && image.subtex->width && image.subtex->height) {
                const float scale = std::min(324.0f / image.subtex->width, 104.0f / image.subtex->height);
                C2D_DrawImageAt(image, std::floor(200.0f - image.subtex->width * scale * 0.5f + 0.5f),
                                std::floor(86.0f + (104.0f - image.subtex->height * scale) * 0.5f + 0.5f),
                                kDepth, nullptr, scale, scale);
            }
            if (game->screenshotCount > 1) {
                char countLabel[16];
                std::snprintf(countLabel, sizeof(countLabel), "< %u/%u >", static_cast<unsigned>(gStoreScreenshotIndex + 1),
                              static_cast<unsigned>(game->screenshotCount));
                drawPill(308, 174, 52, 14, kSurface);
                drawCentered(countLabel, 334, 175.5f, 0.27f, kText);
            }
        } else if (game->screenshotCount == 0 && !game->cover[0]) {
            drawCentered(L("Aucune capture publiée"), 200, 128, 0.38f, kMuted);
        } else if (gScreenshotLoading) {
            drawSpinner(191, 122);
            drawCentered(L("Chargement de la capture..."), 200, 136, 0.36f, kMuted);
        } else {
            drawCentered(L("Capture indisponible"), 200, 128, 0.38f, kMuted);
        }
        return;
    }
    if (!gStoreDetailOpen && gGroupCount[gStoreSel] > 1) drawGroupDetail(gStoreSel);
    else drawGameDetail(*game);
}

void drawKeyValue(float x, float y, const char* key, const char* value) {
    drawText(key, x, y, 0.30f, kFaint);
    drawText(value, x, y + 12, 0.42f, kText);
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

    drawTile(20, 50, 104, installed.id, displayName);
    drawTileIcon(current, 20, 50, 104);
    drawStatusPill(20, 162, 104, update ? L("Mise à jour") : L("À jour"), update ? kAccent : kOk);

    constexpr float columnX = 138.0f;
    char fitted[128];
    fitText(displayName, 242, 0.62f, fitted, sizeof(fitted));
    drawBold(fitted, columnX, 47, 0.62f, kText);

    char size[24];
    drawKeyValue(columnX, 86, L("VERSION INSTALLÉE"), installed.version);
    drawKeyValue(columnX, 118, L("VERSION DU CATALOGUE"), current && current->version[0] ? current->version : L("Inconnue"));
    if (installed.sizeBytes > 0) formatSize(installed.sizeBytes, size, sizeof(size));
    else std::snprintf(size, sizeof(size), "-");
    drawKeyValue(columnX, 150, L("TAILLE SUR LA CARTE SD"), size);
    if (isFavorite(installed.id)) {
        C2D_DrawCircleSolid(376, 197, kDepth, 3.5f, kAccent);
        drawRight(L("Favori"), 368, 191, 0.32f, kAccent);
    }
}

void drawTopUpdates() {
    drawCardOutlined(20, 48, 252, 162, kSurface, kBorder);
    drawText("FLASH GAMES HUB", 34, 58, 0.30f, kFaint);
    drawBold(kHubVersion, 34, 70, 0.8f, kText);

    const char* status = "";
    u32 color = kMuted;
    hubStatus(&status, &color);
    drawStatusPill(34, 104, 150, status, color);

    if (gHubManifestLoaded && gHubManifest.published) {
        char line[96];
        std::snprintf(line, sizeof(line), L("Dernière version  %s"), gHubManifest.latestVersion);
        drawText(line, 34, 130, 0.34f, kText);
        std::snprintf(line, sizeof(line), L("Minimum requis  %s"), gHubManifest.minimumSupportedVersion);
        drawText(line, 34, 144, 0.34f, kMuted);
    }
    if (gHubManifestLoaded && gHubManifest.releaseNotes[0]) {
        drawWrapped(cachedWrap(gNotesWrap, gHubManifest.releaseNotes, 224, 0.32f, 3), 34, 164, 13.0f, 0.32f, kMuted);
    } else if (!gHubManifestLoaded) {
        drawText(L("Connectez-vous pour vérifier les versions."), 34, 130, 0.34f, kMuted);
    }

    drawCardOutlined(284, 48, 96, 162, kSurface, kBorder);
    drawCentered(L("JEUX"), 332, 58, 0.30f, kFaint);
    if (gInstalledGamesLoaded) {
        const std::size_t updates = countGameUpdates();
        char number[16];
        std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(updates));
        drawCentered(number, 332, 88, 1.3f, updates ? kAccent : kText);
        drawCentered(updates > 1 ? L("mises à jour") : L("mise à jour"), 332, 138, 0.33f, kMuted);
        drawCentered(L("disponible"), 332, 152, 0.33f, kMuted);
    } else {
        drawCentered("-", 332, 88, 1.3f, kFaint);
        drawCentered(L("Aucune donnée"), 332, 138, 0.33f, kMuted);
    }
    std::size_t updateIndex = InstalledGameList::kMaxGames;
    const CatalogGame* updateGame = nullptr;
    if (firstGameUpdate(&updateIndex, &updateGame) && updateGame) {
        char updateLine[96];
        std::snprintf(updateLine, sizeof(updateLine), "%.56s  %.11s -> %.11s", updateGame->name,
                      gInstalledGames.games[updateIndex].version, updateGame->version);
        char fitted[96];
        fitText(updateLine, 238, 0.30f, fitted, sizeof(fitted));
        drawText(fitted, 34, 190, 0.30f, kAccent);
    }
}

void drawTopStorage() {
    if (!gStorageAvailable) {
        drawTopMessage(L("Carte SD indisponible"), L("Insérez une carte SD pour voir l'espace disponible."));
        return;
    }
    drawCardOutlined(20, 48, 360, 162, kSurface, kBorder);
    drawText(L("CARTE SD"), 36, 58, 0.30f, kFaint);

    char value[32];
    formatSize(gStorageFreeBytes, value, sizeof(value));
    drawBold(value, 36, 72, 0.95f, kText);
    drawText(L("libres"), 40 + textWidth(value, 0.95f), 90, 0.38f, kMuted);

    const u64 used = gStorageTotalBytes > gStorageFreeBytes ? gStorageTotalBytes - gStorageFreeBytes : 0;
    const unsigned percent = gStorageTotalBytes ? static_cast<unsigned>(used * 100 / gStorageTotalBytes) : 0;
    const float ratio = gStorageTotalBytes ? static_cast<float>(used) / static_cast<float>(gStorageTotalBytes) : 0.0f;
    drawCard(36, 124, 328, 12, kSurface2);
    if (ratio > 0.0f) {
        float fill = 328.0f * ratio;
        if (fill < 6.0f) fill = 6.0f;
        // Barre segmentée : jeux (accent), cache (bleu), reste de la carte (gris).
        drawCard(36, 124, fill, 12, kOther);
        if (gStorageTotalBytes) {
            auto segment = [&](u64 bytes) {
                float w = 328.0f * static_cast<float>(bytes) / static_cast<float>(gStorageTotalBytes);
                if (bytes > 0 && w < 6.0f) w = 6.0f;
                return w > fill ? fill : w;
            };
            const float cacheEnd = segment(gCachedInstalledBytes + gCachedCatalogDataBytes);
            const float gamesEnd = segment(gCachedInstalledBytes);
            if (cacheEnd > 0.0f) drawCard(36, 124, cacheEnd, 12, kInfo);
            if (gamesEnd > 0.0f) drawCard(36, 124, gamesEnd, 12, kAccent);
        }
    }

    char usedText[32];
    char totalText[32];
    char line[64];
    formatSize(used, usedText, sizeof(usedText));
    formatSize(gStorageTotalBytes, totalText, sizeof(totalText));
    std::snprintf(line, sizeof(line), L("%s utilisés (%u %%)"), usedText, percent);
    drawText(line, 36, 144, 0.34f, percent >= 90 ? kBad : (percent >= 75 ? kWarn : kMuted));
    std::snprintf(line, sizeof(line), L("Total %s"), totalText);
    drawRight(line, 364, 144, 0.34f, kMuted);

    {
        const u64 known = gCachedInstalledBytes + gCachedCatalogDataBytes;
        const u64 otherBytes = used > known ? used - known : 0;
        const char* names[3] = {L("Jeux"), L("Cache"), L("Autre")};
        const u64 sizes[3] = {gCachedInstalledBytes, gCachedCatalogDataBytes, otherBytes};
        const u32 colors[3] = {kAccent, kInfo, kOther};
        for (int i = 0; i < 3; ++i) {
            const float lx = 36.0f + static_cast<float>(i) * 112.0f;
            char sizeText[24];
            formatSize(sizes[i], sizeText, sizeof(sizeText));
            C2D_DrawCircleSolid(lx + 3.5f, 177.0f, kDepth, 3.4f, colors[i]);
            drawText(names[i], lx + 12.0f, 171.0f, 0.32f, kMuted);
            drawText(sizeText, lx + 12.0f, 186.0f, 0.38f, kText);
        }
    }
}

void drawTopSettings() {
    drawCardOutlined(20, 48, 360, 162, kSurface, kBorder);
    drawText(L("LANGUE"), 36, 58, 0.30f, kFaint);
    drawBold(gLang == 0 ? "Français" : "English", 36, 72, 0.8f, kText);
    drawText(L("Appuyez sur A ou touchez un bouton pour changer."), 36, 112, 0.34f, kMuted);
    char line[64];
    std::snprintf(line, sizeof(line), "Flash Games Hub  v%s", kHubVersion);
    drawText(line, 36, 184, 0.34f, kFaint);
}

void drawTopScreen() {
    C2D_TargetClear(gTop, kBg);
    C2D_SceneBegin(gTop);
    C2D_DrawRectangle(0, 0, kDepth, kTopWidth, kScreenHeight, kBgTop, kBgTop, kBgBottom, kBgBottom);
    drawTopHeader();

    static const Hint storeHints[] = {{"A", "Ouvrir la fiche"}, {"X", "Chercher"}, {"Y", "Genre"}, {"SELECT", "Favoris"}};
    static const Hint storeFormatHints[] = {{"A", "Ouvrir la fiche"}, {"X", "Chercher"}, {"Y", "Format"}, {"SELECT", "Favoris"}};
    static const Hint storeDetailHints[] = {{"A", "Télécharger"}, {"B", "Retour"}, {"X", "File"}, {"SELECT", "Favori"}};
    static const Hint storeDetailFormatHints[] = {{"A", "Télécharger"}, {"B", "Retour"}, {"X", "File"}, {"Y", "Format"}};
    static const Hint storeFavoriteHints[] = {{"A", "Favori"}, {"X", "Chercher"}, {"Y", "Genre"}, {"SELECT", "Favoris"}};
    static const Hint libraryHints[] = {{"A", "Lancer"}, {"X", "Màj"}, {"Y", "Favori"}, {"B", "Désinstaller"}};
    static const Hint updatesHints[] = {{"A", "Actualiser"}, {"L R", "Onglets"}, {"START", "Quitter"}};
    static const Hint updatesHubHints[] = {{"A", "Màj Hub"}, {"X", "Actualiser"}, {"Y", "Tout màj"}, {"L R", "Onglets"}};
    static const Hint updatesGameHints[] = {{"A", "Màj Jeux"}, {"X", "Actualiser"}, {"L R", "Onglets"}, {"START", "Quitter"}};
    static const Hint storageHints[] = {{"A", "Vider le cache"}, {"L R", "Onglets"}, {"START", "Quitter"}};
    static const Hint settingsHints[] = {{"A", "Langue"}, {"L R", "Onglets"}, {"START", "Quitter"}};

    switch (gCurrentPage) {
        case kPageStore:
            drawTopStore();
            if (gStoreDetailOpen) {
                const CatalogGame* active = activeStoreGame();
                const bool dual = hasCiaPackage(active) && hasPackageFormat(active, "3dsx");
                drawTopFooter(dual ? storeDetailFormatHints : storeDetailHints, 4);
            } else {
                drawTopFooter(hasCiaPackage(selectedStoreGame()) ? storeFormatHints :
                              (selectedStoreGame() && selectedStoreGame()->downloadUrl[0] ? storeHints : storeFavoriteHints), 4);
            }
            break;
        case kPageLibrary:
            drawTopLibrary();
            drawTopFooter(libraryHints, 4);
            break;
        case kPageUpdates:
            drawTopUpdates();
            if (hubUpdateAvailable()) drawTopFooter(updatesHubHints, 4);
            else if (firstGameUpdate(nullptr, nullptr)) drawTopFooter(updatesGameHints, 4);
            else drawTopFooter(updatesHints, 3);
            break;
        case kPageSettings:
            drawTopSettings();
            drawTopFooter(settingsHints, 3);
            break;
        default:
            drawTopStorage();
            drawTopFooter(storageHints, 3);
            break;
    }
}

// ---------------------------------------------------------------------------
// Ecran du bas
// ---------------------------------------------------------------------------

void drawTabBar() {
    drawRect(0, 0, kBottomWidth, kTabBarHeight, kSurface);
    drawRect(0, kTabBarHeight, kBottomWidth, 1, kBorder);
    drawCard(gTabIndicator + 6.0f, 4.0f, kTabWidth - 12.0f, kTabBarHeight - 8.0f, kSurface2);
    const float scale = 0.36f;
    for (int i = 0; i < kPageCount; ++i) {
        const float x = static_cast<float>(i) * kTabWidth;
        drawCentered(L(kTabLabels[i]), x + kTabWidth / 2.0f, (kTabBarHeight - lineHeight(scale)) / 2.0f - 1.0f, scale,
                     i == gCurrentPage ? kText : kMuted);
    }
    drawRect(gTabIndicator + 14.0f, kTabBarHeight - 3.0f, kTabWidth - 28.0f, 3, kAccent);

    const unsigned pending = static_cast<unsigned>(countGameUpdates()) + (hubUpdateAvailable() ? 1u : 0u);
    if (pending > 0) {
        const float bx = 2.0f * kTabWidth + kTabWidth - 11.0f;
        C2D_DrawCircleSolid(bx, 9.0f, kDepth, 6.0f, kAccent);
        char count[8];
        std::snprintf(count, sizeof(count), "%u", pending > 9 ? 9u : pending);
        drawCentered(count, bx, 9.0f - lineHeight(0.28f) / 2.0f, 0.28f, kOnAccent);
    }
}

void drawBottomFooter(const char* idleText) {
    drawRect(0, kFooterY, kBottomWidth, 1, kBorder);
    const GamePackageState packageState = getGamePackageState();
    const bool packageDownloading = packageState == GamePackageState::Downloading;
    if (gToastFrames > 0) {
        char fitted[128];
        fitText(gToast, 224.0f, 0.33f, fitted, sizeof(fitted));
        const float pillW = textWidth(fitted, 0.33f) + 18.0f;
        // Apparition en glissant, disparition en fondu.
        const float fade = gToastFrames < 24 ? static_cast<float>(gToastFrames) / 24.0f : 1.0f;
        const float rise = gToastFrames > 138 ? static_cast<float>(gToastFrames - 138) : 0.0f;
        drawPill(10, 213 + rise, pillW, 20, withAlpha(kAccentDim, fade));
        drawText(fitted, 19, 217 + rise, 0.33f, withAlpha(kAccent, fade));
    } else if (gDownloading || packageDownloading || packageState == GamePackageState::Verifying ||
               packageState == GamePackageState::Installing) {
        drawSpinner(16, 223);
        if (packageState == GamePackageState::Verifying) {
            drawText(L("Vérification SHA-256..."), 34, 217, 0.34f, kMuted);
            drawCard(12, 234, 296, 4, kSurface2);
            const float segment = 80.0f;
            const float position = std::fmod(static_cast<float>(gFrame) * 4.0f, 296.0f + segment) - segment;
            const float from = position < 0.0f ? 0.0f : position;
            const float to = position + segment > 296.0f ? 296.0f : position + segment;
            if (to - from > 2.0f) drawCard(12 + from, 234, to - from, 4, kAccent);
        } else if (packageState == GamePackageState::Installing) {
            drawText(L("Installation CIA..."), 34, 217, 0.34f, kMuted);
            drawCard(12, 234, 296, 4, kSurface2);
            const float segment = 80.0f;
            const float position = std::fmod(static_cast<float>(gFrame) * 4.0f, 296.0f + segment) - segment;
            const float from = position < 0.0f ? 0.0f : position;
            const float to = position + segment > 296.0f ? 296.0f : position + segment;
            if (to - from > 2.0f) drawCard(12 + from, 234, to - from, 4, kAccent);
        } else if (packageDownloading) {
            u64 downloaded = 0;
            u64 total = 0;
            getGamePackageProgress(&downloaded, &total);
            const u64 boundedDownloaded = total && downloaded > total ? total : downloaded;
            const unsigned percent = total ? static_cast<unsigned>((boundedDownloaded * 100) / total) : 0;
            char progress[160];
            char fitted[128];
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
            if (total > 0) {
                char dlSize[24];
                char totSize[24];
                formatSize(downloaded, dlSize, sizeof(dlSize));
                formatSize(total, totSize, sizeof(totSize));
                if (gDownloadBytesPerSecond > 0) {
                    std::snprintf(progress, sizeof(progress), "%u %% · %s / %s · %s/s · %s",
                                  percent, dlSize, totSize, speed, estimate);
                } else {
                    std::snprintf(progress, sizeof(progress), "%u %% · %s / %s · %s",
                                  percent, dlSize, totSize, estimate);
                }
            } else {
                std::snprintf(progress, sizeof(progress), L("Téléchargement  %u %%"), percent);
            }
            if (gCurrentPage == kPageUpdates) {
                std::snprintf(progress, sizeof(progress), "%u %% · %s", percent, L("B : annuler"));
            }
            fitText(progress, 222.0f, 0.29f, fitted, sizeof(fitted));
            drawText(fitted, 34, 216, 0.29f, kMuted);
            // Bouton d'annulation toujours accessible au toucher (le .part est conservé).
            drawPill(262, 212, 48, 18, kSurface2);
            drawCentered(L("Annuler"), 286, 212 + (18 - lineHeight(0.28f)) / 2.0f, 0.28f, kText);
            drawCard(12, 234, 296, 4, kSurface2);
            if (gProgressAnim > 0.005f) {
                float fill = 296.0f * gProgressAnim;
                if (fill < 6.0f) fill = 6.0f;
                drawCard(12, 234, fill, 4, kAccent);
            }
        } else {
            drawText(L("Synchronisation..."), 34, 217, 0.34f, kMuted);
        }
    } else if (idleText) {
        drawText(idleText, 12, 219, 0.34f, kMuted);
    }
}

void drawScrollbar(float top, float height, std::size_t count, std::size_t rows, float scrollAnim) {
    if (count <= rows) return;
    drawCard(309, top, 3, height, kSurface2);
    float thumb = height * static_cast<float>(rows) / static_cast<float>(count);
    if (thumb < 14.0f) thumb = 14.0f;
    const float travel = height - thumb;
    float ratio = scrollAnim / static_cast<float>(count - rows);
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 1.0f) ratio = 1.0f;
    const float offset = travel * ratio;
    drawCard(309, top + offset, 3, thumb, kMuted);
}

void drawPanelMessage(const char* title, const char* message) {
    drawCardOutlined(10, 52, 300, 140, kSurface, kBorder);
    drawPill(130, 62, 60, 5, kAccent);
    drawCentered(title, 160, 76, 0.56f, kText);
    WrappedText wrapped{};
    wrapText(message, 276.0f, 0.42f, 3, &wrapped);
    for (int i = 0; i < static_cast<int>(wrapped.count); ++i)
        drawCentered(wrapped.lines[i], 160, 104 + i * 17, 0.42f, kMuted);
}

void drawFavoriteMarker(float x, float y, bool favorite, u32 rowColor) {
    if (favorite) {
        C2D_DrawCircleSolid(x, y, kDepth, 4.0f, kAccent);
    } else {
        C2D_DrawCircleSolid(x, y, kDepth, 4.0f, kFaint);
        C2D_DrawCircleSolid(x, y, kDepth, 2.6f, rowColor);
    }
}

void drawBottomStoreDetail() {
    const CatalogGame* game = activeStoreGame();
    if (!game) {
        drawBottomFooter(nullptr);
        return;
    }
    drawCardOutlined(10, 42, 300, 164, kSurface, kBorder);
    char fitted[128];
    fitText(game->name, 194, 0.47f, fitted, sizeof(fitted));
    drawText(fitted, 20, 49, 0.47f, kText);
    drawRight(statusText(game->status), 278, 52, 0.30f, statusColor(game->status));
    drawFavoriteMarker(292, 57, isFavorite(game->id), kSurface);

    std::size_t members[6]{};
    const std::size_t count = gStoreSel < gFilteredCount ? groupMembers(gStoreSel, members, 6) : 0;
    float descriptionY = 72.0f;
    if (count > 1) {
        drawText(L("Épisodes"), 20, 68, 0.28f, kFaint);
        const float chipWidth = 44.0f;
        for (std::size_t i = 0; i < count; ++i) {
            const float x = 18.0f + static_cast<float>(i) * 48.0f;
            const CatalogGame& episode = gCatalog.games[members[i]];
            char episodeLabel[16];
            std::snprintf(episodeLabel, sizeof(episodeLabel), L("Ép. %u"),
                          episode.episode ? episode.episode : static_cast<unsigned>(i + 1));
            drawButton(x, 82, chipWidth, 20, episodeLabel, members[i] == gStoreDetailGameIndex);
        }
        descriptionY = 106.0f;
    }

    const char* localizedDescription = gLang == 1 && game->descriptionEn[0] ? game->descriptionEn : game->description;
    const char* description = localizedDescription[0] ? localizedDescription : L("Aucune description.");
    const WrappedText& wrappedDescription =
        cachedWrap(gDescriptionWrap, description, 272, 0.33f, count > 1 ? 2 : 3);
    drawWrapped(wrappedDescription, 20, descriptionY, 11.5f, 0.33f, kMuted);
    drawText(L("Captures d’écran"), 20, 130, 0.28f, kFaint);
    drawCard(18, 141, 284, 24, kSurface2);
    if (game->screenshotCount == 0 && !game->cover[0]) {
        drawCentered(L("Aucune capture publiée"), 160, 149, 0.30f, kMuted);
    } else if (gStoreScreenshotSheet) {
        const C2D_Image image = C2D_SpriteSheetGetImage(gStoreScreenshotSheet, 0);
        if (image.subtex && image.subtex->width && image.subtex->height) {
            const float scale = std::min(280.0f / image.subtex->width, 22.0f / image.subtex->height);
            C2D_DrawImageAt(image, 160.0f - image.subtex->width * scale * 0.5f,
                            142.0f + (22.0f - image.subtex->height * scale) * 0.5f,
                            kDepth, nullptr, scale, scale);
        }
        if (game->screenshotCount > 1) {
            drawText("<", 24, 146, 0.38f, kText);
            drawText(">", 288, 146, 0.38f, kText);
            char countLabel[16];
            std::snprintf(countLabel, sizeof(countLabel), "%u/%u", static_cast<unsigned>(gStoreScreenshotIndex + 1),
                          static_cast<unsigned>(game->screenshotCount));
            drawRight(countLabel, 282, 148, 0.25f, kText);
        }
    } else if (gScreenshotLoading) {
        drawSpinner(151, 153);
    } else if (gScreenshotFailed) {
        drawCentered(L("Capture indisponible"), 160, 149, 0.30f, kMuted);
    } else {
        drawCentered(L("Capture indisponible"), 160, 149, 0.30f, kMuted);
    }

    drawButton(kStoreDetailBackX, kStoreDetailButtonY, 54, kStoreDetailButtonH, L("Retour"), true);
    const bool dualFormat = storeGameCanChooseFormat(game);
    const float downloadX = dualFormat ? kStoreDetailDownloadX : kStoreDetailFormatX;
    const float downloadWidth = dualFormat ? 136.0f : 226.0f;
    if (dualFormat) {
        drawButton(kStoreDetailFormatX, kStoreDetailButtonY, 84, kStoreDetailButtonH,
                   L(gStoreCiaFormat ? "Format .cia" : "Format .3dsx"), true);
    }
    const InstalledGame* installed = findInstalledGame(game->id);
    const char* format = installed && installed->format[0] ? installed->format : selectedStoreFormat(game);
    const bool alreadyInstalled = storeGameAlreadyInstalled(game);
    const bool hasUpdate = storeGameHasUpdate(game);
    const bool canInstall = storeGameCanInstall(game, format);
    const GamePackageState packageState = getGamePackageState();
    const char* action = packageState == GamePackageState::Downloading ? L("Téléchargement...") :
                         packageState == GamePackageState::Installing ? L("Installation CIA...") :
                         hasUpdate ? L("Mettre à jour") :
                         alreadyInstalled ? L("Réinstaller") :
                         game->status == GameStatus::Development && !canInstall ? L("En développement") :
                         game->status == GameStatus::Finished ? L("Terminé") :
                         (std::strcmp(format, "cia") == 0 ? L("Installer CIA") : L("Télécharger .3dsx"));
    drawButton(downloadX, kStoreDetailButtonY, downloadWidth, kStoreDetailButtonH, action,
               canInstall && packageState == GamePackageState::Idle);
    char queueLabel[48];
    std::snprintf(queueLabel, sizeof(queueLabel), L("File : %u paquet(s)"),
                  static_cast<unsigned>(gDownloadQueueCount));
    drawBottomFooter(queueLabel);
}

void drawBottomStore() {
    if (gStoreDetailOpen) {
        drawBottomStoreDetail();
        return;
    }
    char label[96];
    std::snprintf(label, sizeof(label), L("Genre : %s"),
                  gGenreFilterIndex == 0 ? L("Tous") : localizedGenre(gGenres[gGenreFilterIndex - 1]));
    drawChip(10, kChipY, 86, label, gGenreFilterIndex > 0, false);
    fitText(gSearchQuery[0] ? gSearchQuery : L("Rechercher"), 91.0f, 0.34f, label, sizeof(label));
    drawChip(100, kChipY, 91, label, gSearchQuery[0] != 0, false);
    drawChip(195, kChipY, 54, L("Favoris"), false, gFavoritesOnly);
    drawChip(253, kChipY, 57, L("Hasard"), false, true);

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
        if (gDownloading) {
            drawSpinner(150, 156);
        } else {
            drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH, L("Réessayer"), true);
        }
        drawBottomFooter(nullptr);
        return;
    }
    if (gFilteredCount == 0) {
        drawPanelMessage(L("Aucun résultat"), L("Modifiez la recherche ou les filtres."));
        drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH, L("Réinitialiser"), true);
        drawBottomFooter(nullptr);
        return;
    }

    for (std::size_t row = 0; row < kStoreRows && gStoreScroll + row < gFilteredCount; ++row)
        drawCard(10, kStoreListTop + static_cast<float>(row) * kStoreRowHeight, 294, kStoreRowHeight - 3, kSurface);
    {
        // Surbrillance unique qui glisse d'une ligne a l'autre (au lieu de sauter).
        float highlight = gStoreSelAnim - static_cast<float>(gStoreScroll);
        if (highlight < 0.0f) highlight = 0.0f;
        if (highlight > static_cast<float>(kStoreRows - 1)) highlight = static_cast<float>(kStoreRows - 1);
        drawCardOutlined(10, kStoreListTop + highlight * kStoreRowHeight, 294, kStoreRowHeight - 3, kSurface2, kBorder);
    }
    for (std::size_t row = 0; row < kStoreRows; ++row) {
        const std::size_t position = gStoreScroll + row;
        if (position >= gFilteredCount) break;
        const CatalogGame& game = gCatalog.games[gFiltered[position]];
        const bool selected = position == gStoreSel;
        const float y = kStoreListTop + static_cast<float>(row) * kStoreRowHeight;
        const u32 rowColor = selected ? kSurface2 : kSurface;
        drawTileIcon(&game, 13, y + 2.0f, 20.0f);

        char fitted[96];
        const std::size_t members = gGroupCount[position];
        char title[96];
        if (members > 1) seriesKey(game, title, sizeof(title));
        else std::snprintf(title, sizeof(title), "%s", game.name);
        fitText(title, 150, 0.42f, fitted, sizeof(fitted));
        drawText(fitted, 38, y + 2, 0.42f, selected ? kText : kMuted);
        char sub[128];
        if (members > 1) {
            std::snprintf(sub, sizeof(sub), "%s (%u)  ·  %s", L("Tous"), static_cast<unsigned>(members),
                          localizedGenre(game.genre));
        } else {
            if (isNewGame(game.id)) {
                std::snprintf(sub, sizeof(sub), "%s · %s", L("Nouveau"), localizedGenre(game.genre));
            } else {
                std::snprintf(sub, sizeof(sub), "%s", localizedGenre(game.genre));
            }
        }
        fitText(sub, 150, 0.30f, fitted, sizeof(fitted));
        drawText(fitted, 38, y + 13, 0.30f, kFaint);

        const bool mixed = members > 1 && gGroupMixed[position];
        const bool isInstalled = members <= 1 && findInstalledGame(game.id) != nullptr;
        const bool hasUpdate = isInstalled && storeGameHasUpdate(&game);
        const char* status = mixed ? L("Divers") :
                             hasUpdate ? L("Mise à jour") :
                             isInstalled ? L("Installé") : statusText(game.status);
        const u32 statusDot = mixed ? kInfo : hasUpdate ? kAccent : isInstalled ? kOk : statusColor(game.status);
        const float statusWidth = textWidth(status, 0.31f);
        drawRight(status, 266, y + 7, 0.31f, kMuted);
        C2D_DrawCircleSolid(266.0f - statusWidth - 8.0f, y + 12.5f, kDepth, 3.0f, statusDot);
        drawFavoriteMarker(287, y + 12, groupIsFavorite(position), rowColor);
        drawText("›", 297, y + 4, 0.42f, selected ? kAccent : kFaint);
    }
    if (gFilteredCount > 0) {
        float selRel = gStoreSelAnim - static_cast<float>(gStoreScroll);
        if (selRel < 0.0f) selRel = 0.0f;
        if (selRel > static_cast<float>(kStoreRows - 1)) selRel = static_cast<float>(kStoreRows - 1);
        drawRect(11, kStoreListTop + selRel * kStoreRowHeight + 6.0f, 2.0f, kStoreRowHeight - 15.0f, kAccent);
    }
    drawScrollbar(kStoreListTop, static_cast<float>(kStoreRows) * kStoreRowHeight - 3.0f, gFilteredCount, kStoreRows, gStoreScrollAnim);

    char count[48];
    std::snprintf(count, sizeof(count), L("Jeu %u sur %u"), static_cast<unsigned>(gStoreSel + 1), static_cast<unsigned>(gFilteredCount));
    drawBottomFooter(count);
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
    drawCardOutlined(10, 42, 300, 24, kSurface, kBorder);
    if (recent < gInstalledGames.count) {
        const InstalledGame& game = gInstalledGames.games[recent];
        const CatalogGame* catalogGame = findCatalogGame(game.id);
        char label[96];
        fitText(catalogGame && catalogGame->name[0] ? catalogGame->name : game.id,
                202.0f, 0.35f, label, sizeof(label));
        drawText(L("Reprendre"), 18, 47, 0.31f, kAccent);
        drawText(label, 92, 47, 0.35f, kText);
        drawRight(L("Toucher"), 296, 47, 0.30f, kMuted);
    } else {
        drawText(L("Aucun jeu récemment joué"), 18, 47, 0.33f, kMuted);
    }
    if (!gInstalledGamesLoaded || gInstalledGames.count == 0) {
        drawPanelMessage(L("Aucun jeu installé"), L("Les jeux installés apparaîtront ici."));
        drawButton(kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH, L("Découvrir des jeux"), true);
        drawBottomFooter(nullptr);
        return;
    }
    for (std::size_t row = 0; row < kLibraryRows && gLibraryScroll + row < gInstalledGames.count; ++row)
        drawCard(10, kLibraryListTop + static_cast<float>(row) * kLibraryRowHeight, 294, kLibraryRowHeight - 3, kSurface);
    {
        // Surbrillance unique qui glisse d'une ligne a l'autre (au lieu de sauter).
        float highlight = gLibrarySelAnim - static_cast<float>(gLibraryScroll);
        if (highlight < 0.0f) highlight = 0.0f;
        if (highlight > static_cast<float>(kLibraryRows - 1)) highlight = static_cast<float>(kLibraryRows - 1);
        drawCardOutlined(10, kLibraryListTop + highlight * kLibraryRowHeight, 294, kLibraryRowHeight - 3, kSurface2, kBorder);
    }
    for (std::size_t row = 0; row < kLibraryRows; ++row) {
        const std::size_t index = gLibraryScroll + row;
        if (index >= gInstalledGames.count) break;
        const InstalledGame& installed = gInstalledGames.games[index];
        const CatalogGame* current = nullptr;
        const bool update = findGameUpdate(index, &current);
        const bool selected = index == gLibrarySel;
        const float y = kLibraryListTop + static_cast<float>(row) * kLibraryRowHeight;
        const u32 rowColor = selected ? kSurface2 : kSurface;
        drawTileIcon(current, 13, y + 2.0f, 20.0f);

        char fitted[96];
        fitText(current && current->name[0] ? current->name : installed.id, 148, 0.42f, fitted, sizeof(fitted));
        drawText(fitted, 38, y + 2, 0.42f, selected ? kText : kMuted);

        char details[64];
        char size[24];
        if (installed.sizeBytes > 0) {
            formatSize(installed.sizeBytes, size, sizeof(size));
            std::snprintf(details, sizeof(details), "v%s  ·  %s", installed.version, size);
        } else {
            std::snprintf(details, sizeof(details), "v%s", installed.version);
        }
        fitText(details, 148, 0.30f, fitted, sizeof(fitted));
        drawText(fitted, 38, y + 13, 0.30f, kFaint);

        if (update) {
            drawPill(200, y + 5, 74, 15, kAccentDim);
            drawCentered(L("Mise à jour"), 237, y + 6.5f, 0.28f, kAccent);
        } else {
            drawRight(L("À jour"), 274, y + 7, 0.31f, kFaint);
        }
        drawFavoriteMarker(290, y + 12, isFavorite(installed.id), rowColor);
    }
    if (gInstalledGames.count > 0) {
        float selRel = gLibrarySelAnim - static_cast<float>(gLibraryScroll);
        if (selRel < 0.0f) selRel = 0.0f;
        if (selRel > static_cast<float>(kLibraryRows - 1)) selRel = static_cast<float>(kLibraryRows - 1);
        drawRect(11, kLibraryListTop + selRel * kLibraryRowHeight + 6.0f, 2.0f, kLibraryRowHeight - 15.0f, kAccent);
    }
    drawScrollbar(kLibraryListTop, static_cast<float>(kLibraryRows) * kLibraryRowHeight - 3.0f, gInstalledGames.count,
                  kLibraryRows, gLibraryScrollAnim);

    char count[48];
    std::snprintf(count, sizeof(count), L("%u jeu(x) installé(s)"), static_cast<unsigned>(gInstalledGames.count));
    drawBottomFooter(count);
}

void drawBottomUpdates() {
    const char* status = "";
    u32 statusTint = kMuted;
    hubStatus(&status, &statusTint);

    drawCardOutlined(10, 42, 300, 64, kSurface, kBorder);
    drawText("FLASH GAMES HUB", 22, 50, 0.28f, kFaint);
    drawText(status, 22, 63, 0.46f, statusTint == kMuted ? kText : statusTint);
    char line[96];
    if (gHubManifestLoaded && gHubManifest.published) {
        std::snprintf(line, sizeof(line), L("Installée %s  ·  Dernière %s"), kHubVersion, gHubManifest.latestVersion);
    } else {
        std::snprintf(line, sizeof(line), L("Installée %s"), kHubVersion);
    }
    char fitted[96];
    fitText(line, hubUpdateAvailable() ? 174.0f : 276.0f, 0.32f, fitted, sizeof(fitted));
    drawText(fitted, 22, 84, 0.32f, kMuted);

    const GamePackageState packageState = getGamePackageState();
    if (hubUpdateAvailable()) {
        drawButton(202, 56, 96, 34, L("Mettre à jour"), packageState == GamePackageState::Idle);
    }

    drawCardOutlined(10, 114, 300, 42, kSurface, kBorder);
    drawText(L("JEUX INSTALLÉS"), 22, 121, 0.28f, kFaint);
    if (!gInstalledGamesLoaded) {
        drawText(L("Aucune donnée"), 22, 134, 0.40f, kMuted);
    } else {
        const std::size_t updates = countGameUpdates();
        if (updates == 0) std::snprintf(line, sizeof(line), "%s", L("Tout est à jour"));
        else std::snprintf(line, sizeof(line), L("%u mise(s) à jour disponible(s)"), static_cast<unsigned>(updates));
        drawText(line, 22, 134, 0.40f, updates ? kAccent : kText);
    }

    std::size_t updateIndex = InstalledGameList::kMaxGames;
    const CatalogGame* updateGame = nullptr;
    if (firstGameUpdate(&updateIndex, &updateGame) && updateGame) {
        char updateLine[112];
        std::snprintf(updateLine, sizeof(updateLine), "%.72s  %.11s -> %.11s", updateGame->name,
                      gInstalledGames.games[updateIndex].version, updateGame->version);
        char fitted[112];
        fitText(updateLine, 276, 0.30f, fitted, sizeof(fitted));
        drawText(fitted, 22, 146, 0.30f, kMuted);
    }

    drawButton(kRefreshButtonX, kRefreshButtonY, 144.0f, kRefreshButtonH,
               gDownloading ? L("Actualisation...") : L("Actualiser"), !gDownloading);
    const bool hasUpdate = firstGameUpdate(nullptr, nullptr);
    const char* updateButtonLabel = packageState == GamePackageState::Downloading || packageState == GamePackageState::Installing ? L("Téléchargement...") :
                                    hasUpdate ? (countGameUpdates() > 1 ? L("Tout mettre à jour") : L("Télécharger la mise à jour")) : L("Aucune mise à jour");
    drawButton(kGameUpdateButtonX, kRefreshButtonY, kGameUpdateButtonW, kRefreshButtonH,
               updateButtonLabel, hasUpdate && packageState == GamePackageState::Idle);
    drawBottomFooter(nullptr);
}

void drawBottomStorage() {
    drawCardOutlined(10, 42, 300, 164, kSurface, kBorder);
    if (!gStorageAvailable) {
        drawCentered(L("Carte SD indisponible"), 160, 100, 0.5f, kText);
        drawCentered(L("Les mesures s'afficheront ici."), 160, 126, 0.34f, kMuted);
        drawBottomFooter(nullptr);
        return;
    }
    const u64 used = gStorageTotalBytes > gStorageFreeBytes ? gStorageTotalBytes - gStorageFreeBytes : 0;
    const char* labels[5] = {L("Espace libre"), L("Espace utilisé"), L("Capacité totale"), L("Jeux installés"), L("Cache catalogue")};
    u64 values[5] = {gStorageFreeBytes, used, gStorageTotalBytes, gCachedInstalledBytes, gCachedCatalogDataBytes};
    for (int i = 0; i < 5; ++i) {
        const float y = 47.0f + static_cast<float>(i) * 25.0f;
        char value[32];
        formatSize(values[i], value, sizeof(value));
        drawText(labels[i], 24, y + 4, 0.34f, kMuted);
        drawRight(value, 296, y + 3, 0.40f, kText);
        if (i < 4) drawRect(24, y + 22, 272, 1, kBorder);
    }
    drawButton(kClearCacheX, kClearCacheY, kClearCacheW, kClearCacheH, L("Vider le cache"), true);
    drawBottomFooter(nullptr);
}

void drawSwitch(float x, float y, bool on) {
    constexpr float w = 38.0f;
    constexpr float h = 18.0f;
    drawPill(x, y, w, h, on ? kAccent : kBorder);
    if (!on) drawPill(x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, kSurface2);
    C2D_DrawCircleSolid(on ? x + w - h / 2.0f : x + h / 2.0f, y + h / 2.0f, kDepth, 6.5f, on ? kWhite : kFaint);
}

void drawSegmented(float x, float y, float width, float height, const char* left, const char* right,
                   bool rightActive) {
    drawPill(x, y, width, height, kSurface2);
    const float half = width / 2.0f;
    drawPill(x + 2.0f + (rightActive ? half - 2.0f : 0.0f), y + 2.0f, half - 2.0f, height - 4.0f, kAccent);
    const float textY = y + (height - lineHeight(0.31f)) / 2.0f;
    drawCentered(left, x + half / 2.0f, textY, 0.31f, rightActive ? kMuted : kOnAccent);
    drawCentered(right, x + half + half / 2.0f, textY, 0.31f, rightActive ? kOnAccent : kMuted);
}

void drawBottomSettings() {
    drawCardOutlined(10, 42, 300, 166, kSurface, kBorder);
    drawText(L("LANGUE"), 22, 45, 0.30f, kFaint);
    drawButton(kLangFrX, kLangY, kLangW, kLangH, "Français", gLang == 0);
    drawButton(kLangEnX, kLangY, kLangW, kLangH, "English", gLang == 1);
    const char* sort = gStoreSortMode == 1 ? L("Nom") :
                       gStoreSortMode == 2 ? L("Taille") :
                       gStoreSortMode == 3 ? L("Date") : L("Statut");
    drawText(L("Vérification auto"), 22, 84, 0.31f, kMuted);
    for (int divider = 0; divider < 4; ++divider) drawRect(22, 102.0f + 22.0f * divider, 276, 1, kBorder);
    drawSwitch(260, 82.5f, gAutoCheckUpdates);
    drawText(L("Format par défaut"), 22, 106, 0.31f, kMuted);
    drawSegmented(190, 104, 108, 19, ".3dsx", ".cia", gDefaultCiaFormat);
    drawText(L("Tri boutique"), 22, 128, 0.31f, kMuted);
    drawPill(190, 125, 108, 19, kBorder);
    drawPill(191, 126, 106, 17, gStoreSortMode != 0 ? kAccentDim : kSurface2);
    drawCentered(sort, 244, 128, 0.31f, kText);
    drawText(L("Contraste élevé"), 22, 150, 0.31f, kMuted);
    drawSwitch(260, 148.5f, gHighContrast);
    drawText(L("Texte agrandi"), 22, 172, 0.31f, kMuted);
    drawSwitch(260, 170.5f, gLargeText);
    drawBottomFooter(nullptr);
}

void drawModal(const char* title, const char* message, const char* cancelLabel, const char* confirmLabel) {
    drawRect(0, 34, kBottomWidth, 174, C2D_Color32(0, 0, 0, 190));
    drawCardOutlined(10, 50, 300, 150, kSurface, kBorder);
    drawCentered(title, 160, 62, 0.43f, kText);
    drawWrapped(cachedWrap(gModalWrap, message, 272, 0.32f, 4), 24, 84, 12.0f, 0.32f, kMuted);
    drawButton(20, 156, 126, 28, cancelLabel, false);
    drawButton(174, 156, 126, 28, confirmLabel, true);
}

void drawBottomScreen() {
    C2D_TargetClear(gBottom, kBg);
    C2D_SceneBegin(gBottom);
    C2D_DrawRectangle(0, 0, kDepth, kBottomWidth, kScreenHeight, kBgTop, kBgTop, kBgBottom, kBgBottom);
    // Clavier en plein ecran (une confirmation reste prioritaire).
    if (gSearchKeyboardOpen && !gConfirmUninstall && !gConfirmReinstall && !gConfirmReleaseNotes) {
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
        drawModal(L("Confirmer la désinstallation"), L("A pour confirmer la désinstallation"),
                  L("Annuler"), L("Désinstaller"));
        if (selectedGameHasManagedSaves()) {
            drawButton(70, 126, 180, 20, L(gDeleteSavesOnUninstall ? "Y : supprimer les sauvegardes" :
                                          "Y : conserver les sauvegardes"), true);
        } else {
            drawCentered(L("Sauvegardes CIA gérées par le système"), 160, 130, 0.30f, kMuted);
        }
    } else if (gConfirmReinstall) {
        drawModal(L("Réinstallation"),
                  L(gConfirmReinstallOlderVersion ? "Catalogue plus ancien. Continuer ?" :
                     "Voulez-vous réinstaller cette application ?"),
                  L("Non"), L("Oui"));
    } else if (gConfirmReleaseNotes) {
        const CatalogGame* game = activeStoreGame();
        drawModal(L("Notes de version"), game ? game->releaseNotes : "",
                  L("Annuler"), L("Mettre à jour"));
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

void moveSelection(int direction) {
    if (gCurrentPage == kPageStore && gStoreDetailOpen) {
        if (gStoreSel >= gFilteredCount || gGroupCount[gStoreSel] < 2) return;
        std::size_t members[6]{};
        const std::size_t count = groupMembers(gStoreSel, members, 6);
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
    if (gCurrentPage == kPageStore) jump(&gStoreSel, gFilteredCount, kStoreRows, &gStoreScroll);
    else if (gCurrentPage == kPageLibrary && gInstalledGamesLoaded)
        jump(&gLibrarySel, gInstalledGames.count, kLibraryRows, &gLibraryScroll);
}

bool inside(const touchPosition& touch, float x, float y, float width, float height) {
    return touch.px >= x && touch.px < x + width && touch.py >= y && touch.py < y + height;
}

void cancelConfirmation() {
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
        if (inside(touch, 0, kFooterY, kBottomWidth, kScreenHeight - kFooterY)) {
            enqueueSelectedStoreGame();
        } else if (game && inside(touch, 276, 44, 34, 24)) {
            toggleFavoriteId(game->id);
        } else if (inside(touch, kStoreDetailBackX, kStoreDetailButtonY, 54, kStoreDetailButtonH)) {
            closeStoreDetail();
        } else if (inside(touch, kStoreDetailDownloadX, kStoreDetailButtonY, 136, kStoreDetailButtonH) ||
                   (!canChooseFormat &&
                    inside(touch, kStoreDetailFormatX, kStoreDetailButtonY, 226, kStoreDetailButtonH))) {
            requestSelectedStoreDownload();
        } else if (canChooseFormat &&
                   inside(touch, kStoreDetailFormatX, kStoreDetailButtonY, 84, kStoreDetailButtonH)) {
            gStoreCiaFormat = !gStoreCiaFormat;
        } else if (gStoreSel < gFilteredCount && gGroupCount[gStoreSel] > 1 &&
                   inside(touch, 18, 82, 284, 20)) {
            std::size_t members[6]{};
            const std::size_t count = groupMembers(gStoreSel, members, 6);
            const std::size_t episode = static_cast<std::size_t>((touch.px - 18) / 48);
            if (episode < count && touch.px < 18.0f + static_cast<float>(count) * 48.0f) {
                gStoreDetailGameIndex = members[episode];
                gStoreScreenshotIndex = 0;
                requestStoreScreenshot();
            }
        } else if (game && game->screenshotCount > 1 && inside(touch, 18, 141, 284, 24)) {
            gStoreScreenshotIndex = (gStoreScreenshotIndex + (touch.px < 160 ? game->screenshotCount - 1 : 1)) % game->screenshotCount;
            requestStoreScreenshot();
        }
        return;
    }
    if (inside(touch, 10, kChipY, 86, kChipHeight)) {
        cycleGenreFilter();
    } else if (inside(touch, 100, kChipY, 91, kChipHeight)) {
        editStoreSearch();
    } else if (inside(touch, 195, kChipY, 54, kChipHeight)) {
        gFavoritesOnly = !gFavoritesOnly;
        rebuildFilter();
    } else if (inside(touch, 253, kChipY, 57, kChipHeight)) {
        selectRandomStoreGame();
    } else if (gFilteredCount == 0) {
        if (inside(touch, kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH)) resetFilters();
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

void handleLibraryTouch(const touchPosition& touch) {
    if (!gInstalledGamesLoaded || gInstalledGames.count == 0) {
        if (inside(touch, kPanelButtonX, kPanelButtonY, kPanelButtonW, kPanelButtonH)) goToPage(kPageStore);
        return;
    }
    if (inside(touch, 10, 42, 300, 24)) {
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
        inside(touch, 262, 212, 48, 18)) {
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
        if (hubUpdateAvailable() && inside(touch, 202, 56, 96, 34)) {
            requestHubUpdate();
        } else if (inside(touch, kRefreshButtonX, kRefreshButtonY, 144.0f, kRefreshButtonH)) {
            if (!gDownloading) refreshCatalog();
        } else if (inside(touch, kGameUpdateButtonX, kRefreshButtonY, kGameUpdateButtonW, kRefreshButtonH)) {
            requestAllGameUpdates();
        }
    } else if (gCurrentPage == kPageStorage) {
        if (inside(touch, kClearCacheX, kClearCacheY, kClearCacheW, kClearCacheH)) clearCatalogCache();
    } else if (gCurrentPage == kPageSettings) {
        if (inside(touch, kLangFrX, kLangY, kLangW, kLangH)) setLanguage(0);
        else if (inside(touch, kLangEnX, kLangY, kLangW, kLangH)) setLanguage(1);
        else if (inside(touch, 14, 81, 292, 21)) {
            gAutoCheckUpdates = !gAutoCheckUpdates;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        } else if (inside(touch, 14, 103, 292, 21)) {
            gDefaultCiaFormat = !gDefaultCiaFormat;
            gStoreCiaFormat = gDefaultCiaFormat;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        } else if (inside(touch, 14, 125, 292, 21)) {
            gStoreSortMode = (gStoreSortMode + 1) % 4;
            rebuildFilter();
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        } else if (inside(touch, 14, 147, 292, 21)) {
            gHighContrast = !gHighContrast;
            kMuted = gHighContrast ? kText : kMutedDefault;
            kFaint = gHighContrast ? kText : kFaintDefault;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        } else if (inside(touch, 14, 169, 292, 21)) {
            gLargeText = !gLargeText;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        }
    }
}

void handleInput() {
    hidScanInput();
    const u32 down = hidKeysDown();
    const u32 held = hidKeysHeld();

    if (gSearchKeyboardOpen && !gConfirmUninstall && !gConfirmReinstall && !gConfirmReleaseNotes) {
        handleSearchKeyboard(down);
        return;
    }

    if (gConfirmUninstall || gConfirmReinstall || gConfirmReleaseNotes) {
        if (gConfirmUninstall && selectedGameHasManagedSaves() && (down & KEY_Y)) {
            gDeleteSavesOnUninstall = !gDeleteSavesOnUninstall;
        } else if (down & KEY_A) acceptConfirmation();
        else if (down & KEY_B) cancelConfirmation();
        else if (down & KEY_TOUCH) {
            touchPosition touch{};
            hidTouchRead(&touch);
            if (gConfirmUninstall && selectedGameHasManagedSaves() &&
                inside(touch, 70, 126, 180, 20)) {
                gDeleteSavesOnUninstall = !gDeleteSavesOnUninstall;
            } else if (inside(touch, 174, 156, 126, 28)) acceptConfirmation();
            else if (inside(touch, 20, 156, 126, 28)) cancelConfirmation();
        }
        return;
    }

    if (down & KEY_START) {
        if (getGamePackageState() == GamePackageState::Installing) showToast(L("Installation en cours..."));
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
            if (down & KEY_Y) {
                const CatalogGame* game = selectedStoreGame();
                if (hasCiaPackage(game) && hasPackageFormat(game, "3dsx")) {
                    gStoreCiaFormat = !gStoreCiaFormat;
                    showToast(L(gStoreCiaFormat ? "Format .cia" : "Format .3dsx"));
                } else {
                    cycleGenreFilter();
                }
            }
            if (down & KEY_B) resetFilters();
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
        if (down & KEY_B && gInstalledGamesLoaded && gLibrarySel < gInstalledGames.count) {
            if (getGamePackageState() != GamePackageState::Idle) showToast(L("Téléchargement..."));
            else gConfirmUninstall = true;
        }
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
        if (down & KEY_A) setLanguage(gLang == 0 ? 1 : 0);
        if (down & KEY_Y) {
            gAutoCheckUpdates = !gAutoCheckUpdates;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        }
        if (down & KEY_X) {
            gDefaultCiaFormat = !gDefaultCiaFormat;
            gStoreCiaFormat = gDefaultCiaFormat;
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        }
        if (down & KEY_SELECT) {
            gStoreSortMode = (gStoreSortMode + 1) % 4;
            rebuildFilter();
            showToast(saveSettings() ? L("Réglages enregistrés") : L("Échec de l'écriture sur la carte SD"));
        }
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
                showToast(failureReason[0] ? L(failureReason) : L("Échec de la mise à jour du Hub"));
            }
        } else if (packageResult.state == GamePackageState::Installed) {
            if (gQueuedPackageActive) {
                removeFirstQueuedPackage();
                gQueuedPackageActive = false;
            }
            gInstalledGamesLoaded = loadInstalledGames();
            syncInstalledCiaGames();
            if (gInstalledGamesLoaded && gLibrarySel >= gInstalledGames.count) gLibrarySel = 0;
            invalidateUpdateCache();
        } else {
            if (!packageResult.isHubUpdate && gQueuedPackageActive) {
                removeFirstQueuedPackage();
                gQueuedPackageActive = false;
            }
            if (!packageResult.isHubUpdate) {
                showToast(failureReason[0] ? L(failureReason) : L("Échec de l'installation"));
            }
        }
        gCurrentGamePackageId[0] = '\0';
        const bool hadQueuedPackage = gDownloadQueueCount > 0;
        if (!gQuit && !gQueuedPackageActive && hadQueuedPackage && startNextQueuedPackage()) {
            if (installed) showToast(L("Téléchargement suivant"));
        } else if (!packageResult.isHubUpdate && installed) {
            if (gQueueIsUpdateAll) {
                gQueueIsUpdateAll = false;
                showToast(L("Mises à jour terminées"));
            } else {
                showToast(L("Jeu installé"));
            }
        } else if (gQueueIsUpdateAll && gDownloadQueueCount == 0) {
            gQueueIsUpdateAll = false;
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
    // Pendant l'ecriture d'un CIA, le bouton HOME est desactive : l'interrompre pourrait corrompre l'installation.
    const bool installingNow = getGamePackageState() == GamePackageState::Installing;
    if (installingNow != gHomeBlocked) {
        aptSetHomeAllowed(!installingNow);
        gHomeBlocked = installingNow;
    }
    // Fermer la console pendant un telechargement couperait le Wi-Fi.
    aptSetSleepAllowed(getGamePackageState() == GamePackageState::Idle);
    auto smoothTo = [](float& current, float target, float speed) {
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
    gTabIndicator += (target - gTabIndicator) * 0.35f;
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
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TextBufClear(gTextBuffer);
    C2D_TargetClear(gTop, kBg);
    C2D_SceneBegin(gTop);
    C2D_DrawRectangle(0, 0, kDepth, kTopWidth, kScreenHeight,
                      kBgTop, kBgTop, kBgBottom, kBgBottom);
    drawBold("Flash Games Hub", 28, 88, 0.9f, kText);
    drawText(status, 28, 132, 0.42f, kMuted);
    C2D_TargetClear(gBottom, kBg);
    C2D_SceneBegin(gBottom);
    drawText("Demarrage en cours...", 18, 108, 0.42f, kMuted);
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
    drawStartupStatus("Ouverture des donnees...");
    drawStartupStatus("Lecture des parametres...");
    loadSettings();
    gStoreCiaFormat = gDefaultCiaFormat;
    std::srand(static_cast<unsigned>(osGetTime()));
    drawStartupStatus("Lecture des favoris...");
    loadFavorites();
    drawStartupStatus("Lecture de la bibliotheque...");
    gInstalledGamesLoaded = loadInstalledGames();
    drawStartupStatus("Lecture du manifeste Hub...");
    if (!safeMode && loadCachedHubManifest(&gHubManifest)) {
        gHubManifestLoaded = true;
    } else {
        gHubManifestLoaded = loadEmbeddedHubManifest();
    }
    drawStartupStatus("Verification du catalogue SD...");
    const bool hasCachedCatalog = !safeMode && loadCachedCatalog(&gCachedCatalog);
    drawStartupStatus("Verification du catalogue integre...");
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

    drawStartupStatus("Verification des jeux installes...");
    syncInstalledCiaGames();
    bool initialCiaSyncPending = false;
    while (aptMainLoop() && !gQuit) {
        applyDownloadedCatalog();
        handleInput();
        updateAnimation();
        invalidateUpdateCache();  // recalcule une seule fois par image
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        flushRetiredTileSheets();
        flushRetiredScreenshots();
        C2D_TextBufClear(gTextBuffer);
        drawTopScreen();
        drawBottomScreen();
        C3D_FrameEnd(0);
        if (initialCiaSyncPending && gCurrentPage == kPageLibrary &&
            getGamePackageState() == GamePackageState::Idle) {
            initialCiaSyncPending = false;
            syncInstalledCiaGames();
        }
    }

    stopScreenshotCache();
    stopCatalogDownload();
    if (gHomeBlocked) aptSetHomeAllowed(true);
    shutdownGraphics();
    if (powerReady) ptmuExit();
    if (gRomfsReady) romfsExit();
    if (gRelaunchTitleId != 0) aptSetChainloader(gRelaunchTitleId, MEDIATYPE_SD);
    return 0;
}

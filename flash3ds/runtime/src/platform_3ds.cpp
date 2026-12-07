#include "runtime_internal.hpp"

#include <3ds.h>
#include <citro2d.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {
const int kAudioChannelCount = 24;
const size_t kMaxSoundDataBytes = 8 * 1024 * 1024;
bool g_is_new_3ds = false;
size_t g_max_parsed_text_cache_entries = 512;
size_t g_bitmap_cache_limit = 12 * 1024 * 1024;
size_t g_preload_budget_bytes = 4 * 1024 * 1024;
GPU_TEXTURE_FILTER_PARAM g_texture_filter = GPU_LINEAR;

struct AudioVoice {
    ndspWaveBuf wave;
    void *pcm;
    uint16_t sound_id;
    uint8_t volume;
    uint32_t instance_id;
};

struct CachedParsedText {
    C2D_Text text;
    C2D_Font font;
    uint64_t last_used;
};

C3D_RenderTarget *g_target = NULL;
F3DConfig g_config = {};
bool g_graphics_ready = false;
bool g_romfs_ready = false;
bool g_audio_ready = false;
bool g_cfgu_ready = false;
C2D_Font g_system_font = NULL;
C2D_TextBuf g_text_buffer = NULL;
size_t g_text_buffer_capacity = 0;
std::map<C2D_Font, std::map<std::string, CachedParsedText>> g_parsed_text_cache;
size_t g_parsed_text_cache_entries = 0;
uint64_t g_text_clock = 0;
std::map<std::string, C2D_Font> g_custom_fonts;
std::map<std::string, std::string> g_font_aliases;
bool g_font_aliases_loaded = false;
uint8_t g_master_volume = 100;
bool g_remap_open = false;
bool g_remap_chord_was_down = false;
size_t g_remap_selection = 0;
u32 g_last_held_keys = 0;
uint8_t g_default_key_codes[F3D_KEYMAP_COUNT] = {};
AudioVoice g_audio_voices[kAudioChannelCount] = {};
int g_pointer_x = 200;
int g_pointer_y = 120;
int g_stage_width = 400;
int g_stage_height = 240;
float g_view_scale = 1.0f;
float g_view_offset_x = 0.0f;
float g_view_offset_y = 0.0f;
bool g_touch_was_down = false;
bool g_clip_enabled = false;
int32_t g_clip_x = 0;
int32_t g_clip_y = 0;
int32_t g_clip_w = 0;
int32_t g_clip_h = 0;
struct BitmapSheetEntry {
    C2D_SpriteSheet sheet;
    size_t bytes;
    uint64_t last_used;
};
struct DeferredSheetFree {
    C2D_SpriteSheet sheet;
    size_t bytes;
};
std::map<uint16_t, BitmapSheetEntry> g_bitmap_sheets;
std::set<uint16_t> g_missing_bitmap_sheets;
std::set<uint16_t> g_reported_bitmap_load_failures;
std::set<uint16_t> g_failed_bitmap_sheets_this_frame;
std::map<uint64_t, uint16_t> g_bitmap_lru;
std::vector<DeferredSheetFree> g_deferred_sheet_frees;
size_t g_bitmap_cache_bytes = 0;
size_t g_deferred_sheet_bytes = 0;
uint64_t g_bitmap_clock = 0;
uint64_t g_frame_start_clock = 1;

void update_view_transform()
{
    const float screen_width = g_config.use_bottom_screen ? 320.0f : 400.0f;
    const float stage_width = (float)std::max(1, g_stage_width);
    const float stage_height = (float)std::max(1, g_stage_height);
    g_view_scale = std::min(screen_width / stage_width, 240.0f / stage_height);
    g_view_offset_x = (screen_width - stage_width * g_view_scale) * 0.5f;
    g_view_offset_y = (240.0f - stage_height * g_view_scale) * 0.5f;
}

void free_deferred_sheets()
{
    for (const DeferredSheetFree &entry : g_deferred_sheet_frees) {
        C2D_SpriteSheetFree(entry.sheet);
    }
    g_deferred_sheet_frees.clear();
    g_deferred_sheet_bytes = 0;
}

std::string safe_font_stem(const char *font_face)
{
    std::string stem;
    if (font_face) {
        for (const unsigned char character : std::string(font_face)) {
            const bool safe = (character >= 'A' && character <= 'Z') ||
                (character >= 'a' && character <= 'z') ||
                (character >= '0' && character <= '9') ||
                character == '_' || character == '-';
            stem.push_back(safe ? (char)character : '_');
        }
    }
    const size_t first = stem.find_first_not_of('_');
    if (first == std::string::npos) return "font";
    const size_t last = stem.find_last_not_of('_');
    return stem.substr(first, std::min<size_t>(64, last - first + 1));
}

std::string fold_font_name(const std::string &name)
{
    std::string folded = name;
    for (char &character : folded) {
        character = (char)tolower((unsigned char)character);
    }
    return folded;
}

bool ensure_text_buffer_capacity(size_t additional_glyphs)
{
    if (!g_text_buffer) return false;
    const size_t used_glyphs = C2D_TextBufGetNumGlyphs(g_text_buffer);
    if (additional_glyphs > (size_t)-1 - used_glyphs) {
        fprintf(stderr, "Flash3DS: texte trop volumineux pour le tampon de police\n");
        return false;
    }
    const size_t required = used_glyphs + additional_glyphs;
    if (required <= g_text_buffer_capacity) return true;

    g_parsed_text_cache.clear();
    g_parsed_text_cache_entries = 0;
    C2D_TextBufClear(g_text_buffer);
    if (additional_glyphs <= g_text_buffer_capacity) return true;

    size_t capacity = g_text_buffer_capacity ? g_text_buffer_capacity : 16384;
    while (capacity < additional_glyphs) {
        if (capacity > (size_t)-1 / 2) {
            capacity = additional_glyphs;
            break;
        }
        capacity *= 2;
    }
    C2D_TextBuf resized = C2D_TextBufResize(g_text_buffer, capacity);
    if (!resized) {
        fprintf(stderr, "Flash3DS: impossible d'agrandir le tampon de texte (%lu glyphes requis)\n",
                (unsigned long)required);
        return false;
    }
    g_text_buffer = resized;
    g_text_buffer_capacity = capacity;
    return true;
}

void evict_oldest_parsed_text()
{
    if (g_parsed_text_cache_entries == 0) return;
    std::map<C2D_Font, std::map<std::string, CachedParsedText>>::iterator best_font =
        g_parsed_text_cache.end();
    std::map<std::string, CachedParsedText>::iterator best_entry;
    uint64_t oldest_tick = UINT64_MAX;
    for (auto font_it = g_parsed_text_cache.begin(); font_it != g_parsed_text_cache.end(); ++font_it) {
        for (auto entry_it = font_it->second.begin(); entry_it != font_it->second.end(); ++entry_it) {
            if (entry_it->second.last_used < oldest_tick) {
                oldest_tick = entry_it->second.last_used;
                best_font = font_it;
                best_entry = entry_it;
            }
        }
    }
    if (best_font != g_parsed_text_cache.end()) {
        best_font->second.erase(best_entry);
        if (best_font->second.empty()) g_parsed_text_cache.erase(best_font);
        --g_parsed_text_cache_entries;
    }
}

bool parse_cached_text(C2D_Font font, const std::string &value, C2D_Text *parsed,
                       C2D_Font *parsed_font)
{
    std::map<C2D_Font, std::map<std::string, CachedParsedText>>::iterator font_cache =
        g_parsed_text_cache.find(font);
    if (font_cache != g_parsed_text_cache.end()) {
        std::map<std::string, CachedParsedText>::iterator cached =
            font_cache->second.find(value);
        if (cached != font_cache->second.end()) {
            cached->second.last_used = ++g_text_clock;
            *parsed = cached->second.text;
            *parsed_font = cached->second.font;
            return true;
        }
    }

    while (g_parsed_text_cache_entries >= g_max_parsed_text_cache_entries) {
        evict_oldest_parsed_text();
    }
    if (!ensure_text_buffer_capacity(value.size())) return false;
    const char *parse_end = C2D_TextFontParse(parsed, font, g_text_buffer, value.c_str());
    if (!parse_end || *parse_end != '\0') return false;
    g_parsed_text_cache[font][value] = {*parsed, font, ++g_text_clock};
    *parsed_font = font;
    ++g_parsed_text_cache_entries;
    return true;
}

void load_font_aliases()
{
    if (g_font_aliases_loaded) return;
    g_font_aliases_loaded = true;
    FILE *file = fopen("romfs:/fonts/font_aliases.tsv", "rb");
    if (!file) return;
    char line[512];
    while (fgets(line, sizeof(line), file)) {
        char *separator = strchr(line, '\t');
        if (!separator) continue;
        *separator++ = '\0';
        char *end = strpbrk(separator, "\r\n");
        if (end) *end = '\0';
        if (*line && *separator) {
            g_font_aliases[fold_font_name(line)] = separator;
        }
    }
    fclose(file);
}

C2D_Font load_font_stem(const std::string &stem)
{
    std::map<std::string, C2D_Font>::const_iterator cached = g_custom_fonts.find(stem);
    if (cached != g_custom_fonts.end()) return cached->second;

    char path[256];
    const int written = snprintf(path, sizeof(path), "romfs:/fonts/%s.bcfnt", stem.c_str());
    if (written <= 0 || (size_t)written >= sizeof(path)) {
        fprintf(stderr, "Flash3DS: chemin de police personnalisee trop long\n");
        return NULL;
    }
    C2D_Font font = C2D_FontLoad(path);
    g_custom_fonts[stem] = font;
    if (font) C2D_FontSetFilter(font, g_texture_filter, g_texture_filter);
    return font;
}

C2D_Font font_for_face(const char *font_face)
{
    const std::string face = font_face ? font_face : "Arial";
    const std::string stem = safe_font_stem(face.c_str());
    if (stem.empty()) return g_system_font;
    std::map<std::string, C2D_Font>::const_iterator cached = g_custom_fonts.find(stem);
    if (cached != g_custom_fonts.end()) {
        return cached->second ? cached->second : g_system_font;
    }

    C2D_Font font = load_font_stem(stem);
    if (font) return font;

    load_font_aliases();
    std::map<std::string, std::string>::const_iterator alias =
        g_font_aliases.find(fold_font_name(face));
    if (alias != g_font_aliases.end()) {
        const std::string alias_stem = safe_font_stem(alias->second.c_str());
        if (alias_stem != stem) {
            font = load_font_stem(alias_stem);
            if (font) {
                g_custom_fonts[stem] = font;
                return font;
            }
        }
    }
    fprintf(stderr, "Flash3DS: police personnalisee absente ou illisible: %s\n",
            face.c_str());
    return g_system_font;
}

uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

uint32_t read_u32_le(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

void reclaim_audio_voices(void)
{
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        AudioVoice &voice = g_audio_voices[channel];
        if (voice.pcm && voice.wave.status == NDSP_WBUF_DONE) {
            linearFree(voice.pcm);
            voice = {};
        }
    }
}

void set_audio_voice_volume(int channel)
{
    AudioVoice &voice = g_audio_voices[channel];
    if (!voice.pcm) return;
    const float gain = (voice.volume > 100 ? 100 : voice.volume) *
        (g_master_volume > 100 ? 100 : g_master_volume) / 10000.0f;
    float mix[12] = {};
    mix[0] = gain;
    mix[1] = gain;
    ndspChnSetMix(channel, mix);
}

u32 swf_color_to_c2d(uint32_t color)
{
    return C2D_Color32(
        (color >> 24) & 0xFF,
        (color >> 16) & 0xFF,
        (color >> 8) & 0xFF,
        color & 0xFF);
}

const char *keymap_slot_name(size_t slot)
{
    static const char *const names[F3D_KEYMAP_COUNT] = {
        "A", "B", "X", "Y", "L", "R", "START", "SELECT",
        "UP", "DOWN", "LEFT", "RIGHT", "ZL", "ZR",
        "C-UP", "C-DOWN", "C-LEFT", "C-RIGHT"
    };
    return slot < F3D_KEYMAP_COUNT ? names[slot] : "?";
}

const char *flash_key_name(uint8_t code)
{
    switch (code) {
    case 0: return "AUCUNE";
    case 8: return "RETOUR ARRIERE";
    case 13: return "ENTREE";
    case 16: return "MAJ";
    case 27: return "ECHAP";
    case 32: return "ESPACE";
    case 37: return "GAUCHE";
    case 38: return "HAUT";
    case 39: return "DROITE";
    case 40: return "BAS";
    case 'Z': return "Z";
    case 'X': return "X";
    case 'C': return "C";
    case 'V': return "V";
    case 'I': return "I";
    case 'J': return "J";
    case 'K': return "K";
    case 'M': return "M";
    case '1': return "1";
    case '3': return "3";
    default: return "AUTRE";
    }
}

void persist_keymap(void)
{
    char path[256];
    if (f3d_platform_save_path(&g_config, "keymap", path, sizeof(path)) != 0) return;
    FILE *file = fopen(path, "wb");
    if (!file) return;
    fwrite(g_config.key_codes, 1, F3D_KEYMAP_COUNT, file);
    fclose(file);
}

uint8_t bitmap_glyph_column(char character, int column)
{
    static const uint8_t font[36][5] = {
        {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
        {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x62,0x51,0x49,0x49,0x46}, {0x22,0x49,0x49,0x49,0x36},
        {0x18,0x14,0x12,0x7F,0x10}, {0x2F,0x49,0x49,0x49,0x31},
        {0x3E,0x49,0x49,0x49,0x32}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x26,0x49,0x49,0x49,0x3E}
    };
    if (column < 0 || column >= 5) return 0;
    if (character >= 'a' && character <= 'z') character = (char)(character - 'a' + 'A');
    if (character >= 'A' && character <= 'Z') return font[character - 'A'][column];
    if (character >= '0' && character <= '9') return font[26 + character - '0'][column];
    if (character == '>') return (uint8_t[]){0x00,0x41,0x22,0x14,0x08}[column];
    if (character == ':') return (uint8_t[]){0x00,0x36,0x36,0x00,0x00}[column];
    if (character == '-') return (uint8_t[]){0x08,0x08,0x08,0x08,0x08}[column];
    if (character == '/') return (uint8_t[]){0x20,0x10,0x08,0x04,0x02}[column];
    if (character == '.') return (uint8_t[]){0x00,0x60,0x60,0x00,0x00}[column];
    if (character == '$') return (uint8_t[]){0x24,0x2A,0x7F,0x2A,0x12}[column];
    if (character == '+') return (uint8_t[]){0x08,0x08,0x3E,0x08,0x08}[column];
    if (character == ',') return (uint8_t[]){0x00,0x50,0x30,0x00,0x00}[column];
    if (character == '!') return (uint8_t[]){0x00,0x00,0x5F,0x00,0x00}[column];
    if (character == '?') return (uint8_t[]){0x02,0x01,0x51,0x09,0x06}[column];
    if (character == '(') return (uint8_t[]){0x00,0x1C,0x22,0x41,0x00}[column];
    if (character == ')') return (uint8_t[]){0x00,0x41,0x22,0x1C,0x00}[column];
    if (character == '\'') return (uint8_t[]){0x00,0x05,0x03,0x00,0x00}[column];
    if (character == '%') return (uint8_t[]){0x23,0x13,0x08,0x64,0x62}[column];
    if (character == '=') return (uint8_t[]){0x14,0x14,0x14,0x14,0x14}[column];
    return 0;
}

void draw_bitmap_text_scaled(const char *text, float x, float y,
                             float scale_x, float scale_y, uint32_t color)
{
    if (scale_x < 0.5f) scale_x = 0.5f;
    if (scale_y < 0.5f) scale_y = 0.5f;
    for (const char *p = text; p && *p; ++p, x += 6.0f * scale_x) {
        for (int row = 0; row < 7; ++row) {
            int run_start = -1;
            for (int column = 0; column <= 5; ++column) {
                bool on = column < 5 && (bitmap_glyph_column(*p, column) & (1u << row));
                if (on && run_start < 0) run_start = column;
                if (!on && run_start >= 0) {
                    C2D_DrawRectSolid(x + (float)run_start * scale_x,
                        y + (float)row * scale_y, 0.5f,
                        (float)(column - run_start) * scale_x, scale_y, color);
                    run_start = -1;
                }
            }
        }
    }
}

void draw_bitmap_text(const char *text, float x, float y, uint32_t color)
{
    for (const char *p = text; p && *p; ++p, x += 6.0f) {
        for (int row = 0; row < 7; ++row) {
            int run_start = -1;
            for (int column = 0; column <= 5; ++column) {
                bool on = column < 5 && (bitmap_glyph_column(*p, column) & (1u << row));
                if (on && run_start < 0) run_start = column;
                if (!on && run_start >= 0) {
                    C2D_DrawRectSolid(x + (float)run_start, y + (float)row,
                        0.9f, (float)(column - run_start), 1.0f, color);
                    run_start = -1;
                }
            }
        }
    }
}

void draw_keymap_overlay(void)
{
    if (!g_remap_open || !g_graphics_ready) return;
    C2D_DrawRectSolid(24.0f, 12.0f, 0.85f, 352.0f, 216.0f,
                      C2D_Color32(12, 16, 28, 245));
    draw_bitmap_text("FLASH3DS CONTROLS", 38.0f, 20.0f, C2D_Color32(255, 230, 120, 255));
    char row[96];
    for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        char key_label[2] = {};
        const uint8_t code = g_config.key_codes[i];
        const char *mapped = flash_key_name(code);
        if (code >= 33 && code <= 126) {
            key_label[0] = (char)code;
            mapped = key_label;
        }
        const size_t row_index = i % 9;
        const float x = i < 9 ? 38.0f : 202.0f;
        snprintf(row, sizeof(row), "%c %-8s>%s",
                 i == g_remap_selection ? '>' : ' ', keymap_slot_name(i), mapped);
        draw_bitmap_text(row, x, 38.0f + 16.0f * (float)row_index,
                         i == g_remap_selection ? C2D_Color32(120, 220, 255, 255)
                                                : C2D_Color32(240, 240, 240, 255));
    }
    draw_bitmap_text("UP/DOWN SELECT  LEFT/RIGHT CHANGE", 30.0f, 198.0f,
                     C2D_Color32(255, 255, 255, 255));
    draw_bitmap_text("START RESET  SELECT/B EXIT", 30.0f, 212.0f,
                     C2D_Color32(255, 255, 255, 255));
}

void cycle_keymap_value(size_t slot, int direction)
{
    static const uint8_t values[] = {
        0, 32, 13, 27, 8, 9, 16, 17, 37, 38, 39, 40,
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
        'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L',
        'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z'
    };
    size_t index = 0;
    for (size_t i = 0; i < sizeof(values); ++i) {
        if (values[i] == g_config.key_codes[slot]) { index = i; break; }
    }
    const int count = (int)sizeof(values);
    index = (size_t)((int)index + direction + count) % (size_t)count;
    g_config.key_codes[slot] = values[index];
    persist_keymap();
}
}

FILE *f3d_platform_open(const char *path, const char *mode)
{
    if (!path || !mode) {
        return NULL;
    }
    if (!g_romfs_ready) {
        g_romfs_ready = R_SUCCEEDED(romfsInit());
    }
    return fopen(path, mode);
}

int f3d_platform_save_path(
    const F3DConfig *config, const char *key, char *out, size_t capacity)
{
    if (!config || !key || !out || capacity == 0) {
        return -1;
    }
    char directory[192];
    snprintf(directory, sizeof(directory), "sdmc:/3ds/Flash3DS/saves/%s", config->game_id);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/Flash3DS", 0777);
    mkdir("sdmc:/3ds/Flash3DS/saves", 0777);
    mkdir(directory, 0777);
    int written = snprintf(out, capacity, "%s/%s.sav", directory, key);
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

int f3d_platform_init(const F3DConfig *config)
{
    if (!config) {
        return -1;
    }
    g_config = *config;
    memcpy(g_default_key_codes, config->key_codes, sizeof(g_default_key_codes));
    g_last_held_keys = 0;
    char keymap_path[256];
    if (f3d_platform_save_path(config, "keymap", keymap_path, sizeof(keymap_path)) == 0) {
        FILE *keymap = fopen(keymap_path, "rb");
        if (keymap) {
            uint8_t saved[F3D_KEYMAP_COUNT];
            size_t saved_size = fread(saved, 1, sizeof(saved), keymap);
            if (saved_size == sizeof(saved) || saved_size == 12)
                memcpy(g_config.key_codes, saved, saved_size);
            fclose(keymap);
        }
    }
    if (!g_romfs_ready) {
        g_romfs_ready = R_SUCCEEDED(romfsInit());
    }
    bool is_new_3ds = false;
    APT_CheckNew3DS(&is_new_3ds);
    g_is_new_3ds = is_new_3ds;
    osSetSpeedupEnable(is_new_3ds);
    g_bitmap_cache_limit = is_new_3ds ? (36 * 1024 * 1024) : (12 * 1024 * 1024);
    g_preload_budget_bytes = is_new_3ds ? (12 * 1024 * 1024) : (4 * 1024 * 1024);
    g_max_parsed_text_cache_entries = is_new_3ds ? 1536 : 512;
    g_texture_filter = GPU_NEAREST;

    g_cfgu_ready = R_SUCCEEDED(cfguInit());
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        if (g_cfgu_ready) {
            cfguExit();
            g_cfgu_ready = false;
        }
        return -1;
    }
    if (!C2D_Init(is_new_3ds ? 8192 : 6144)) {
        C3D_Fini();
        gfxExit();
        if (g_cfgu_ready) {
            cfguExit();
            g_cfgu_ready = false;
        }
        return -1;
    }
    C2D_Prepare();
    if (g_cfgu_ready) {
        g_system_font = C2D_FontLoadSystem(CFG_REGION_USA);
    }
    if (g_system_font) {
        C2D_FontSetFilter(g_system_font, g_texture_filter, g_texture_filter);
        g_text_buffer_capacity = g_is_new_3ds ? 32768 : 16384;
        g_text_buffer = C2D_TextBufNew(g_text_buffer_capacity);
        if (!g_text_buffer) {
            g_text_buffer_capacity = 0;
            C2D_FontFree(g_system_font);
            g_system_font = NULL;
        }
    }
    if (!g_system_font || !g_text_buffer) {
        fprintf(stderr, "Flash3DS: police système 3DS indisponible; police bitmap de secours utilisée.\n");
    }
    g_target = C2D_CreateScreenTarget(
        config->use_bottom_screen ? GFX_BOTTOM : GFX_TOP, GFX_LEFT);
    if (!g_target) {
        if (g_text_buffer) {
            C2D_TextBufDelete(g_text_buffer);
            g_text_buffer = NULL;
            g_text_buffer_capacity = 0;
        }
        if (g_system_font) {
            C2D_FontFree(g_system_font);
            g_system_font = NULL;
        }
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        if (g_cfgu_ready) {
            cfguExit();
            g_cfgu_ready = false;
        }
        return -1;
    }
    // Audio is optional for the runtime. Some 3DS emulators do not expose
    // every NDSP command; a missing DSP must not terminate an otherwise
    // playable silent game.
    if (R_SUCCEEDED(ndspInit())) {
        ndspSetMasterVol(1.0f);
        g_audio_ready = true;
    } else {
        g_audio_ready = false;
    }
    g_graphics_ready = true;
    g_stage_width = config->screen_width;
    g_stage_height = config->screen_height;
    update_view_transform();
    g_pointer_x = g_stage_width / 2;
    g_pointer_y = g_stage_height / 2;
    return 0;
}

void f3d_platform_set_stage_size(int width, int height)
{
    g_stage_width = width;
    g_stage_height = height;
    update_view_transform();
    g_pointer_x = width / 2;
    g_pointer_y = height / 2;
}

void f3d_platform_shutdown(void)
{
    if (g_graphics_ready) C3D_FrameSync();
    free_deferred_sheets();
    for (std::map<uint16_t, BitmapSheetEntry>::iterator it = g_bitmap_sheets.begin();
         it != g_bitmap_sheets.end(); ++it) {
        C2D_SpriteSheetFree(it->second.sheet);
    }
    g_bitmap_sheets.clear();
    g_missing_bitmap_sheets.clear();
    g_reported_bitmap_load_failures.clear();
    g_failed_bitmap_sheets_this_frame.clear();
    g_bitmap_lru.clear();
    g_bitmap_cache_bytes = 0;
    g_parsed_text_cache.clear();
    g_parsed_text_cache_entries = 0;
    for (std::map<std::string, C2D_Font>::iterator it = g_custom_fonts.begin();
         it != g_custom_fonts.end(); ++it) {
        if (it->second) C2D_FontFree(it->second);
    }
    g_custom_fonts.clear();
    if (g_audio_ready) {
        for (int channel = 0; channel < kAudioChannelCount; ++channel) {
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            if (g_audio_voices[channel].pcm) {
                linearFree(g_audio_voices[channel].pcm);
                g_audio_voices[channel] = {};
            }
        }
        ndspExit();
        g_audio_ready = false;
    }
    if (g_graphics_ready) {
        C3D_RenderTargetDelete(g_target);
        if (g_text_buffer) {
            C2D_TextBufDelete(g_text_buffer);
            g_text_buffer = NULL;
            g_text_buffer_capacity = 0;
        }
        if (g_system_font) {
            C2D_FontFree(g_system_font);
            g_system_font = NULL;
        }
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        g_target = NULL;
        g_graphics_ready = false;
    }
    if (g_cfgu_ready) {
        cfguExit();
        g_cfgu_ready = false;
    }
    if (g_romfs_ready) {
        romfsExit();
        g_romfs_ready = false;
    }
}

uint32_t f3d_platform_milliseconds(void)
{
    return osGetTime();
}

void f3d_platform_sleep(uint32_t milliseconds)
{
    if (milliseconds <= 1) return;
    svcSleepThread((int64_t)milliseconds * 1000000);
}

void f3d_platform_poll(F3DPlatformInput *input)
{
    if (!input) return;
    memset(input, 0, sizeof(*input));
    reclaim_audio_voices();
    hidScanInput();
    u32 held = hidKeysHeld();
    u32 down = hidKeysDown();
    input->quit = !aptMainLoop();
    const bool select_down = (held & KEY_SELECT) != 0;
    const u32 previous_held = g_last_held_keys;
    g_last_held_keys = held;
    const bool opening_remap = !g_remap_open && (down & KEY_SELECT) != 0;
    if (opening_remap) {
        g_remap_open = true;
        g_remap_selection = 0;
    }
    g_remap_chord_was_down = select_down;
    if (g_remap_open) {
        if (down & KEY_UP) g_remap_selection = (g_remap_selection + F3D_KEYMAP_COUNT - 1) % F3D_KEYMAP_COUNT;
        if (down & KEY_DOWN) g_remap_selection = (g_remap_selection + 1) % F3D_KEYMAP_COUNT;
        if (down & KEY_LEFT) cycle_keymap_value(g_remap_selection, -1);
        if (down & KEY_RIGHT) cycle_keymap_value(g_remap_selection, 1);
        if (down & KEY_START) {
            memcpy(g_config.key_codes, g_default_key_codes, sizeof(g_default_key_codes));
            persist_keymap();
        }
        if ((down & KEY_B) || ((down & KEY_SELECT) && !opening_remap))
            g_remap_open = false;
        return;
    }
    const u32 key_masks[F3D_KEYMAP_COUNT] = {
        KEY_A, KEY_B, KEY_X, KEY_Y, KEY_L, KEY_R, KEY_START, KEY_SELECT,
        KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
        KEY_ZL, KEY_ZR, KEY_CSTICK_UP, KEY_CSTICK_DOWN,
        KEY_CSTICK_LEFT, KEY_CSTICK_RIGHT
    };
    uint8_t was_down[256] = {};
    uint8_t is_down[256] = {};
    for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        const uint8_t code = g_config.key_codes[i];
        if (!code) continue;
        if (previous_held & key_masks[i]) was_down[code] = 1;
        if (held & key_masks[i]) is_down[code] = 1;
    }
    for (unsigned code = 1; code < 256; ++code) {
        input->key_down[code] = is_down[code];
        input->key_pressed[code] = is_down[code] && !was_down[code];
        input->key_released[code] = was_down[code] && !is_down[code];
    }
    input->buttons[F3D_BUTTON_L] = (held & KEY_L) != 0;
    input->buttons[F3D_BUTTON_R] = (held & KEY_R) != 0;
    input->buttons[F3D_BUTTON_ZL] = (held & KEY_ZL) != 0;
    input->buttons[F3D_BUTTON_ZR] = (held & KEY_ZR) != 0;
    input->buttons[F3D_BUTTON_CSTICK_UP] = (held & KEY_CSTICK_UP) != 0;
    input->buttons[F3D_BUTTON_CSTICK_DOWN] = (held & KEY_CSTICK_DOWN) != 0;
    input->buttons[F3D_BUTTON_CSTICK_LEFT] = (held & KEY_CSTICK_LEFT) != 0;
    input->buttons[F3D_BUTTON_CSTICK_RIGHT] = (held & KEY_CSTICK_RIGHT) != 0;
    input->buttons[F3D_BUTTON_A] = (held & KEY_A) != 0;
    input->buttons[F3D_BUTTON_B] = (held & KEY_B) != 0;
    input->buttons[F3D_BUTTON_X] = (held & KEY_X) != 0;
    input->buttons[F3D_BUTTON_Y] = (held & KEY_Y) != 0;
    input->buttons[F3D_BUTTON_START] = (held & KEY_START) != 0;
    input->buttons[F3D_BUTTON_SELECT] = (held & KEY_SELECT) != 0;

    input->pointer_pressed = false;
    if (g_config.cursor_mode == F3D_CURSOR_TOUCH) {
        touchPosition touch;
        bool touching = (held & KEY_TOUCH) != 0;
        if (touching) {
            hidTouchRead(&touch);
            g_pointer_x = (int)floor((touch.px - g_view_offset_x) / g_view_scale);
            g_pointer_y = (int)floor((touch.py - g_view_offset_y) / g_view_scale);
        }
        input->pointer_pressed = touching && !g_touch_was_down;
        input->pointer_down = touching;
        g_touch_was_down = touching;
    } else if (g_config.cursor_mode == F3D_CURSOR_STICK) {
        circlePosition circle;
        hidCircleRead(&circle);
        g_pointer_x += circle.dx / 32;
        g_pointer_y -= circle.dy / 32;
        if (held & KEY_A) {
            input->pointer_pressed = (down & KEY_A) != 0;
            input->pointer_down = true;
        } else {
            input->pointer_down = false;
        }
    } else {
        if (held & KEY_LEFT) g_pointer_x -= 5;
        if (held & KEY_RIGHT) g_pointer_x += 5;
        if (held & KEY_UP) g_pointer_y -= 5;
        if (held & KEY_DOWN) g_pointer_y += 5;
        input->pointer_pressed = (down & KEY_A) != 0;
        input->pointer_down = (held & KEY_A) != 0;
    }

    if (g_pointer_x < 0) g_pointer_x = 0;
    if (g_pointer_y < 0) g_pointer_y = 0;
    if (g_pointer_x >= g_stage_width) g_pointer_x = g_stage_width - 1;
    if (g_pointer_y >= g_stage_height) g_pointer_y = g_stage_height - 1;
    input->pointer_x = g_pointer_x;
    input->pointer_y = g_pointer_y;
}

int f3d_platform_text_input(const char *initial, char *output, size_t capacity,
                            bool multiline, bool password)
{
    if (!output || capacity < 2) return -1;
    snprintf(output, capacity, "%s", initial ? initial : "");
    SwkbdState state;
    swkbdInit(&state, SWKBD_TYPE_NORMAL, 2,
              (u16)std::min<size_t>(capacity - 1, 255));
    swkbdSetHintText(&state, "Enter text");
    swkbdSetFeatures(&state, multiline ? SWKBD_MULTILINE : 0);
    if (password) swkbdSetPasswordMode(&state, SWKBD_PASSWORD_HIDE);
    return swkbdInputText(&state, output, capacity) == SWKBD_BUTTON_CONFIRM ? 1 : 0;
}

void f3d_platform_set_hand_cursor(bool)
{
}

void f3d_platform_begin_frame(uint32_t background_color)
{
    if (!g_graphics_ready) {
        return;
    }
    g_clip_enabled = false;
    g_failed_bitmap_sheets_this_frame.clear();
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    free_deferred_sheets();
    g_frame_start_clock = g_bitmap_clock + 1;
    if (g_text_buffer &&
        C2D_TextBufGetNumGlyphs(g_text_buffer) >= g_text_buffer_capacity * 7 / 8) {
        g_parsed_text_cache.clear();
        g_parsed_text_cache_entries = 0;
        C2D_TextBufClear(g_text_buffer);
    }
    C2D_TargetClear(g_target, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(g_target);
    const float target_width = g_config.use_bottom_screen ? 320.0f : 400.0f;
    C2D_ViewReset();
    C2D_ViewTranslate(g_view_offset_x, g_view_offset_y);
    C2D_ViewScale(g_view_scale, g_view_scale);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, (u32)target_width);
    C2D_DrawRectSolid(0.0f, 0.0f, 0.5f, (float)g_stage_width,
                      (float)g_stage_height, swf_color_to_c2d(background_color));
}

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height)
{
    if (!g_graphics_ready) return;
    if ((!enabled && !g_clip_enabled) ||
        (enabled && g_clip_enabled && g_clip_x == x && g_clip_y == y &&
         g_clip_w == width && g_clip_h == height)) {
        return;
    }
    const int32_t screen_width = g_config.use_bottom_screen ? 320 : 400;
    g_clip_enabled = enabled;
    g_clip_x = x;
    g_clip_y = y;
    g_clip_w = width;
    g_clip_h = height;
    C2D_Flush();
    if (!enabled) {
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, (u32)screen_width);
        return;
    }
    const double screen_left = g_view_offset_x + (double)x * g_view_scale;
    const double screen_top = g_view_offset_y + (double)y * g_view_scale;
    const double screen_right = g_view_offset_x + (double)(x + width) * g_view_scale;
    const double screen_bottom = g_view_offset_y + (double)(y + height) * g_view_scale;
    int32_t left = (int32_t)floor(240.0 - screen_bottom);
    int32_t top = (int32_t)floor(screen_left);
    int32_t right = (int32_t)ceil(240.0 - screen_top);
    int32_t bottom = (int32_t)ceil(screen_right);
    left = std::max<int32_t>(0, std::min<int32_t>(240, left));
    right = std::max<int32_t>(left, std::min<int32_t>(240, right));
    top = std::max<int32_t>(0, std::min<int32_t>(screen_width, top));
    bottom = std::max<int32_t>(top, std::min<int32_t>(screen_width, bottom));
    if (right == left || bottom == top) {
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 240, (u32)screen_width,
                       240, (u32)screen_width);
        return;
    }
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)left, (u32)top,
                   (u32)right, (u32)bottom);
}

int f3d_platform_play_sound(uint16_t sound_id, uint16_t loops, uint8_t flags,
                            uint8_t volume, uint32_t instance_id,
                            const char *asset_directory, uint16_t asset_file_id)
{
    if (!g_audio_ready) {
        return -1;
    }
    reclaim_audio_voices();
    if (loops == 0) loops = 1;
    if (flags & F3D_SOUND_EVENT_NO_MULTIPLE) {
        for (int candidate = 0; candidate < kAudioChannelCount; ++candidate) {
            if (g_audio_voices[candidate].pcm && g_audio_voices[candidate].sound_id == sound_id) {
                return 0;  // deja en cours : rien a relancer
            }
        }
    }

    char path[256];
    if (asset_directory && asset_directory[0]) {
        const size_t root_length = strlen(asset_directory);
        snprintf(path, sizeof(path), "%s%ssounds/%u.wav", asset_directory,
                 asset_directory[root_length - 1] == '/' ? "" : "/",
                 (unsigned)asset_file_id);
    } else {
        snprintf(path, sizeof(path), "romfs:/sounds/%u.wav",
                 (unsigned)asset_file_id);
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        return -1;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return -1;
    }
    long file_length = ftell(file);
    if (file_length < 44 ||
        (size_t)file_length > kMaxSoundDataBytes + 4096 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    size_t wav_length = (size_t)file_length;
    uint8_t *wav_data = (uint8_t *)malloc(wav_length);
    if (!wav_data) {
        fclose(file);
        return -1;
    }
    bool read_ok = fread(wav_data, 1, wav_length, file) == wav_length;
    fclose(file);
    if (!read_ok ||
        memcmp(wav_data, "RIFF", 4) != 0 ||
        memcmp(wav_data + 8, "WAVE", 4) != 0) {
        free(wav_data);
        return -1;
    }

    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    uint32_t sample_rate = 0;
    const uint8_t *pcm_data = NULL;
    size_t pcm_length = 0;
    size_t offset = 12;
    while (offset + 8 <= wav_length) {
        const uint8_t *chunk = wav_data + offset;
        uint32_t chunk_length = read_u32_le(chunk + 4);
        size_t chunk_data = offset + 8;
        if ((size_t)chunk_length > wav_length - chunk_data) {
            break;
        }
        if (memcmp(chunk, "fmt ", 4) == 0 && chunk_length >= 16) {
            format = read_u16_le(wav_data + chunk_data);
            channels = read_u16_le(wav_data + chunk_data + 2);
            sample_rate = read_u32_le(wav_data + chunk_data + 4);
            bits_per_sample = read_u16_le(wav_data + chunk_data + 14);
        } else if (memcmp(chunk, "data", 4) == 0) {
            pcm_data = wav_data + chunk_data;
            pcm_length = chunk_length;
        }
        offset = chunk_data + chunk_length + (chunk_length & 1);
    }

    size_t block_size = (size_t)channels * 2;
    if (format != 1 || (channels != 1 && channels != 2) ||
        bits_per_sample != 16 || sample_rate == 0 ||
        pcm_length == 0 || pcm_length > kMaxSoundDataBytes ||
        pcm_length % block_size != 0 || !pcm_data) {
        free(wav_data);
        return -1;
    }

    int channel = -1;
    for (int candidate = 0; candidate < kAudioChannelCount; ++candidate) {
        if (!g_audio_voices[candidate].pcm) {
            channel = candidate;
            break;
        }
    }
    if (channel < 0) {
        free(wav_data);
        return -1;
    }

    // Boucle finie : on repete le PCM en memoire tant que ca reste raisonnable,
    // sinon (ou pour 65535 = infini) on bascule sur la boucle materielle infinie.
    const bool forever = loops == F3D_SOUND_LOOP_FOREVER;
    size_t repeats = 1;
    if (!forever && loops > 1 && pcm_length * loops <= kMaxSoundDataBytes) {
        repeats = loops;
    }
    const bool hardware_loop = forever || (loops > 1 && repeats == 1);
    void *linear_pcm = linearAlloc(pcm_length * repeats);
    if (!linear_pcm) {
        free(wav_data);
        return -1;
    }
    for (size_t copy = 0; copy < repeats; ++copy) {
        memcpy((uint8_t *)linear_pcm + copy * pcm_length, pcm_data, pcm_length);
    }
    free(wav_data);

    AudioVoice &voice = g_audio_voices[channel];
    voice = {};
    voice.pcm = linear_pcm;
    voice.sound_id = sound_id;
    voice.volume = volume > 100 ? 100 : volume;
    voice.instance_id = instance_id;
    voice.wave.data_vaddr = linear_pcm;
    voice.wave.nsamples = (uint32_t)(pcm_length * repeats / block_size);
    voice.wave.looping = hardware_loop;
    voice.wave.status = NDSP_WBUF_FREE;
    ndspChnReset(channel);
    ndspChnSetFormat(
        channel,
        channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetRate(channel, (float)sample_rate);
    ndspChnSetInterp(channel, NDSP_INTERP_LINEAR);
    set_audio_voice_volume(channel);
    ndspChnWaveBufAdd(channel, &voice.wave);
    return 0;
}

void f3d_platform_set_master_volume(uint8_t volume)
{
    g_master_volume = volume > 100 ? 100 : volume;
    if (!g_audio_ready) return;
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        set_audio_voice_volume(channel);
    }
}

void f3d_platform_set_sound_volume(uint32_t instance_id, uint8_t volume)
{
    if (!g_audio_ready) return;
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        if (g_audio_voices[channel].pcm &&
            g_audio_voices[channel].instance_id == instance_id) {
            g_audio_voices[channel].volume = volume > 100 ? 100 : volume;
            set_audio_voice_volume(channel);
        }
    }
}

void f3d_platform_stop_sound_instance(uint32_t instance_id)
{
    if (!g_audio_ready) return;
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        if (g_audio_voices[channel].pcm &&
            g_audio_voices[channel].instance_id == instance_id) {
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            linearFree(g_audio_voices[channel].pcm);
            g_audio_voices[channel] = {};
        }
    }
}

void f3d_platform_stop_sound(uint16_t sound_id)
{
    if (!g_audio_ready) {
        return;
    }
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        if (g_audio_voices[channel].pcm && g_audio_voices[channel].sound_id == sound_id) {
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            linearFree(g_audio_voices[channel].pcm);
            g_audio_voices[channel] = {};
        }
    }
}

void f3d_platform_stop_sounds(void)
{
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        ndspChnWaveBufClear(channel);
        ndspChnReset(channel);
        if (g_audio_voices[channel].pcm) {
            linearFree(g_audio_voices[channel].pcm);
            g_audio_voices[channel] = {};
        }
    }
}

void f3d_platform_draw_rect(const F3DRect *rect)
{
    if (!g_graphics_ready || !rect) {
        return;
    }
    u32 color = swf_color_to_c2d(rect->color);
    if (rect->is_polygon) {
        C2D_DrawTriangle(rect->points[0], rect->points[1], color,
            rect->points[2], rect->points[3], color,
            rect->points[6], rect->points[7], color, 0.5f);
        C2D_DrawTriangle(rect->points[0], rect->points[1], color,
            rect->points[6], rect->points[7], color,
            rect->points[4], rect->points[5], color, 0.5f);
    } else {
        C2D_DrawRectSolid((float)rect->x, (float)rect->y, 0.5f,
            (float)rect->width, (float)rect->height, color);
    }
}

C2D_SpriteSheet acquire_bitmap_sheet(uint16_t bitmap_id, const char *asset_directory,
                                       uint16_t asset_file_id, bool *defer_sheet_free)
{
    *defer_sheet_free = false;
    std::map<uint16_t, BitmapSheetEntry>::iterator it = g_bitmap_sheets.find(bitmap_id);
    if (it != g_bitmap_sheets.end()) {
        g_bitmap_lru.erase(it->second.last_used);
        it->second.last_used = ++g_bitmap_clock;
        g_bitmap_lru[it->second.last_used] = bitmap_id;
        return it->second.sheet;
    }
    if (g_missing_bitmap_sheets.find(bitmap_id) != g_missing_bitmap_sheets.end()) return NULL;
    if (g_failed_bitmap_sheets_this_frame.find(bitmap_id) !=
        g_failed_bitmap_sheets_this_frame.end()) return NULL;

    char path[256];
    if (asset_directory && asset_directory[0]) {
        const size_t root_length = strlen(asset_directory);
        snprintf(path, sizeof(path), "%s%simages/%u.t3x", asset_directory,
                 asset_directory[root_length - 1] == '/' ? "" : "/",
                 (unsigned)asset_file_id);
    } else {
        snprintf(path, sizeof(path), "romfs:/images/%u.t3x",
                 (unsigned)asset_file_id);
    }
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (!sheet && !g_bitmap_sheets.empty()) {
        // Defer eviction until next frame so GPU commands already queued this
        // frame do not read freed texture memory.
        const size_t target_bytes = g_bitmap_cache_bytes / 2;
        while (!g_bitmap_lru.empty() && g_bitmap_cache_bytes > target_bytes) {
            std::map<uint64_t, uint16_t>::iterator oldest = g_bitmap_lru.begin();
            if (oldest->first >= g_frame_start_clock) break;
            std::map<uint16_t, BitmapSheetEntry>::iterator evicted =
                g_bitmap_sheets.find(oldest->second);
            g_bitmap_cache_bytes -= evicted->second.bytes;
            g_deferred_sheet_bytes += evicted->second.bytes;
            g_deferred_sheet_frees.push_back({evicted->second.sheet, evicted->second.bytes});
            g_bitmap_sheets.erase(evicted);
            g_bitmap_lru.erase(oldest);
        }
    }
    if (!sheet) {
        FILE *probe = fopen(path, "rb");
        if (probe) {
            fclose(probe);
            g_failed_bitmap_sheets_this_frame.insert(bitmap_id);
            if (g_reported_bitmap_load_failures.insert(bitmap_id).second) {
                fprintf(stderr,
                        "Flash3DS: chargement temporairement indisponible pour %s; nouvel essai a la prochaine frame\n",
                        path);
            }
        } else {
            g_missing_bitmap_sheets.insert(bitmap_id);
            g_reported_bitmap_load_failures.erase(bitmap_id);
            fprintf(stderr, "Flash3DS: image absente: %s\n", path);
        }
        return NULL;
    }
    C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, 0);
    if (!loaded.tex || !loaded.subtex ||
        loaded.subtex->width <= 0 || loaded.subtex->height <= 0) {
        C2D_SpriteSheetFree(sheet);
        g_failed_bitmap_sheets_this_frame.insert(bitmap_id);
        if (g_reported_bitmap_load_failures.insert(bitmap_id).second) {
            fprintf(stderr,
                    "Flash3DS: image illisible pour %u; nouvel essai a la prochaine frame\n",
                    (unsigned)asset_file_id);
        }
        return NULL;
    }
    C3D_TexSetFilter(loaded.tex, g_texture_filter, g_texture_filter);
    g_reported_bitmap_load_failures.erase(bitmap_id);
    const size_t bytes = loaded.tex->size;
    if (bytes > g_bitmap_cache_limit) {
        *defer_sheet_free = true;
    } else {
        while (!g_bitmap_lru.empty() &&
               g_bitmap_cache_bytes + g_deferred_sheet_bytes + bytes > g_bitmap_cache_limit) {
            std::map<uint64_t, uint16_t>::iterator oldest = g_bitmap_lru.begin();
            if (oldest->first >= g_frame_start_clock) break;
            std::map<uint16_t, BitmapSheetEntry>::iterator evicted =
                g_bitmap_sheets.find(oldest->second);
            g_bitmap_cache_bytes -= evicted->second.bytes;
            g_deferred_sheet_bytes += evicted->second.bytes;
            g_deferred_sheet_frees.push_back({evicted->second.sheet, evicted->second.bytes});
            g_bitmap_sheets.erase(evicted);
            g_bitmap_lru.erase(oldest);
        }
        const uint64_t last_used = ++g_bitmap_clock;
        BitmapSheetEntry entry = {sheet, bytes, last_used};
        g_bitmap_cache_bytes += bytes;
        g_bitmap_sheets[bitmap_id] = entry;
        g_bitmap_lru[last_used] = bitmap_id;
    }
    return sheet;
}

void f3d_platform_preload_bitmap(uint16_t bitmap_id, const char *asset_directory,
                                 uint16_t asset_file_id)
{
    if (!g_graphics_ready || g_bitmap_cache_bytes >= g_preload_budget_bytes) return;
    if (g_bitmap_sheets.find(bitmap_id) != g_bitmap_sheets.end()) return;
    bool defer_sheet_free = false;
    C2D_SpriteSheet sheet = acquire_bitmap_sheet(
        bitmap_id, asset_directory, asset_file_id, &defer_sheet_free);
    if (sheet && defer_sheet_free) {
        C2D_SpriteSheetFree(sheet);
    }
}

void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t bitmap_format,
                              const F3DRect *rect, const char *asset_directory,
                              uint16_t asset_file_id)
{
    (void)bitmap_format;
    if (!g_graphics_ready || !rect || (rect->color & 0xFF) == 0) return;
    bool defer_sheet_free = false;
    C2D_SpriteSheet sheet = acquire_bitmap_sheet(
        bitmap_id, asset_directory, asset_file_id, &defer_sheet_free);
    if (!sheet) return;
    C2D_Image image = C2D_SpriteSheetGetImage(sheet, 0);
    if (!image.tex || !image.subtex || image.subtex->width <= 0 || image.subtex->height <= 0) {
        if (defer_sheet_free) C2D_SpriteSheetFree(sheet);
        return;
    }
    C2D_ImageTint tint;
    C2D_AlphaImageTint(&tint, (float)(rect->color & 0xFF) / 255.0f);
    if (rect->is_polygon) {
        const float dx = rect->points[2] - rect->points[0];
        const float dy = rect->points[3] - rect->points[1];
        const float ex = rect->points[4] - rect->points[0];
        const float ey = rect->points[5] - rect->points[1];
        const float image_width = sqrtf(dx * dx + dy * dy);
        const float image_height = sqrtf(ex * ex + ey * ey);
        const float center_x = (rect->points[0] + rect->points[2] + rect->points[4] + rect->points[6]) * 0.25f;
        const float center_y = (rect->points[1] + rect->points[3] + rect->points[5] + rect->points[7]) * 0.25f;
        const float det = dx * ey - dy * ex;
        const float angle = det < 0.0f ? atan2f(-dy, -dx) : atan2f(dy, dx);
        const float sx = (det < 0.0f ? -1.0f : 1.0f) * image_width / image.subtex->width;
        const float sy = image_height / image.subtex->height;
        C2D_DrawImageAtRotated(image, center_x, center_y, 0.5f, angle, &tint, sx, sy);
    } else {
        C2D_DrawImageAt(image, (float)rect->x, (float)rect->y, 0.5f, &tint,
            (float)rect->width / image.subtex->width,
            (float)rect->height / image.subtex->height);
    }
    if (defer_sheet_free) {
        C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, 0);
        const size_t bytes = loaded.tex ? loaded.tex->size : 0;
        g_deferred_sheet_bytes += bytes;
        g_deferred_sheet_frees.push_back({sheet, bytes});
    }
}

void f3d_platform_draw_text(const F3DTextDraw *text)
{
    if (!g_graphics_ready || !text || !text->text || (text->color & 0xFF) == 0) return;
    u32 color = swf_color_to_c2d(text->color);
    if ((text->flags & 1) || text->focused) {
        const u32 border = text->focused
            ? C2D_Color32(60, 170, 255, 255) : C2D_Color32(0, 0, 0, 255);
        C2D_DrawRectSolid((float)text->x, (float)text->y, 0.5f, (float)text->width, 1.0f, border);
        C2D_DrawRectSolid((float)text->x, (float)(text->y + text->height - 1), 0.5f, (float)text->width, 1.0f, border);
        C2D_DrawRectSolid((float)text->x, (float)text->y, 0.5f, 1.0f, (float)text->height, border);
        C2D_DrawRectSolid((float)(text->x + text->width - 1), (float)text->y, 0.5f, 1.0f, (float)text->height, border);
    }
    if (!*text->text) return;
    if (g_system_font && g_text_buffer) {
        std::string value(text->text);
        if (!(text->flags & 2)) {
            for (char &character : value) {
                if (character == '\r' || character == '\n') character = ' ';
            }
        }

        C2D_Font font = font_for_face(text->font_face);
        C2D_Font requested_font = font;
        C2D_Text parsed = {};
        bool parsed_ok = parse_cached_text(font, value, &parsed, &font);
        if (!parsed_ok && font != g_system_font) {
            parsed_ok = parse_cached_text(g_system_font, value, &parsed, &font);
            if (parsed_ok) {
                while (g_parsed_text_cache_entries >= g_max_parsed_text_cache_entries) {
                    evict_oldest_parsed_text();
                }
                g_parsed_text_cache[requested_font][value] = {parsed, font, ++g_text_clock};
                ++g_parsed_text_cache_entries;
            }
        }
        if (parsed_ok) {
            const float available_width = (float)std::max<int32_t>(1, text->width - 2);
            auto *font_info = C2D_FontGetInfo(font);
            const float ref_px = (font == g_system_font && font_info && font_info->lineFeed > 0)
                ? std::max(16.0f, (float)font_info->lineFeed / 1.15f)
                : 30.0f;
            float scale_x = std::max(0.1f, text->font_height / ref_px);
            float scale_y = scale_x;
            const auto original_line_feed = font_info->lineFeed;
            if (text->leading != 0.0f) {
                const int line_feed = std::max(1, std::min(
                    65535, (int)lroundf((float)original_line_feed +
                                        text->leading / scale_y)));
                font_info->lineFeed = (decltype(font_info->lineFeed))line_feed;
            }
            float measured_width = 0.0f;
            float measured_height = 0.0f;
            C2D_TextGetDimensions(&parsed, scale_x, scale_y,
                                  &measured_width, &measured_height);
            if (!(text->flags & 4) && measured_width > available_width && measured_width > 0.0f) {
                const float shrink = available_width / measured_width;
                scale_x *= shrink;
                scale_y *= shrink;
                measured_width = available_width;
                measured_height *= shrink;
            }

            const bool previous_clip_enabled = g_clip_enabled;
            const int32_t previous_clip_x = g_clip_x;
            const int32_t previous_clip_y = g_clip_y;
            const int32_t previous_clip_w = g_clip_w;
            const int32_t previous_clip_h = g_clip_h;
            int32_t clip_x = text->x;
            int32_t clip_y = text->y;
            int32_t clip_right = text->x + text->width;
            int32_t clip_bottom = text->y + text->height;
            if (previous_clip_enabled) {
                clip_x = std::max(clip_x, previous_clip_x);
                clip_y = std::max(clip_y, previous_clip_y);
                clip_right = std::min(clip_right, previous_clip_x + previous_clip_w);
                clip_bottom = std::min(clip_bottom, previous_clip_y + previous_clip_h);
            }
            f3d_platform_set_clip_rect(
                true, clip_x, clip_y, std::max<int32_t>(0, clip_right - clip_x),
                std::max<int32_t>(0, clip_bottom - clip_y));

            float x = (float)text->x + 1.0f;
            if (text->align == 1) x = (float)(text->x + text->width - 1);
            else if (text->align == 2) x = (float)text->x + text->width * 0.5f;
            float underline_x = x;
            if (text->align == 1) underline_x -= measured_width;
            else if (text->align == 2) underline_x -= measured_width * 0.5f;
            const float line_height = (float)font_info->lineFeed * scale_y;
            const float y = (float)text->y + 1.0f -
                (float)(std::max<int32_t>(1, text->scroll_v) - 1) * line_height;
            u32 draw_flags = C2D_WithColor;
            if (text->align == 1) draw_flags |= C2D_AlignRight;
            else if (text->align == 2) draw_flags |= C2D_AlignCenter;
            if (text->flags & 4) draw_flags |= C2D_WordWrap;
            const float wrap_width = available_width;
            auto draw_text = [&](float x_offset) {
                if (text->flags & 4) {
                    C2D_DrawText(&parsed, draw_flags, x + x_offset, y, 0.5f,
                                 scale_x, scale_y, color, wrap_width);
                } else {
                    C2D_DrawText(&parsed, draw_flags, x + x_offset, y, 0.5f,
                                 scale_x, scale_y, color);
                }
            };
            C3D_Mtx previous_view;
            if (text->italic) {
                const float pivot_y = y + text->font_height;
                C2D_ViewSave(&previous_view);
                C2D_ViewTranslate(x, pivot_y);
                C2D_ViewShear(-0.2f, 0.0f);
                C2D_ViewTranslate(-x, -pivot_y);
            }
            draw_text(0.0f);
            if (text->bold) draw_text(0.5f);
            if (text->italic) C2D_ViewRestore(&previous_view);
            if (text->underline && measured_width > 0.0f) {
                C2D_DrawRectSolid(underline_x, y + measured_height - 1.0f, 0.5f,
                                  std::min(measured_width, available_width), 1.0f, color);
            }
            f3d_platform_set_clip_rect(
                previous_clip_enabled, previous_clip_x, previous_clip_y,
                previous_clip_w, previous_clip_h);
            font_info->lineFeed = original_line_feed;
            return;
        }
    }

    const float scale_y = std::max(0.5f, text->font_height / 8.0f);
    const float scale_x = scale_y;
    const int max_chars = std::max(1, (int)((text->width - 2) / (6.0f * scale_x)));
    const float line_step = 9.0f * scale_y;
    const int first_line = std::max<int32_t>(0, text->scroll_v - 1);
    const int visible_lines = std::max(1, (int)(text->height / line_step));
    std::vector<std::string> lines;
    std::string line;
    auto flush_line = [&]() {
        if (text->flags & 4) {
            while ((int)line.size() > max_chars) {
                int split = max_chars;
                const int space = (int)line.rfind(' ', (size_t)max_chars);
                if (space > 0) split = space;
                lines.push_back(line.substr(0, (size_t)split));
                line.erase(0, (size_t)split);
                while (!line.empty() && line[0] == ' ') line.erase(0, 1);
            }
        }
        lines.push_back(line);
        line.clear();
    };
    for (const char *p = text->text; *p; ++p) {
        if (*p == '\r' || *p == '\n') {
            if (text->flags & 2) {
                flush_line();
                if (*p == '\r' && p[1] == '\n') ++p;
            } else {
                line += ' ';
            }
        } else {
            line += *p;
            if ((text->flags & 4) && (int)line.size() > max_chars) flush_line();
        }
    }
    flush_line();
    const int last_line = std::min<int>((int)lines.size(), first_line + visible_lines);
    C3D_Mtx previous_view;
    if (text->italic) {
        C2D_ViewSave(&previous_view);
        C2D_ViewTranslate((float)text->x, (float)text->y);
        C2D_ViewShear(-0.2f, 0.0f);
        C2D_ViewTranslate((float)-text->x, (float)-text->y);
    }
    for (int index = first_line; index < last_line; ++index) {
        const std::string &visible = lines[(size_t)index];
        const float text_w = (float)visible.size() * 6.0f * scale_x;
        float dx = (float)text->x + 1.0f;
        if (text->align == 1) dx = (float)text->x + std::max(0.0f, (float)text->width - text_w - 1.0f);
        else if (text->align == 2) dx = (float)text->x + std::max(0.0f, ((float)text->width - text_w) * 0.5f);
        const float line_y = (float)text->y + 1.0f + (float)(index - first_line) * line_step;
        draw_bitmap_text_scaled(visible.c_str(), dx, line_y, scale_x, scale_y, color);
        if (text->bold)
            draw_bitmap_text_scaled(visible.c_str(), dx + scale_x, line_y, scale_x, scale_y, color);
        if (text->underline && text_w > 0.0f) {
            C2D_DrawRectSolid(dx, line_y + 7.0f * scale_y, 0.5f,
                text_w, std::max(1.0f, scale_y), color);
        }
    }
    if (text->italic) C2D_ViewRestore(&previous_view);
}

void f3d_platform_end_frame(void)
{
    if (g_graphics_ready) {
        draw_keymap_overlay();
        C3D_FrameEnd(0);
    }
}

#include "runtime_internal.hpp"
#include "as3_async_log.hpp"
#include "platform_3ds_perf.hpp"

#include <3ds.h>
#include <citro2d.h>

#include <algorithm>
#include <errno.h>
#include <math.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>
#include <list>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
const int kAudioChannelCount = 24;
const size_t kMaxSoundDataBytes = 8 * 1024 * 1024;
const size_t kSoundCacheEntryLimit = 256 * 1024;
const size_t kSoundCacheLimit = 2 * 1024 * 1024;
const size_t kAudioStreamBufferBytes = 64 * 1024;
const size_t kAudioStreamThresholdBytes = 512 * 1024;
const float kMinReadableTextPixels = 11.0f;
const int kZoomHeaderHeight = 18;
const float kZoomFactor = 1.6f;
int g_stencil_depth = 0;
bool g_gpu_trace_enabled = false;
static inline float f3d_minf(float a, float b) { return a < b ? a : b; }
static inline float f3d_maxf(float a, float b) { return a > b ? a : b; }
f3d_perf::AsyncLogRing<64> g_gpu_async_log;
f3d_perf::VramBudgetTracker g_vram_budget;
void f3d_flush_gpu_log()
{
    if (g_gpu_async_log.size() == 0) return;
    FILE *f = fopen("sdmc:/3ds/flash3ds/gpu_trace.log", "a");
    if (!f) return;
    g_gpu_async_log.flush([f](const std::string &line) {
        fprintf(f, "%s\n", line.c_str());
    });
    fclose(f);
}
void f3d_gpu_init_log(const char *msg)
{
    if (!g_gpu_trace_enabled || !msg) return;
    g_gpu_async_log.push(msg);
    if (g_gpu_async_log.size() >= 32) {
        f3d_flush_gpu_log();
    }
}
bool g_is_new_3ds = false;
size_t g_max_parsed_text_cache_entries = 512;
size_t g_bitmap_cache_limit = 12 * 1024 * 1024;
size_t g_preload_budget_bytes = 4 * 1024 * 1024;
GPU_TEXTURE_FILTER_PARAM g_texture_filter = GPU_LINEAR;

struct AudioVoice {
    ndspWaveBuf waves[2];
    void *pcms[2];
    uint16_t sound_id;
    uint16_t loops_remaining;
    uint8_t volume;
    uint32_t instance_id;
    FILE *stream_file;
    size_t stream_data_offset;
    size_t stream_data_length;
    size_t stream_data_remaining;
    size_t stream_block_size;
    bool stream_forever;
};

struct AudioWavHeader {
    uint16_t format;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t sample_rate;
    size_t data_offset;
    size_t data_length;
};

struct CachedSound {
    uint8_t *pcm;
    size_t pcm_length;
    uint16_t channels;
    uint32_t sample_rate;
};

struct CachedParsedText {
    C2D_Text text;
    C2D_Font font;
    uint64_t last_used;
};

C3D_RenderTarget *g_target = NULL;
C3D_RenderTarget *g_hud_target = NULL;
uint32_t g_bitmap_sheets_gen = 1;
uint64_t g_hud_last_signature = 0;
uint64_t g_hud_last_debug_ms = 0;
uint8_t g_hud_dirty_frames = 2;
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
size_t g_remap_selection = 0;
u32 g_last_held_keys = 0;
u32 g_last_circle_mask = 0;
uint8_t g_default_key_codes[F3D_KEYMAP_COUNT] = {};
bool g_learned_keys[256] = {};
uint32_t g_learned_key_uses[256] = {};
bool g_learned_keys_dirty = false;
bool g_manual_keymap = false;
bool g_detected_keys[256] = {};
uint8_t g_static_action_key_codes[256] = {};
size_t g_static_action_key_count = 0;
uint8_t g_virtual_key_codes[256] = {};
size_t g_virtual_key_count = 0;
uint8_t g_virtual_previous_codes[6] = {};
size_t g_virtual_key_page = 0;
uint64_t g_fps_window_start_ms = 0;
uint32_t g_fps_frame_count = 0;
uint32_t g_current_fps = 0;
uint64_t g_last_frame_start_ms = 0;
uint32_t g_frame_duration_ms = 0;
bool g_debug_overlay = false;
bool g_pause_open = false;
bool g_debug_select_suppressed = false;
bool g_zoom_close_b_suppressed = false;
size_t g_pause_selection = 0;
uint32_t g_action_time_ms = 0;
uint32_t g_render_time_ms = 0;
uint32_t g_action_instruction_count = 0;
uint32_t g_action_script_call_count = 0;
uint32_t g_action_vm_time_ms = 0;
uint32_t g_action_input_time_ms = 0;
uint32_t g_action_update_time_ms = 0;
uint32_t g_action_max_script_instructions = 0;
uint32_t g_action_max_script_context = 0;
uint32_t g_action_max_script_frame = 0;
uint32_t g_action_movieclip_count = 0;
uint32_t g_action_active_clip_count = 0;
uint8_t g_last_key_code = 0;
uint32_t g_frame_clip_count = 0;
// DIAG temporaire : compteurs de dessin de la frame courante.
uint32_t g_diag_bitmaps = 0, g_diag_rects = 0, g_diag_texts = 0;
int32_t g_diag_x = 0, g_diag_y = 0, g_diag_w = 0, g_diag_h = 0, g_diag_alpha = 0;
bool g_drawing_hud = false;
uint32_t g_hud_draw_failures_current = 0;
uint32_t g_hud_draw_failures_last = 0;
AudioVoice g_audio_voices[kAudioChannelCount] = {};
std::map<std::string, CachedSound> g_audio_sample_cache;
size_t g_audio_sample_cache_bytes = 0;
int g_pointer_x = 200;
int g_pointer_y = 120;
int g_stage_width = 400;
int g_stage_height = 240;
float g_view_scale = 1.0f;
float g_fit_view_scale = 1.0f;
float g_view_offset_x = 0.0f;
float g_view_offset_y = 0.0f;
float g_zoom_camera_x = 0.0f;
float g_zoom_camera_y = 0.0f;
int g_pass_width = 400;
bool g_zoom_active = false;
bool g_zoom_pass_rendered = false;
bool g_touch_was_down = false;
bool g_mouse_visible = true;
bool g_hand_cursor = false;
uint8_t g_blend_mode = F3D_BLEND_NORMAL;
bool g_apt_closing = false;
bool g_clip_enabled = false;
int32_t g_clip_x = 0;
int32_t g_clip_y = 0;
int32_t g_clip_w = 0;
int32_t g_clip_h = 0;
struct BitmapSheetEntry {
    C2D_SpriteSheet sheet;
    size_t bytes;
    uint64_t last_used;
    std::list<uint32_t>::iterator lru_it;
};
struct DeferredSheetFree {
    C2D_SpriteSheet sheet;
    size_t bytes;
};
struct AtlasMapping {
    uint16_t atlas_id;
    uint16_t subtex_index;
};
struct DynamicArgbTex {
    C3D_Tex tex;
    Tex3DS_SubTexture subtex;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t version = 0;
    size_t bytes = 0;
    uint64_t last_used = 0;
    bool valid = false;
};
std::unordered_map<uintptr_t, DynamicArgbTex> g_dynamic_argb_textures;
size_t g_dynamic_argb_bytes = 0;
size_t g_dynamic_argb_budget = 4 * 1024 * 1024;
std::unordered_map<uint32_t, BitmapSheetEntry> g_bitmap_sheets;
std::unordered_set<uint32_t> g_missing_bitmap_sheets;
std::unordered_set<uint32_t> g_reported_bitmap_load_failures;
std::unordered_set<uint32_t> g_failed_bitmap_sheets_this_frame;
std::list<uint32_t> g_bitmap_lru;
std::unordered_map<uint32_t, AtlasMapping> g_atlas_map;
std::string g_atlas_index_dir;
const char *g_atlas_index_dir_ptr = nullptr;
bool g_atlas_index_loaded = false;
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
    g_fit_view_scale = std::min(screen_width / stage_width, 240.0f / stage_height);
    g_view_scale = g_fit_view_scale;
    g_view_offset_x = (screen_width - stage_width * g_fit_view_scale) * 0.5f;
    g_view_offset_y = (240.0f - stage_height * g_fit_view_scale) * 0.5f;
}

float zoom_view_scale()
{
    return std::max(0.01f, g_fit_view_scale * kZoomFactor);
}

void clamp_zoom_camera()
{
    const float scale = zoom_view_scale();
    const float visible_width = 320.0f / scale;
    const float visible_height =
        (240.0f - (float)kZoomHeaderHeight) / scale;
    g_zoom_camera_x = std::max(0.0f, std::min(
        g_zoom_camera_x, (float)g_stage_width - visible_width));
    g_zoom_camera_y = std::max(0.0f, std::min(
        g_zoom_camera_y, (float)g_stage_height - visible_height));
}

void free_deferred_sheets()
{
    for (const DeferredSheetFree &entry : g_deferred_sheet_frees) {
        C2D_SpriteSheetFree(entry.sheet);
    }
    g_deferred_sheet_frees.clear();
    g_deferred_sheet_bytes = 0;
}

// Safe immediate eviction: C3D_FrameBegin(C3D_FRAME_SYNCDRAW) already waited for
// the previous frame's GPU work, so any sheet not used in the current frame
// (last_used < g_frame_start_clock) is not referenced by queued GPU commands.
size_t evict_unused_bitmap_sheets(size_t bytes_to_free)
{
    size_t freed = 0;
    while (!g_bitmap_lru.empty() && freed < bytes_to_free) {
        const uint32_t oldest_key = g_bitmap_lru.front();
        auto evicted = g_bitmap_sheets.find(oldest_key);
        if (evicted != g_bitmap_sheets.end()) {
            if (evicted->second.last_used >= g_frame_start_clock) break;
            const size_t entry_bytes = evicted->second.bytes;
            g_bitmap_cache_bytes -= entry_bytes;
            C2D_SpriteSheetFree(evicted->second.sheet);
            g_bitmap_sheets.erase(evicted);
            ++g_bitmap_sheets_gen;
            freed += entry_bytes;
        }
        g_bitmap_lru.pop_front();
    }
    return freed;
}

void *alloc_linear_with_eviction(size_t bytes)
{
    void *ptr = linearAlloc(bytes);
    if (!ptr && !g_bitmap_sheets.empty()) {
        const size_t goal = std::max(bytes, g_bitmap_cache_bytes / 2);
        if (evict_unused_bitmap_sheets(goal) > 0) {
            ptr = linearAlloc(bytes);
        }
    }
    return ptr;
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

bool font_supports_text(C2D_Font font, const std::string &value)
{
    if (!font) return false;
    auto *info = C2D_FontGetInfo(font);
    if (!info) return false;
    const uint16_t alter = info->alterCharIndex;
    const unsigned char *p = (const unsigned char *)value.data();
    const unsigned char *end = p + value.size();
    while (p < end) {
        uint32_t cp = *p++;
        if (cp >= 0x80) {
            if ((cp & 0xE0) == 0xC0 && p < end) {
                cp = ((cp & 0x1F) << 6) | (*p++ & 0x3F);
            } else if ((cp & 0xF0) == 0xE0 && p + 1 < end) {
                cp = ((cp & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F);
                p += 2;
            } else if ((cp & 0xF8) == 0xF0 && p + 2 < end) {
                cp = ((cp & 0x07) << 18) | ((p[0] & 0x3F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
                p += 3;
            }
        }
        if (cp <= 0x20) continue;
        const int gi = C2D_FontGlyphIndexFromCodePoint(font, cp);
        if (gi < 0 || (uint16_t)gi == alter) return false;
    }
    return true;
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

    if (font != g_system_font && !font_supports_text(font, value)) return false;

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

C2D_Font load_font_stem(const std::string &stem, const std::string &requested_face,
                        unsigned int size)
{
    char size_suffix[16];
    snprintf(size_suffix, sizeof(size_suffix), "_%u", size);
    const std::string cache_key = stem + size_suffix;
    std::map<std::string, C2D_Font>::const_iterator cached =
        g_custom_fonts.find(cache_key);
    if (cached != g_custom_fonts.end()) return cached->second;

    char path[256];
    int written = snprintf(
        path, sizeof(path), "romfs:/fonts/%s_%u.bcfnt", stem.c_str(), size);
    if (written <= 0 || (size_t)written >= sizeof(path)) {
        fprintf(stderr, "Flash3DS: police demandee=\"%s\" chemin essaye trop long\n",
                requested_face.c_str());
        return NULL;
    }
    C2D_Font font = C2D_FontLoad(path);
    if (!font) {
        written = snprintf(
            path, sizeof(path), "romfs:/fonts/%s.bcfnt", stem.c_str());
        if (written > 0 && (size_t)written < sizeof(path))
            font = C2D_FontLoad(path);
    }
    fprintf(stderr, "Flash3DS: police demandee=\"%s\" chemin essaye=\"%s\" resultat=%s\n",
            requested_face.c_str(), path, font ? "chargee" : "absente");
    g_custom_fonts[cache_key] = font;
    if (font) C2D_FontSetFilter(font, g_texture_filter, g_texture_filter);
    return font;
}

C2D_Font font_for_face(const char *font_face, float requested_height)
{
    const std::string face = font_face ? font_face : "Arial";
    const unsigned int size = requested_height <= 16.0f ? 12
        : requested_height <= 24.0f ? 20 : 30;
    const std::string stem = safe_font_stem(face.c_str());
    if (stem.empty()) return g_system_font;
    char size_suffix[16];
    snprintf(size_suffix, sizeof(size_suffix), "_%u", size);
    const std::string cache_key = stem + size_suffix;
    std::map<std::string, C2D_Font>::const_iterator cached =
        g_custom_fonts.find(cache_key);
    if (cached != g_custom_fonts.end()) {
        return cached->second ? cached->second : g_system_font;
    }

    C2D_Font font = load_font_stem(stem, face, size);
    if (font) return font;

    load_font_aliases();
    std::map<std::string, std::string>::const_iterator alias =
        g_font_aliases.find(fold_font_name(face));
    if (alias != g_font_aliases.end()) {
        const std::string alias_stem = safe_font_stem(alias->second.c_str());
        if (alias_stem != stem) {
            font = load_font_stem(alias_stem, face, size);
            if (font) {
                g_custom_fonts[cache_key] = font;
                return font;
            }
        }
    }
    fprintf(stderr, "Flash3DS: police demandee=\"%s\" resultat=police_systeme\n",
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

bool read_audio_wav_header(FILE *file, size_t file_length, AudioWavHeader *header)
{
    uint8_t riff[12];
    if (fseek(file, 0, SEEK_SET) != 0 ||
        fread(riff, 1, sizeof(riff), file) != sizeof(riff) ||
        memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        return false;
    }

    *header = {};
    size_t offset = 12;
    while (offset + 8 <= file_length) {
        uint8_t chunk_header[8];
        if (fseek(file, (long)offset, SEEK_SET) != 0 ||
            fread(chunk_header, 1, sizeof(chunk_header), file) != sizeof(chunk_header)) {
            return false;
        }
        const uint32_t chunk_length = read_u32_le(chunk_header + 4);
        const size_t chunk_data = offset + 8;
        if ((size_t)chunk_length > file_length - chunk_data) return false;
        if (memcmp(chunk_header, "fmt ", 4) == 0 && chunk_length >= 16) {
            uint8_t format[16];
            if (fread(format, 1, sizeof(format), file) != sizeof(format)) return false;
            header->format = read_u16_le(format);
            header->channels = read_u16_le(format + 2);
            header->sample_rate = read_u32_le(format + 4);
            header->bits_per_sample = read_u16_le(format + 14);
        } else if (memcmp(chunk_header, "data", 4) == 0) {
            header->data_offset = chunk_data;
            header->data_length = chunk_length;
        }
        offset = chunk_data + chunk_length + (chunk_length & 1);
    }
    return header->data_length > 0;
}

void release_audio_voice(int channel)
{
    AudioVoice &voice = g_audio_voices[channel];
    if (voice.stream_file) fclose(voice.stream_file);
    if (voice.pcms[0]) linearFree(voice.pcms[0]);
    if (voice.pcms[1]) linearFree(voice.pcms[1]);
    voice = {};
}

bool queue_audio_stream_chunk(AudioVoice &voice, int channel, int buf_index)
{
    if (!voice.stream_file || !voice.pcms[buf_index]) return false;
    while (voice.stream_data_remaining == 0) {
        if (!voice.stream_forever && voice.loops_remaining == 0) {
            fclose(voice.stream_file);
            voice.stream_file = NULL;
            return false;
        }
        if (!voice.stream_forever) --voice.loops_remaining;
        if (fseek(voice.stream_file, (long)voice.stream_data_offset, SEEK_SET) != 0) {
            fclose(voice.stream_file);
            voice.stream_file = NULL;
            return false;
        }
        voice.stream_data_remaining = voice.stream_data_length;
    }

    size_t bytes = std::min(kAudioStreamBufferBytes, voice.stream_data_remaining);
    bytes -= bytes % voice.stream_block_size;
    if (bytes == 0 ||
        fread(voice.pcms[buf_index], 1, bytes, voice.stream_file) != bytes) {
        fclose(voice.stream_file);
        voice.stream_file = NULL;
        return false;
    }
    voice.stream_data_remaining -= bytes;
    voice.waves[buf_index].data_vaddr = voice.pcms[buf_index];
    voice.waves[buf_index].nsamples = (uint32_t)(bytes / voice.stream_block_size);
    voice.waves[buf_index].looping = false;
    voice.waves[buf_index].status = NDSP_WBUF_FREE;
    DSP_FlushDataCache(voice.pcms[buf_index], bytes);
    ndspChnWaveBufAdd(channel, &voice.waves[buf_index]);
    return true;
}

void reclaim_audio_voices(void)
{
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        AudioVoice &voice = g_audio_voices[channel];
        if (!voice.pcms[0]) continue;
        if (voice.stream_file || voice.pcms[1]) {
            for (int buf = 0; buf < 2; ++buf) {
                if (voice.pcms[buf] && voice.waves[buf].status == NDSP_WBUF_DONE) {
                    queue_audio_stream_chunk(voice, channel, buf);
                }
            }
            const bool done0 = !voice.pcms[0] ||
                voice.waves[0].status == NDSP_WBUF_DONE ||
                voice.waves[0].status == NDSP_WBUF_FREE;
            const bool done1 = !voice.pcms[1] ||
                voice.waves[1].status == NDSP_WBUF_DONE ||
                voice.waves[1].status == NDSP_WBUF_FREE;
            if (!voice.stream_file && done0 && done1) {
                release_audio_voice(channel);
            }
        } else if (voice.waves[0].status == NDSP_WBUF_DONE) {
            if (voice.loops_remaining > 0) {
                --voice.loops_remaining;
                voice.waves[0].status = NDSP_WBUF_FREE;
                ndspChnWaveBufAdd(channel, &voice.waves[0]);
            } else {
                release_audio_voice(channel);
            }
        }
    }
}

void set_audio_voice_volume(int channel)
{
    AudioVoice &voice = g_audio_voices[channel];
    if (!voice.pcms[0]) return;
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
        "DPAD-UP", "DPAD-DOWN", "DPAD-LEFT", "DPAD-RIGHT",
        "CIRCLE-UP", "CIRCLE-DOWN", "CIRCLE-LEFT", "CIRCLE-RIGHT",
        "ZL", "ZR",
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
    if (f3d_platform_save_path(&g_config, "keymap", path, sizeof(path)) == 0) {
        FILE *legacy = fopen(path, "wb");
        if (legacy) {
            fwrite(g_config.key_codes, 1, F3D_KEYMAP_COUNT, legacy);
            fclose(legacy);
        }
    }

    static const char *const names[F3D_KEYMAP_COUNT] = {
        "A", "B", "X", "Y", "L", "R", "START", "SELECT",
        "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT", "DPAD_RIGHT",
        "CIRCLE_UP", "CIRCLE_DOWN", "CIRCLE_LEFT", "CIRCLE_RIGHT",
        "ZL", "ZR", "CSTICK_UP", "CSTICK_DOWN", "CSTICK_LEFT", "CSTICK_RIGHT"
    };
    char ini_path[256];
    if (f3d_platform_user_ini_path(&g_config, ini_path, sizeof(ini_path)) != 0) {
        fprintf(stderr, "Flash3DS: impossible de créer le chemin du game.ini utilisateur\n");
        return;
    }
    std::string preserved;
    FILE *existing = fopen(ini_path, "rb");
    if (existing) {
        char line[256];
        bool in_keys = false;
        while (fgets(line, sizeof(line), existing)) {
            char *header = line;
            while (isspace((unsigned char)*header)) ++header;
            if (*header == '[') {
                char *end = strchr(header, ']');
                if (end) {
                    const size_t section_length = (size_t)(end - header - 1);
                    in_keys = section_length == 4 &&
                        memcmp(header + 1, "keys", 4) == 0;
                }
            }
            if (!in_keys) preserved += line;
        }
        if (ferror(existing)) {
            fclose(existing);
            fprintf(stderr, "Flash3DS: erreur de lecture de %s\n", ini_path);
            return;
        }
        fclose(existing);
    }
    FILE *file = fopen(ini_path, "wb");
    if (!file) {
        fprintf(stderr, "Flash3DS: impossible d'écrire %s\n", ini_path);
        return;
    }
    bool ok = preserved.empty() ||
        fwrite(preserved.data(), 1, preserved.size(), file) == preserved.size();
    if (ok && !preserved.empty() && preserved.back() != '\n')
        ok = fputc('\n', file) != EOF;
    if (ok) ok = fprintf(file, "[keys]\n") > 0;
    for (size_t i = 0; ok && i < F3D_KEYMAP_COUNT; ++i) {
        const uint8_t code = g_config.key_codes[i];
        char value[24] = {};
        const char *key_name = flash_key_name(code);
        if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) {
            value[0] = (char)code;
            key_name = value;
        } else if (code == 0) {
            key_name = "none";
        } else if (code == 8) {
            key_name = "backspace";
        } else if (code == 9) {
            key_name = "tab";
        } else if (code == 13) {
            key_name = "enter";
        } else if (code == 16) {
            key_name = "shift";
        } else if (code == 17) {
            key_name = "control";
        } else if (code == 27) {
            key_name = "escape";
        } else if (code == 32) {
            key_name = "space";
        } else if (code == 37) {
            key_name = "left";
        } else if (code == 38) {
            key_name = "up";
        } else if (code == 39) {
            key_name = "right";
        } else if (code == 40) {
            key_name = "down";
        } else if (strcmp(key_name, "AUTRE") == 0) {
            snprintf(value, sizeof(value), "keycode-%u", (unsigned)code);
            key_name = value;
        }
        ok = fprintf(file, "%s=%s\n", names[i], key_name) > 0;
    }
    if (fclose(file) != 0) ok = false;
    if (!ok) fprintf(stderr, "Flash3DS: erreur d'écriture de %s\n", ini_path);
}

void persist_learned_keys(void)
{
    if (!g_learned_keys_dirty) return;
    char path[256];
    if (f3d_platform_save_path(&g_config, "learned_keys.json", path, sizeof(path)) != 0) {
        fprintf(stderr, "Flash3DS: chemin de learned_keys.json invalide\n");
        return;
    }
    FILE *file = fopen(path, "wb");
    if (!file) {
        fprintf(stderr, "Flash3DS: impossible d'écrire %s\n", path);
        return;
    }
    bool ok = fprintf(file, "{\n  \"schema_version\": 1,\n  \"keys\": [\n") > 0;
    bool first = true;
    for (unsigned code = 1; ok && code < 256; ++code) {
        if (!g_learned_keys[code]) continue;
        ok = fprintf(file, "%s    {\"code\": %u, \"uses\": %lu}",
                     first ? "" : ",\n", code,
                     (unsigned long)g_learned_key_uses[code]) > 0;
        first = false;
    }
    if (ok) ok = fprintf(file, "\n  ]\n}\n") > 0;
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        fprintf(stderr, "Flash3DS: erreur d'écriture de %s\n", path);
        return;
    }
    g_learned_keys_dirty = false;

}

bool keymap_slot_available(size_t slot)
{
    return slot < F3D_KEYMAP_ZL || g_is_new_3ds;
}

void rebuild_virtual_keys(void)
{
    bool assigned[256] = {};
    for (size_t slot = 0; slot < F3D_KEYMAP_COUNT; ++slot) {
        const uint8_t code = g_config.key_codes[slot];
        if (code) g_detected_keys[code] = true;
        if (code && keymap_slot_available(slot)) assigned[code] = true;
    }
    g_virtual_key_count = 0;
    for (unsigned code = 1; code < 256; ++code) {
        if (g_detected_keys[code] && !assigned[code]) {
            g_virtual_key_codes[g_virtual_key_count++] = (uint8_t)code;
        }
    }
    if (g_virtual_key_page * 6 >= g_virtual_key_count) g_virtual_key_page = 0;
}

void load_static_key_codes(const char *property, bool mark_detected)
{
    FILE *file = f3d_platform_open("romfs:/controls.json", "rb");
    if (!file) return;
    char line[2048];
    bool reading_codes = false;
    while (fgets(line, sizeof(line), file)) {
        if (!reading_codes) {
            char property_name[64];
            snprintf(property_name, sizeof(property_name), "\"%s\"", property);
            char *array = strstr(line, property_name);
            if (!array) continue;
            array = strchr(array, '[');
            if (!array) continue;
            reading_codes = true;
            line[sizeof(line) - 1] = '\0';
            char *cursor = array + 1;
            while (*cursor && *cursor != ']') {
                if (*cursor == ',' || isspace((unsigned char)*cursor)) {
                    ++cursor;
                    continue;
                }
                char *end = NULL;
                long code = strtol(cursor, &end, 10);
                if (end == cursor) break;
                if (code > 0 && code < 256) {
                    if (mark_detected) g_detected_keys[code] = true;
                    else if (g_static_action_key_count < 256) {
                        g_static_action_key_codes[g_static_action_key_count++] =
                            (uint8_t)code;
                    }
                }
                cursor = end;
            }
            if (strchr(array, ']')) break;
        } else {
            char *cursor = line;
            while (*cursor && *cursor != ']') {
                if (*cursor == ',' || isspace((unsigned char)*cursor)) {
                    ++cursor;
                    continue;
                }
                char *end = NULL;
                long code = strtol(cursor, &end, 10);
                if (end == cursor) break;
                if (code > 0 && code < 256) {
                    if (mark_detected) g_detected_keys[code] = true;
                    else if (g_static_action_key_count < 256) {
                        g_static_action_key_codes[g_static_action_key_count++] =
                            (uint8_t)code;
                    }
                }
                cursor = end;
            }
            if (strchr(line, ']')) break;
        }
    }
    fclose(file);
}

void load_static_detected_keys(void)
{
    g_static_action_key_count = 0;
    load_static_key_codes("detected_key_codes", true);
    load_static_key_codes("action_key_codes", false);
}

void apply_learned_action_priority(void)
{
    if (g_static_action_key_count == 0) return;
    std::vector<uint8_t> action_codes(
        g_static_action_key_codes,
        g_static_action_key_codes + g_static_action_key_count);
    std::stable_sort(action_codes.begin(), action_codes.end(),
        [](uint8_t left, uint8_t right) {
            return g_learned_key_uses[left] > g_learned_key_uses[right];
        });
    const size_t action_slots[] = {
        F3D_KEYMAP_B, F3D_KEYMAP_X, F3D_KEYMAP_Y
    };
    const size_t mapped = std::min(action_codes.size(),
                                   sizeof(action_slots) / sizeof(action_slots[0]));
    for (size_t i = 0; i < mapped; ++i) {
        g_config.key_codes[action_slots[i]] = action_codes[i];
    }
}

void load_learned_keys(void)
{
    char path[256];
    if (f3d_platform_save_path(&g_config, "learned_keys.json", path, sizeof(path)) != 0)
        return;
    FILE *file = fopen(path, "rb");
    if (!file) return;
    char line[256];
    while (fgets(line, sizeof(line), file)) {
        char *code_field = strstr(line, "\"code\"");
        if (!code_field) continue;
        code_field = strchr(code_field, ':');
        if (!code_field) continue;
        char *end = NULL;
        long code = strtol(code_field + 1, &end, 10);
        if (end == code_field + 1 || code <= 0 || code >= 256) continue;
        g_learned_keys[code] = true;
        g_detected_keys[code] = true;
        char *uses_field = strstr(end, "\"uses\"");
        if (uses_field && (uses_field = strchr(uses_field, ':')) != NULL) {
            unsigned long uses = strtoul(uses_field + 1, NULL, 10);
            g_learned_key_uses[code] = uses > UINT32_MAX
                ? UINT32_MAX : (uint32_t)uses;
        }
    }
    fclose(file);
}

void map_learned_key(uint8_t code)
{
    for (size_t slot = 0; slot < F3D_KEYMAP_COUNT; ++slot) {
        if (g_config.key_codes[slot] == code) return;
    }
    const size_t candidates[] = {
        F3D_KEYMAP_L, F3D_KEYMAP_R, F3D_KEYMAP_ZL, F3D_KEYMAP_ZR,
        F3D_KEYMAP_CSTICK_UP, F3D_KEYMAP_CSTICK_DOWN,
        F3D_KEYMAP_CSTICK_LEFT, F3D_KEYMAP_CSTICK_RIGHT
    };
    for (size_t slot : candidates) {
        if (keymap_slot_available(slot) && g_config.key_codes[slot] == 0) {
            g_config.key_codes[slot] = code;
            rebuild_virtual_keys();
            return;
        }
    }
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

bool draw_ui_rect(float x, float y, float z, float width, float height,
                  uint32_t color)
{
    const bool drawn = C2D_DrawRectSolid(x, y, z, width, height, color);
    if (g_drawing_hud && !drawn) ++g_hud_draw_failures_current;
    return drawn;
}

struct HudDrawScope {
    HudDrawScope()
    {
        g_drawing_hud = true;
        g_hud_draw_failures_current = 0;
    }

    ~HudDrawScope()
    {
        g_drawing_hud = false;
        if (g_hud_draw_failures_current &&
            g_hud_draw_failures_current != g_hud_draw_failures_last) {
            fprintf(stderr, "Flash3DS: HUD draw failures: %lu\n",
                    (unsigned long)g_hud_draw_failures_current);
        }
        g_hud_draw_failures_last = g_hud_draw_failures_current;
    }
};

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
                    draw_ui_rect(x + (float)run_start * scale_x,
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
                    draw_ui_rect(x + (float)run_start, y + (float)row,
                        0.9f, (float)(column - run_start), 1.0f, color);
                    run_start = -1;
                }
            }
        }
    }
}

void draw_flash_key_label(uint8_t code, float x, float y, uint32_t color)
{
    char label[32];
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) {
        snprintf(label, sizeof(label), "%c", toupper(code));
    } else {
        const char *name = code == 0 ? "---" : flash_key_name(code);
        if (strcmp(name, "AUTRE") == 0)
            snprintf(label, sizeof(label), "CODE-%u", (unsigned)code);
        else
            snprintf(label, sizeof(label), "%s", name);
    }
    draw_bitmap_text(label, x, y, color);
}

uint64_t compute_hud_signature(void)
{
    uint64_t h = 14695981039346656037ull;
    auto mix = [&h](uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(g_remap_open ? 1u : 0u);
    mix(g_pause_open ? 1u : 0u);
    mix(g_debug_overlay ? 1u : 0u);
    mix(g_zoom_active ? 1u : 0u);
    mix(g_config.use_bottom_screen ? 1u : 0u);
    mix((uint64_t)g_remap_selection);
    mix((uint64_t)g_pause_selection);
    mix((uint64_t)g_master_volume);
    mix((uint64_t)g_config.cursor_mode);
    mix((uint64_t)g_virtual_key_count);
    mix((uint64_t)g_virtual_key_page);
    for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        mix((uint64_t)g_config.key_codes[i]);
    }
    const size_t first = g_virtual_key_page * 6;
    for (size_t i = 0; i < 6 && first + i < g_virtual_key_count; ++i) {
        mix((uint64_t)g_virtual_key_codes[first + i]);
    }
    return h;
}

void draw_hud_screen(void)
{
    if (!g_hud_target || !g_graphics_ready) return;
    const uint64_t sig = compute_hud_signature();
    const uint64_t now = osGetTime();
    bool need_redraw = false;
    if (sig != g_hud_last_signature) {
        g_hud_last_signature = sig;
        g_hud_dirty_frames = 2;
        g_hud_last_debug_ms = now;
    } else if (g_debug_overlay && (now - g_hud_last_debug_ms >= 500)) {
        g_hud_dirty_frames = 2;
        g_hud_last_debug_ms = now;
    }
    if (g_hud_dirty_frames > 0) {
        --g_hud_dirty_frames;
        need_redraw = true;
    }
    if (!need_redraw) return;
    HudDrawScope draw_scope;
    C2D_TargetClear(g_hud_target, C2D_Color32(9, 14, 25, 255));
    C2D_SceneBegin(g_hud_target);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C2D_ViewReset();
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, 320);
    draw_ui_rect(0.0f, 0.0f, 0.5f, 320.0f, 18.0f,
                      C2D_Color32(27, 38, 57, 255));
    draw_bitmap_text(g_remap_open ? "CONTROLS  TOUCH HEADER TO CLOSE" :
                     "FLASH3DS  L+R+SELECT=DEBUG",
                     7.0f, 6.0f, C2D_Color32(255, 226, 130, 255));
    if (!g_remap_open && !g_config.use_bottom_screen) {
        draw_ui_rect(270.0f, 2.0f, 0.5f, 44.0f, 14.0f,
                          C2D_Color32(54, 78, 105, 255));
        draw_bitmap_text("ZOOM", 276.0f, 6.0f,
                         C2D_Color32(255, 255, 255, 255));
    }

    if (g_remap_open) {
        char row[48];
        for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
            const size_t row_index = i % 11;
            const float x = i < 11 ? 7.0f : 165.0f;
            const uint32_t color = i == g_remap_selection
                ? C2D_Color32(100, 220, 255, 255)
                : C2D_Color32(235, 239, 248, 255);
            snprintf(row, sizeof(row), "%c %-10s=", i == g_remap_selection ? '>' : ' ',
                     keymap_slot_name(i));
            draw_bitmap_text(row, x, 27.0f + row_index * 13.0f, color);
            draw_flash_key_label(g_config.key_codes[i], x + 72.0f,
                                 27.0f + row_index * 13.0f, color);
        }
        draw_bitmap_text("UP/DOWN SELECT  LEFT/RIGHT CHANGE",
                         8.0f, 179.0f, C2D_Color32(220, 228, 240, 255));
        draw_bitmap_text("START RESET  B CLOSE  SAVE: SDMC",
                         8.0f, 194.0f, C2D_Color32(220, 228, 240, 255));
        return;
    }

    if (g_pause_open) {
        static const char *const labels[] = {
            "RESUME", "MASTER VOLUME", "ZOOM", "CURSOR MODE", "CONTROLS"
        };
        char row[48];
        for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
            const uint32_t color = i == g_pause_selection
                ? C2D_Color32(100, 220, 255, 255)
                : C2D_Color32(235, 239, 248, 255);
            if (i == 1) {
                snprintf(row, sizeof(row), "%c %s  %u%%",
                         i == g_pause_selection ? '>' : ' ', labels[i],
                         (unsigned)g_master_volume);
            } else if (i == 2) {
                snprintf(row, sizeof(row), "%c %s  %s",
                         i == g_pause_selection ? '>' : ' ', labels[i],
                         g_config.use_bottom_screen ? "N/A" :
                         g_zoom_active ? "ON" : "OFF");
            } else if (i == 3) {
                const char *mode = g_config.cursor_mode == F3D_CURSOR_TOUCH
                    ? "TOUCH" : g_config.cursor_mode == F3D_CURSOR_STICK
                    ? "STICK" : "DPAD";
                snprintf(row, sizeof(row), "%c %s  %s",
                         i == g_pause_selection ? '>' : ' ', labels[i], mode);
            } else {
                snprintf(row, sizeof(row), "%c %s",
                         i == g_pause_selection ? '>' : ' ', labels[i]);
            }
            draw_bitmap_text(row, 34.0f, 48.0f + (float)i * 24.0f, color);
        }
        draw_bitmap_text("UP/DOWN SELECT  LEFT/RIGHT CHANGE",
                         8.0f, 190.0f, C2D_Color32(220, 228, 240, 255));
        draw_bitmap_text("B OR START RESUME",
                         8.0f, 205.0f, C2D_Color32(220, 228, 240, 255));
        return;
    }

    if (g_debug_overlay) {
        const struct mallinfo heap = mallinfo();
        char line[96];
        snprintf(line, sizeof(line), "FPS %lu  FRAME %lu MS",
                 (unsigned long)g_current_fps, (unsigned long)g_frame_duration_ms);
        draw_bitmap_text(line, 8.0f, 28.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "AS %lu MS  RENDER %lu MS",
                 (unsigned long)g_action_time_ms,
                 (unsigned long)g_render_time_ms);
        draw_bitmap_text(line, 8.0f, 41.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "OPS %lu  CALLS %lu",
                 (unsigned long)g_action_instruction_count,
                 (unsigned long)g_action_script_call_count);
        draw_bitmap_text(line, 8.0f, 54.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "MAX %lu  CLIP %lu FRAME %lu",
                 (unsigned long)g_action_max_script_instructions,
                 (unsigned long)g_action_max_script_context,
                 (unsigned long)g_action_max_script_frame);
        draw_bitmap_text(line, 8.0f, 67.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "VM %lu MS  INPUT %lu MS",
                 (unsigned long)g_action_vm_time_ms,
                 (unsigned long)g_action_input_time_ms);
        draw_bitmap_text(line, 8.0f, 80.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "UPDATE %lu MS",
                 (unsigned long)g_action_update_time_ms);
        draw_bitmap_text(line, 8.0f, 93.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "CLIPS %lu  ACTIVE %lu",
                 (unsigned long)g_action_movieclip_count,
                 (unsigned long)g_action_active_clip_count);
        draw_bitmap_text(line, 8.0f, 106.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "LINEAR FREE %lu KB",
                 (unsigned long)(linearSpaceFree() / 1024));
        draw_bitmap_text(line, 8.0f, 119.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "HEAP USED %lu KB FREE %lu KB",
                 (unsigned long)(heap.uordblks / 1024),
                 (unsigned long)(heap.fordblks / 1024));
        draw_bitmap_text(line, 8.0f, 132.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "GAME %s  MODEL %s",
                 g_config.game_id, g_is_new_3ds ? "NEW3DS" : "3DS");
        draw_bitmap_text(line, 8.0f, 145.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "CURSOR %s",
                 g_config.cursor_mode == F3D_CURSOR_TOUCH ? "TOUCH" :
                 g_config.cursor_mode == F3D_CURSOR_STICK ? "STICK" : "DPAD");
        draw_bitmap_text(line, 8.0f, 158.0f, C2D_Color32(235, 239, 248, 255));
        size_t learned_count = 0;
        for (unsigned code = 1; code < 256; ++code)
            if (g_learned_keys[code]) ++learned_count;
        snprintf(line, sizeof(line), "LEARNED %lu  VIRTUAL %lu",
                 (unsigned long)learned_count,
                 (unsigned long)g_virtual_key_count);
        draw_bitmap_text(line, 8.0f, 171.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "STAGE %dx%d  SCALE %.3f",
                 g_stage_width, g_stage_height, g_view_scale);
        draw_bitmap_text(line, 8.0f, 184.0f, C2D_Color32(235, 239, 248, 255));
        snprintf(line, sizeof(line), "LAST KEY %s  CLIP SETS %lu",
                 flash_key_name(g_last_key_code),
                 (unsigned long)g_frame_clip_count);
        draw_bitmap_text(line, 8.0f, 197.0f, C2D_Color32(235, 239, 248, 255));
        size_t active_audio_voices = 0;
        for (const AudioVoice &voice : g_audio_voices)
            if (voice.pcms[0]) ++active_audio_voices;
        snprintf(line, sizeof(line), "AUDIO %s VOICES %lu HUD FAIL %lu",
                 g_audio_ready ? "ON" : "OFF",
                 (unsigned long)active_audio_voices,
                 (unsigned long)g_hud_draw_failures_last);
        draw_bitmap_text(line, 8.0f, 210.0f,
                         C2D_Color32(235, 239, 248, 255));
        draw_bitmap_text("L+R+START PAUSE  TOUCH HEADER CONTROLS",
                         8.0f, 223.0f, C2D_Color32(255, 226, 130, 255));
        return;
    }

    char row[48];
    for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        if (!g_config.key_codes[i]) continue;
        const size_t row_index = i % 11;
        const float x = i < 11 ? 7.0f : 165.0f;
        snprintf(row, sizeof(row), "%-10s=", keymap_slot_name(i));
        draw_bitmap_text(row, x, 25.0f + row_index * 12.0f,
                         C2D_Color32(170, 192, 220, 255));
        draw_flash_key_label(g_config.key_codes[i], x + 72.0f,
                             25.0f + row_index * 12.0f,
                             C2D_Color32(248, 248, 255, 255));
    }
    if (g_virtual_key_count == 0) {
        draw_bitmap_text("ALL DETECTED KEYS ARE MAPPED",
                         8.0f, 177.0f, C2D_Color32(125, 135, 150, 255));
    } else {
        const size_t page_count = (g_virtual_key_count + 5) / 6;
        const size_t first = g_virtual_key_page * 6;
        for (size_t i = 0; i < 6 && first + i < g_virtual_key_count; ++i) {
            const float x = 7.0f + (float)i * 51.0f;
            const uint32_t color = C2D_Color32(92, 102, 119, 255);
            draw_ui_rect(x, 176.0f, 0.5f, 47.0f, 43.0f, color);
            draw_flash_key_label(g_virtual_key_codes[first + i],
                                 x + 7.0f, 184.0f,
                                 C2D_Color32(220, 224, 232, 255));
            draw_bitmap_text("TOUCH", x + 6.0f, 201.0f,
                             C2D_Color32(220, 224, 232, 255));
        }
        if (page_count > 1) {
            char page[40];
            snprintf(page, sizeof(page), "PAGE %u/%u TOUCH L/R",
                     (unsigned)(g_virtual_key_page + 1),
                     (unsigned)page_count);
            draw_bitmap_text(page, 8.0f, 224.0f,
                             C2D_Color32(220, 228, 240, 255));
        }
    }
}

void draw_zoom_overlay()
{
    HudDrawScope draw_scope;
    draw_ui_rect(0.0f, 0.0f, 1.0f, 320.0f,
                      (float)kZoomHeaderHeight,
                      C2D_Color32(18, 27, 43, 235));
    draw_bitmap_text("ZOOM  L+CIRCLE PAN  B/TAP HEADER EXIT",
                     6.0f, 6.0f, C2D_Color32(255, 226, 130, 255));
}

void draw_pointer_cursor()
{
    if (!g_mouse_visible) return;
    f3d_platform_set_clip_rect(false, 0, 0, 0, 0);
    f3d_platform_set_blend_mode(F3D_BLEND_NORMAL);
    C2D_Flush();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    const float scale = std::max(g_view_scale, 0.01f);
    const float x = (float)g_pointer_x + 0.5f;
    const float y = (float)g_pointer_y + 0.5f;
    const float arm = (g_hand_cursor ? 13.0f : 11.0f) / scale;
    const float outline = 5.0f / scale;
    const float stroke = 3.0f / scale;
    const float center = (g_hand_cursor ? 6.0f : 4.0f) / scale;
    const uint32_t black = C2D_Color32(0, 0, 0, 255);
    const uint32_t fill = g_hand_cursor
        ? C2D_Color32(100, 255, 170, 255)
        : C2D_Color32(255, 255, 255, 255);
    const uint32_t dot = g_hand_cursor
        ? C2D_Color32(255, 255, 255, 255)
        : C2D_Color32(255, 210, 0, 255);
    C2D_DrawRectSolid(x - arm, y - outline * 0.5f, 0.96f,
                      arm * 2.0f, outline, black);
    C2D_DrawRectSolid(x - outline * 0.5f, y - arm, 0.96f,
                      outline, arm * 2.0f, black);
    C2D_DrawRectSolid(x - arm + outline, y - stroke * 0.5f, 0.98f,
                      (arm - outline) * 2.0f, stroke, fill);
    C2D_DrawRectSolid(x - stroke * 0.5f, y - arm + outline, 0.98f,
                      stroke, (arm - outline) * 2.0f, fill);
    C2D_DrawRectSolid(x - center * 0.5f, y - center * 0.5f, 1.0f,
                      center, center, dot);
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
    g_manual_keymap = true;
    persist_keymap();
    rebuild_virtual_keys();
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
    snprintf(directory, sizeof(directory), "sdmc:/3ds/flash3ds/%s", config->game_id);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/flash3ds", 0777);
    mkdir(directory, 0777);
    int written = strcmp(key, "game.ini") == 0 ||
                  strcmp(key, "learned_keys.json") == 0
        ? snprintf(out, capacity, "%s/%s", directory, key)
        : snprintf(out, capacity, "%s/%s.sav", directory, key);
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

int f3d_platform_replace_file(const char *source, const char *destination)
{
    if (!source || !destination) return -1;

    struct stat destination_stat;
    if (stat(destination, &destination_stat) != 0) {
        return errno == ENOENT && rename(source, destination) == 0 ? 0 : -1;
    }

    char backup[512];
    bool moved_old_file = false;
    for (unsigned int attempt = 0; attempt < 100; ++attempt) {
        int written = snprintf(
            backup, sizeof(backup), "%s.f3d-backup-%u", destination, attempt);
        if (written <= 0 || (size_t)written >= sizeof(backup)) return -1;
        struct stat backup_stat;
        if (stat(backup, &backup_stat) == 0) continue;
        if (errno != ENOENT || rename(destination, backup) != 0) return -1;
        moved_old_file = true;
        break;
    }
    if (!moved_old_file) return -1;

    if (rename(source, destination) != 0) {
        if (rename(backup, destination) != 0) {
            fprintf(stderr,
                    "Flash3DS: restauration de %s impossible; sauvegarde conservée dans %s\n",
                    destination, backup);
        }
        return -1;
    }
    remove(backup);
    return 0;
}

int f3d_platform_user_ini_path(const F3DConfig *config, char *out, size_t capacity)
{
    if (!config || !out || capacity == 0) return -1;
    char directory[192];
    snprintf(directory, sizeof(directory), "sdmc:/3ds/flash3ds/%s", config->game_id);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/flash3ds", 0777);
    mkdir(directory, 0777);
    int written = snprintf(out, capacity, "%s/game.ini", directory);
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
    g_last_circle_mask = 0;
    g_last_key_code = 0;
    g_master_volume = 100;
    g_frame_clip_count = 0;
    memset(g_learned_keys, 0, sizeof(g_learned_keys));
    memset(g_learned_key_uses, 0, sizeof(g_learned_key_uses));
    memset(g_detected_keys, 0, sizeof(g_detected_keys));
    g_learned_keys_dirty = false;
    g_manual_keymap = false;
    memset(g_virtual_previous_codes, 0, sizeof(g_virtual_previous_codes));
    g_virtual_key_page = 0;
    g_remap_open = false;
    g_debug_overlay = false;
    g_zoom_active = false;
    g_zoom_pass_rendered = false;
    g_pause_open = false;
    g_debug_select_suppressed = false;
    g_zoom_close_b_suppressed = false;
    g_zoom_camera_x = 0.0f;
    g_zoom_camera_y = 0.0f;
    char user_ini_path[256];
    bool has_user_ini = false;
    if (f3d_platform_user_ini_path(config, user_ini_path, sizeof(user_ini_path)) == 0) {
        FILE *user_ini = fopen(user_ini_path, "rb");
        if (user_ini) {
            has_user_ini = true;
            fclose(user_ini);
        }
    }
    char keymap_path[256];
    bool has_saved_keymap = false;
    if (!has_user_ini &&
        f3d_platform_save_path(config, "keymap", keymap_path, sizeof(keymap_path)) == 0) {
        FILE *keymap = fopen(keymap_path, "rb");
        if (keymap) {
            uint8_t saved[F3D_KEYMAP_COUNT];
            size_t saved_size = fread(saved, 1, sizeof(saved), keymap);
            if (saved_size == sizeof(saved) || saved_size == 12) {
                memcpy(g_config.key_codes, saved, saved_size);
                has_saved_keymap = true;
            } else if (saved_size == 18) {
                memcpy(g_config.key_codes, saved, 12);
                memcpy(g_config.key_codes + F3D_KEYMAP_ZL, saved + 12, 6);
                has_saved_keymap = true;
            }
            fclose(keymap);
        }
    }
    if (!g_romfs_ready) {
        g_romfs_ready = R_SUCCEEDED(romfsInit());
    }
    bool is_new_3ds = false;
    APT_CheckNew3DS(&is_new_3ds);
    g_is_new_3ds = is_new_3ds;
    load_static_detected_keys();
    load_learned_keys();
    g_manual_keymap = has_user_ini || has_saved_keymap;
    if (!g_manual_keymap) apply_learned_action_priority();
    std::vector<uint8_t> learned_codes;
    for (unsigned code = 1; code < 256; ++code) {
        if (g_learned_keys[code]) learned_codes.push_back((uint8_t)code);
    }
    std::sort(learned_codes.begin(), learned_codes.end(), [](uint8_t left, uint8_t right) {
        return g_learned_key_uses[left] != g_learned_key_uses[right]
            ? g_learned_key_uses[left] > g_learned_key_uses[right] : left < right;
    });
    for (uint8_t code : learned_codes) map_learned_key(code);
    rebuild_virtual_keys();
    osSetSpeedupEnable(is_new_3ds);
    {
        FILE *trace_flag = fopen("sdmc:/3ds/flash3ds/gpu_trace", "r");
        if (trace_flag) {
            g_gpu_trace_enabled = true;
            fclose(trace_flag);
            f3d_gpu_init_log("gpu init: begin");
        }
    }
    g_bitmap_cache_limit = is_new_3ds ? (36 * 1024 * 1024) : (12 * 1024 * 1024);
    g_preload_budget_bytes = is_new_3ds ? (12 * 1024 * 1024) : (4 * 1024 * 1024);
    g_dynamic_argb_budget = is_new_3ds ? (12 * 1024 * 1024) : (4 * 1024 * 1024);
    g_max_parsed_text_cache_entries = is_new_3ds ? 1536 : 512;
    g_texture_filter = GPU_LINEAR;

    g_cfgu_ready = R_SUCCEEDED(cfguInit());
    gfxInitDefault();
    if (!C3D_Init(is_new_3ds ? 0x100000 : 0x80000)) {
        gfxExit();
        if (g_cfgu_ready) {
            cfguExit();
            g_cfgu_ready = false;
        }
        return -1;
    }
    if (!C2D_Init(is_new_3ds ? 16384 : 8192)) {
        C3D_Fini();
        gfxExit();
        if (g_cfgu_ready) {
            cfguExit();
            g_cfgu_ready = false;
        }
        return -1;
    }
    C2D_Prepare();
    C2D_SetTintMode(C2D_TintMult);
    f3d_gpu_init_log("gpu init: ready");
    if (g_cfgu_ready) {
        g_system_font = C2D_FontLoadSystem(CFG_REGION_USA);
    }
    if (g_system_font) {
        C2D_FontSetFilter(g_system_font, g_texture_filter, g_texture_filter);
    }
    g_text_buffer_capacity = g_is_new_3ds ? 32768 : 16384;
    g_text_buffer = C2D_TextBufNew(g_text_buffer_capacity);
    if (!g_text_buffer) {
        g_text_buffer_capacity = 0;
        if (g_system_font) {
            C2D_FontFree(g_system_font);
            g_system_font = NULL;
        }
        fprintf(stderr, "Flash3DS: impossible de creer le tampon de texte.\n");
    }
    auto create_stencil_screen_target = [](gfxScreen_t screen) -> C3D_RenderTarget * {
        const int width = (screen == GFX_BOTTOM) ? 320 : 400;
        C3D_RenderTarget *rt = C3D_RenderTargetCreate(
            240, width, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
        if (!rt) return NULL;
        C3D_RenderTargetSetOutput(rt, screen, GFX_LEFT,
            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) |
            GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
            GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |
            GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
        return rt;
    };
    g_target = create_stencil_screen_target(
        config->use_bottom_screen ? GFX_BOTTOM : GFX_TOP);
    g_hud_target = create_stencil_screen_target(
        config->use_bottom_screen ? GFX_TOP : GFX_BOTTOM);
    if (!g_target || !g_hud_target) {
        if (g_target) C3D_RenderTargetDelete(g_target);
        if (g_hud_target) C3D_RenderTargetDelete(g_hud_target);
        g_target = NULL;
        g_hud_target = NULL;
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
    const Result audio_init_result = ndspInit();
    if (R_SUCCEEDED(audio_init_result)) {
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspSetOutputCount(2);
        ndspSetMasterVol(1.0f);
        g_audio_ready = true;
    } else {
        g_audio_ready = false;
        fprintf(stderr, "Flash3DS: initialisation NDSP impossible (0x%08lx)\n",
                (unsigned long)audio_init_result);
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
    clamp_zoom_camera();
    g_pointer_x = width / 2;
    g_pointer_y = height / 2;
}

void f3d_platform_shutdown(void)
{
    f3d_flush_gpu_log();
    persist_learned_keys();
    if (g_graphics_ready && !g_apt_closing) C3D_FrameSync();
    free_deferred_sheets();
    for (auto it = g_bitmap_sheets.begin();
         it != g_bitmap_sheets.end(); ++it) {
        C2D_SpriteSheetFree(it->second.sheet);
    }
    for (auto it = g_dynamic_argb_textures.begin();
         it != g_dynamic_argb_textures.end(); ++it) {
        if (it->second.valid) C3D_TexDelete(&it->second.tex);
    }
    g_dynamic_argb_textures.clear();
    g_dynamic_argb_bytes = 0;
    g_bitmap_sheets.clear();
    ++g_bitmap_sheets_gen;
    g_hud_dirty_frames = 2;
    g_missing_bitmap_sheets.clear();
    g_reported_bitmap_load_failures.clear();
    g_failed_bitmap_sheets_this_frame.clear();
    g_bitmap_lru.clear();
    g_atlas_map.clear();
    g_atlas_index_dir.clear();
    g_atlas_index_dir_ptr = nullptr;
    g_atlas_index_loaded = false;
    g_bitmap_cache_bytes = 0;
    g_parsed_text_cache.clear();
    g_parsed_text_cache_entries = 0;
    std::set<C2D_Font> freed_fonts;
    for (std::map<std::string, C2D_Font>::iterator it = g_custom_fonts.begin();
         it != g_custom_fonts.end(); ++it) {
        if (it->second && freed_fonts.insert(it->second).second)
            C2D_FontFree(it->second);
    }
    g_custom_fonts.clear();
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        release_audio_voice(channel);
    }
    if (g_audio_ready) {
        ndspExit();
        g_audio_ready = false;
    }
    for (std::map<std::string, CachedSound>::iterator it =
             g_audio_sample_cache.begin();
         it != g_audio_sample_cache.end(); ++it) {
        free(it->second.pcm);
    }
    g_audio_sample_cache.clear();
    g_audio_sample_cache_bytes = 0;
    if (g_graphics_ready) {
        C3D_RenderTargetDelete(g_target);
        if (g_hud_target) C3D_RenderTargetDelete(g_hud_target);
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
        g_hud_target = NULL;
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

bool f3d_platform_is_paused(void)
{
    return g_pause_open || g_remap_open;
}

void f3d_platform_set_runtime_timings(
    uint32_t action_ms, uint32_t render_ms, uint32_t instruction_count,
    uint32_t script_call_count, uint32_t max_script_instructions,
    uint32_t max_script_context, uint32_t max_script_frame,
    uint32_t vm_time_ms, uint32_t input_time_ms, uint32_t update_time_ms,
    uint32_t movieclip_count, uint32_t active_clip_count)
{
    g_action_time_ms = action_ms;
    g_render_time_ms = render_ms;
    g_action_instruction_count = instruction_count;
    g_action_script_call_count = script_call_count;
    g_action_vm_time_ms = vm_time_ms;
    g_action_input_time_ms = input_time_ms;
    g_action_update_time_ms = update_time_ms;
    g_action_max_script_instructions = max_script_instructions;
    g_action_max_script_context = max_script_context;
    g_action_max_script_frame = max_script_frame;
    g_action_movieclip_count = movieclip_count;
    g_action_active_clip_count = active_clip_count;
}

void f3d_platform_learn_key(uint8_t code)
{
    if (code == 0) return;
    const bool is_new_key = !g_learned_keys[code];
    g_learned_keys[code] = true;
    g_detected_keys[code] = true;
    if (g_learned_key_uses[code] < UINT32_MAX) ++g_learned_key_uses[code];
    g_learned_keys_dirty = true;
    if (is_new_key && !g_manual_keymap) {
        apply_learned_action_priority();
        rebuild_virtual_keys();
    }
    if (is_new_key) map_learned_key(code);
}

void f3d_platform_debug_log(const char *category, const char *message)
{
    fprintf(stderr, "[%s] %s\n", category ? category : "RUNTIME", message ? message : "");
}

void f3d_platform_poll(F3DPlatformInput *input)
{
    if (!input) return;
    memset(input, 0, sizeof(*input));
    update_view_transform();
    reclaim_audio_voices();
    hidScanInput();
    u32 held = hidKeysHeld();
    u32 down = hidKeysDown();
    const bool apt_running = aptMainLoop();
    if (!apt_running) g_apt_closing = true;
    input->quit = !apt_running;
    const u32 previous_held = g_last_held_keys;
    const u32 previous_circle_mask = g_last_circle_mask;
    g_last_held_keys = held;
    circlePosition circle;
    hidCircleRead(&circle);
    const u32 circle_mask =
        (circle.dy > 60 ? 1u : 0u) |
        (circle.dy < -60 ? 2u : 0u) |
        (circle.dx < -60 ? 4u : 0u) |
        (circle.dx > 60 ? 8u : 0u);
    g_last_circle_mask = circle_mask;
    const bool touching = (held & KEY_TOUCH) != 0;
    touchPosition touch = {};
    if (touching) hidTouchRead(&touch);
    const bool touch_started = touching && !g_touch_was_down;
    bool ui_touch = false;
    const bool zoom_close_pressed = g_zoom_active && (down & KEY_B) != 0;
    if (zoom_close_pressed) {
        g_zoom_active = false;
        g_zoom_close_b_suppressed = true;
    }
    const bool debug_chord = (held & KEY_SELECT) &&
        (held & KEY_L) && (held & KEY_R);
    const u32 debug_chord_mask = KEY_SELECT | KEY_L | KEY_R;
    const bool debug_hotkey = debug_chord &&
        (previous_held & debug_chord_mask) != debug_chord_mask;
    if (debug_chord) g_debug_select_suppressed = true;
    if (!g_remap_open && !g_pause_open && debug_hotkey) {
        g_debug_overlay = !g_debug_overlay;
    }
    const bool pause_hotkey = (down & KEY_START) &&
        (held & KEY_L) && (held & KEY_R);
    if (!g_remap_open && !g_pause_open && pause_hotkey) {
        g_pause_open = true;
        g_pause_selection = 0;
        g_zoom_active = false;
        g_debug_overlay = false;
        persist_learned_keys();
    }
    if (touch_started && !g_config.use_bottom_screen && touch.py < 20) {
        if (g_zoom_active) {
            g_zoom_active = false;
        } else if (!g_remap_open && touch.px >= 270) {
            g_zoom_active = true;
            clamp_zoom_camera();
        } else {
            g_remap_open = !g_remap_open;
            if (g_remap_open) {
                g_zoom_active = false;
                g_debug_overlay = false;
                g_remap_selection = 0;
            }
        }
        ui_touch = true;
    }
    if (g_pause_open) {
        auto activate_pause_item = [&]() {
            switch (g_pause_selection) {
            case 0:
                g_pause_open = false;
                persist_learned_keys();
                break;
            case 2:
                if (g_config.use_bottom_screen) break;
                g_zoom_active = !g_zoom_active;
                if (g_zoom_active) clamp_zoom_camera();
                g_pause_open = false;
                break;
            case 3:
                g_config.cursor_mode = (F3DCursorMode)(
                    ((int)g_config.cursor_mode + 1) % 3);
                break;
            case 4:
                g_pause_open = false;
                g_remap_open = true;
                g_remap_selection = 0;
                g_manual_keymap = true;
                persist_learned_keys();
                break;
            default:
                break;
            }
        };
        if ((down & KEY_B) || ((down & KEY_START) && !pause_hotkey)) {
            g_pause_open = false;
            persist_learned_keys();
        } else {
            if (down & KEY_UP)
                g_pause_selection = (g_pause_selection + 4) % 5;
            if (down & KEY_DOWN)
                g_pause_selection = (g_pause_selection + 1) % 5;
            if (g_pause_selection == 1) {
                if (down & KEY_LEFT)
                    f3d_platform_set_master_volume(
                        g_master_volume > 10 ? g_master_volume - 10 : 0);
                if (down & KEY_RIGHT)
                    f3d_platform_set_master_volume(
                        g_master_volume < 90 ? g_master_volume + 10 : 100);
            } else if (g_pause_selection == 3) {
                if (down & KEY_LEFT)
                    g_config.cursor_mode = (F3DCursorMode)(
                        ((int)g_config.cursor_mode + 2) % 3);
                if (down & KEY_RIGHT)
                    g_config.cursor_mode = (F3DCursorMode)(
                        ((int)g_config.cursor_mode + 1) % 3);
            } else if (down & KEY_A) {
                activate_pause_item();
            }
            if (touch_started && touch.py >= 42 && touch.py < 168) {
                g_pause_selection = (size_t)(touch.py - 42) / 24;
                if (g_pause_selection < 5) activate_pause_item();
            }
        }
        g_touch_was_down = touching;
        return;
    }
    if (g_remap_open) {
        if (down & KEY_UP) g_remap_selection = (g_remap_selection + F3D_KEYMAP_COUNT - 1) % F3D_KEYMAP_COUNT;
        if (down & KEY_DOWN) g_remap_selection = (g_remap_selection + 1) % F3D_KEYMAP_COUNT;
        if (down & KEY_LEFT) cycle_keymap_value(g_remap_selection, -1);
        if (down & KEY_RIGHT) cycle_keymap_value(g_remap_selection, 1);
        if (down & KEY_START) {
            memcpy(g_config.key_codes, g_default_key_codes, sizeof(g_default_key_codes));
            g_manual_keymap = true;
            persist_keymap();
            rebuild_virtual_keys();
        }
        if (down & KEY_B)
            g_remap_open = false;
        if (touch_started && !ui_touch && touch.py >= 24 && touch.py < 168) {
            const size_t column = touch.px < 160 ? 0 : 1;
            const size_t row = (size_t)(touch.py - 24) / 13;
            const size_t selection = column * 11 + row;
            if (selection < F3D_KEYMAP_COUNT) g_remap_selection = selection;
            ui_touch = true;
        }
        if (touch_started) ui_touch = true;
        for (uint8_t code : g_virtual_previous_codes) {
            if (code) input->key_released[code] = 1;
        }
        memset(g_virtual_previous_codes, 0, sizeof(g_virtual_previous_codes));
        input->pointer_x = g_pointer_x;
        input->pointer_y = g_pointer_y;
        g_touch_was_down = touching;
        persist_learned_keys();
        return;
    }
    const bool zoom_pan = g_zoom_active && (held & KEY_L) != 0;
    if (zoom_pan) {
        const float scale = zoom_view_scale();
        g_zoom_camera_x += (float)circle.dx * 0.08f / scale;
        g_zoom_camera_y -= (float)circle.dy * 0.08f / scale;
        clamp_zoom_camera();
    }
    const u32 key_masks[F3D_KEYMAP_COUNT] = {
        KEY_A, KEY_B, KEY_X, KEY_Y, KEY_L, KEY_R, KEY_START, KEY_SELECT,
        KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
        0, 0, 0, 0,
        KEY_ZL, KEY_ZR, KEY_CSTICK_UP, KEY_CSTICK_DOWN,
        KEY_CSTICK_LEFT, KEY_CSTICK_RIGHT
    };
    uint8_t was_down[256] = {};
    uint8_t is_down[256] = {};
    uint8_t pressed[256] = {};
    for (size_t i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        if (zoom_pan &&
            (i == F3D_KEYMAP_L ||
             (i >= F3D_KEYMAP_CIRCLE_UP && i <= F3D_KEYMAP_CIRCLE_RIGHT))) {
            continue;
        }
        if (i == F3D_KEYMAP_A) {
            continue;
        }
        if (g_config.cursor_mode == F3D_CURSOR_STICK &&
            (i >= F3D_KEYMAP_CIRCLE_UP && i <= F3D_KEYMAP_CIRCLE_RIGHT)) {
            continue;
        }
        if (g_config.cursor_mode == F3D_CURSOR_DPAD &&
            (i >= F3D_KEYMAP_DPAD_UP && i <= F3D_KEYMAP_DPAD_RIGHT)) {
            continue;
        }
        if (i == F3D_KEYMAP_SELECT &&
            (debug_chord || g_debug_select_suppressed)) continue;
        if (i == F3D_KEYMAP_B && g_zoom_close_b_suppressed) continue;
        const uint8_t code = g_config.key_codes[i];
        if (!code || !keymap_slot_available(i)) continue;
        bool was_held = key_masks[i] && (previous_held & key_masks[i]);
        bool is_held = key_masks[i] && (held & key_masks[i]);
        bool pressed_now = key_masks[i] && (down & key_masks[i]);
        if (i >= F3D_KEYMAP_CIRCLE_UP && i <= F3D_KEYMAP_CIRCLE_RIGHT) {
            const u32 bit = 1u << (i - F3D_KEYMAP_CIRCLE_UP);
            was_held = (previous_circle_mask & bit) != 0;
            is_held = (circle_mask & bit) != 0;
            pressed_now = !was_held && is_held;
        }
        if (was_held) was_down[code] = 1;
        if (is_held) is_down[code] = 1;
        if (pressed_now) pressed[code] = 1;
    }
    uint8_t virtual_mask = 0;
    bool virtual_touch = false;
    if (!g_zoom_active && !g_config.use_bottom_screen && touching &&
        !ui_touch && touch.py >= 176 && touch.py < 219) {
        const size_t button = touch.px / 51;
        const size_t index = g_virtual_key_page * 6 + button;
        if (button < 6 && touch.px < 312 && index < g_virtual_key_count) {
            virtual_mask = (uint8_t)(1u << button);
            virtual_touch = true;
        }
    } else if (!g_zoom_active && !g_config.use_bottom_screen &&
               touch_started && !ui_touch && touch.py >= 220 &&
               g_virtual_key_count > 6 && touch.px < 160) {
        const size_t pages = (g_virtual_key_count + 5) / 6;
        if (g_virtual_key_page > 0) --g_virtual_key_page;
        else g_virtual_key_page = pages - 1;
        ui_touch = true;
    } else if (!g_zoom_active && !g_config.use_bottom_screen &&
               touch_started && !ui_touch && touch.py >= 220 &&
               g_virtual_key_count > 6 && touch.px >= 160) {
        const size_t pages = (g_virtual_key_count + 5) / 6;
        g_virtual_key_page = (g_virtual_key_page + 1) % pages;
        ui_touch = true;
    }
    for (size_t button = 0; button < 6; ++button) {
        const size_t index = g_virtual_key_page * 6 + button;
        const bool current = (virtual_mask & (1u << button)) != 0;
        const uint8_t code = index < g_virtual_key_count
            ? g_virtual_key_codes[index] : 0;
        const uint8_t previous_code = g_virtual_previous_codes[button];
        if (current && code) is_down[code] = 1;
        if (current && code && previous_code != code) pressed[code] = 1;
        if (previous_code) was_down[previous_code] = 1;
        g_virtual_previous_codes[button] = current ? code : 0;
    }
    for (unsigned code = 1; code < 256; ++code) {
        input->key_down[code] = is_down[code];
        input->key_pressed[code] = pressed[code] ||
            (is_down[code] && !was_down[code]);
        input->key_released[code] = was_down[code] && !is_down[code];
        if (input->key_pressed[code]) g_last_key_code = (uint8_t)code;
    }
    input->buttons[F3D_BUTTON_L] = (held & KEY_L) != 0 && !zoom_pan;
    input->buttons[F3D_BUTTON_R] = (held & KEY_R) != 0;
    input->buttons[F3D_BUTTON_ZL] = (held & KEY_ZL) != 0;
    input->buttons[F3D_BUTTON_ZR] = (held & KEY_ZR) != 0;
    input->buttons[F3D_BUTTON_CSTICK_UP] = (held & KEY_CSTICK_UP) != 0;
    input->buttons[F3D_BUTTON_CSTICK_DOWN] = (held & KEY_CSTICK_DOWN) != 0;
    input->buttons[F3D_BUTTON_CSTICK_LEFT] = (held & KEY_CSTICK_LEFT) != 0;
    input->buttons[F3D_BUTTON_CSTICK_RIGHT] = (held & KEY_CSTICK_RIGHT) != 0;
    input->buttons[F3D_BUTTON_A] = (held & KEY_A) != 0;
    input->buttons[F3D_BUTTON_B] =
        (held & KEY_B) != 0 && !g_zoom_close_b_suppressed;
    input->buttons[F3D_BUTTON_X] = (held & KEY_X) != 0;
    input->buttons[F3D_BUTTON_Y] = (held & KEY_Y) != 0;
    input->buttons[F3D_BUTTON_START] = (held & KEY_START) != 0;
    input->buttons[F3D_BUTTON_SELECT] =
        (held & KEY_SELECT) != 0 &&
        !debug_chord && !g_debug_select_suppressed;

    input->pointer_pressed = false;
    if (virtual_touch || ui_touch) {
        input->pointer_down = false;
        input->pointer_pressed = false;
    } else if (touching) {
        if (g_zoom_active) {
            const float scale = zoom_view_scale();
            g_pointer_x = f3d_map_touch_coordinate(
                touch.px, 320, 320, -g_zoom_camera_x * scale,
                scale, g_stage_width);
            g_pointer_y = f3d_map_touch_coordinate(
                touch.py, 240, 240,
                (float)kZoomHeaderHeight - g_zoom_camera_y * scale,
                scale, g_stage_height);
        } else {
            const int target_width = g_config.use_bottom_screen ? 320 : 400;
            g_pointer_x = f3d_map_touch_coordinate(
                touch.px, 320, target_width, g_view_offset_x,
                g_view_scale, g_stage_width);
            g_pointer_y = f3d_map_touch_coordinate(
                touch.py, 240, 240, g_view_offset_y,
                g_view_scale, g_stage_height);
        }
        input->pointer_pressed = touch_started;
        input->pointer_down = true;
    } else {
        if (g_config.cursor_mode == F3D_CURSOR_STICK) {
            if (!zoom_pan) {
                g_pointer_x += circle.dx / 32;
                g_pointer_y -= circle.dy / 32;
            }
        } else if (g_config.cursor_mode == F3D_CURSOR_DPAD) {
            if (held & KEY_LEFT) g_pointer_x -= 5;
            if (held & KEY_RIGHT) g_pointer_x += 5;
            if (held & KEY_UP) g_pointer_y -= 5;
            if (held & KEY_DOWN) g_pointer_y += 5;
        }
        input->pointer_pressed = (down & KEY_A) != 0;
        input->pointer_down = (held & KEY_A) != 0;
    }

    if (g_pointer_x < 0) g_pointer_x = 0;
    if (g_pointer_y < 0) g_pointer_y = 0;
    if (g_pointer_x >= g_stage_width) g_pointer_x = g_stage_width - 1;
    if (g_pointer_y >= g_stage_height) g_pointer_y = g_stage_height - 1;
    input->pointer_x = g_pointer_x;
    input->pointer_y = g_pointer_y;
    g_touch_was_down = touching;
    if (!(held & KEY_SELECT)) g_debug_select_suppressed = false;
    if (!(held & KEY_B)) g_zoom_close_b_suppressed = false;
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

void f3d_platform_set_hand_cursor(bool enabled)
{
    g_hand_cursor = enabled;
}

void f3d_platform_set_mouse_visible(bool visible)
{
    g_mouse_visible = visible;
}

void f3d_platform_begin_frame(uint32_t background_color)
{
    if (!g_graphics_ready) {
        return;
    }
    update_view_transform();
    g_pass_width = g_config.use_bottom_screen ? 320 : 400;
    g_zoom_pass_rendered = false;
    g_last_frame_start_ms = osGetTime();
    g_diag_bitmaps = g_diag_rects = g_diag_texts = 0;
    g_diag_x = g_diag_y = g_diag_w = g_diag_h = g_diag_alpha = 0;
    g_clip_enabled = false;
    g_frame_clip_count = 0;
    g_stencil_depth = 0;
    g_blend_mode = F3D_BLEND_NORMAL;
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
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
    C2D_ViewReset();
    C2D_ViewTranslate(g_view_offset_x, g_view_offset_y);
    C2D_ViewScale(g_view_scale, g_view_scale);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, (u32)g_pass_width);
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
    const int32_t screen_width = g_pass_width;
    g_clip_enabled = enabled;
    g_clip_x = x;
    g_clip_y = y;
    g_clip_w = width;
    g_clip_h = height;
    if (enabled) ++g_frame_clip_count;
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
    int32_t top = (int32_t)floor(screen_width - screen_right);
    int32_t right = (int32_t)ceil(240.0 - screen_top);
    int32_t bottom = (int32_t)ceil(screen_width - screen_left);
    left = std::max<int32_t>(0, std::min<int32_t>(240, left));
    right = std::max<int32_t>(left, std::min<int32_t>(240, right));
    top = std::max<int32_t>(0, std::min<int32_t>(screen_width, top));
    bottom = std::max<int32_t>(top, std::min<int32_t>(screen_width, bottom));
    if (right <= left || bottom <= top) {
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 1, 1);
        return;
    }
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)left, (u32)top,
                   (u32)right, (u32)bottom);
}

void f3d_platform_set_blend_mode(uint8_t mode)
{
    if (!g_graphics_ready || mode == g_blend_mode) return;
    g_blend_mode = mode;
    C2D_Flush();
    switch (mode) {
    case F3D_BLEND_ADD:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE,
                       GPU_SRC_ALPHA, GPU_ONE);
        break;
    case F3D_BLEND_MULTIPLY:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_DST_COLOR, GPU_ONE_MINUS_SRC_ALPHA,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_SCREEN:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ONE, GPU_ONE_MINUS_SRC_COLOR,
                       GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_LIGHTEN:
        C3D_AlphaBlend(GPU_BLEND_MAX, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_DARKEN:
        C3D_AlphaBlend(GPU_BLEND_MIN, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_SUBTRACT:
        C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_ERASE:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ZERO, GPU_ONE_MINUS_SRC_ALPHA,
                       GPU_ZERO, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_INVERT:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ONE_MINUS_DST_COLOR, GPU_ZERO,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_ALPHA:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_ZERO, GPU_ONE,
                       GPU_ZERO, GPU_SRC_ALPHA);
        break;
    case F3D_BLEND_OVERLAY:
    case F3D_BLEND_HARDLIGHT:
        // Single-pass PICA200 approximation: 2 * src * dst (matches Flashporter's
        // single-pass overlay/hardlight path when no scene copy is bound).
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_DST_COLOR, GPU_SRC_COLOR,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    case F3D_BLEND_DIFFERENCE:
        // Single-pass PICA200 reverse subtract (dst - src).
        C3D_AlphaBlend(GPU_BLEND_REVERSE_SUBTRACT, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    default:
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                       GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        break;
    }
}

bool f3d_platform_supports_stencil(void)
{
    return g_graphics_ready && g_target != NULL;
}

void f3d_platform_stencil_begin_mask(void)
{
    if (!g_graphics_ready || g_stencil_depth >= 254) return;
    C2D_Flush();
    C3D_DepthTest(false, GPU_ALWAYS, (GPU_WRITEMASK)0);
    C3D_StencilTest(true, GPU_EQUAL, g_stencil_depth, 0xFF, 0xFF);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_INCR);
}

void f3d_platform_stencil_apply_mask(void)
{
    if (!g_graphics_ready || g_stencil_depth >= 254) return;
    C2D_Flush();
    ++g_stencil_depth;
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(true, GPU_EQUAL, g_stencil_depth, 0xFF, 0);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
}

void f3d_platform_stencil_end_mask(void)
{
    if (!g_graphics_ready || g_stencil_depth <= 0) return;
    C2D_Flush();
    C3D_DepthTest(false, GPU_ALWAYS, (GPU_WRITEMASK)0);
    C3D_StencilTest(true, GPU_EQUAL, g_stencil_depth, 0xFF, 0xFF);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_DECR);
}

void f3d_platform_stencil_close_mask(void)
{
    if (!g_graphics_ready || g_stencil_depth <= 0) return;
    C2D_Flush();
    --g_stencil_depth;
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(g_stencil_depth > 0, GPU_EQUAL, g_stencil_depth, 0xFF, 0);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
}

bool f3d_platform_begin_zoom_pass(uint32_t background_color)
{
    if (!g_graphics_ready || !g_zoom_active || g_remap_open ||
        g_config.use_bottom_screen || !g_hud_target) {
        return false;
    }

    draw_pointer_cursor();
    C2D_Flush();
    g_pass_width = 320;
    g_view_scale = zoom_view_scale();
    clamp_zoom_camera();
    g_view_offset_x = -g_zoom_camera_x * g_view_scale;
    g_view_offset_y = (float)kZoomHeaderHeight -
        g_zoom_camera_y * g_view_scale;
    g_clip_enabled = false;
    g_zoom_pass_rendered = true;

    C2D_TargetClear(g_hud_target, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(g_hud_target);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C2D_ViewReset();
    C2D_ViewTranslate(g_view_offset_x, g_view_offset_y);
    C2D_ViewScale(g_view_scale, g_view_scale);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 240, 320);
    C2D_DrawRectSolid(0.0f, 0.0f, 0.5f, (float)g_stage_width,
                      (float)g_stage_height, swf_color_to_c2d(background_color));
    return true;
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
            if (g_audio_voices[candidate].pcms[0] && g_audio_voices[candidate].sound_id == sound_id) {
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
    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    uint32_t sample_rate = 0;
    const uint8_t *pcm_data = NULL;
    size_t pcm_length = 0;
    uint8_t *wav_data = NULL;
    size_t wav_length = 0;
    const auto cached_sound = g_audio_sample_cache.find(path);
    if (cached_sound != g_audio_sample_cache.end()) {
        channels = cached_sound->second.channels;
        sample_rate = cached_sound->second.sample_rate;
        bits_per_sample = 16;
        format = 1;
        pcm_data = cached_sound->second.pcm;
        pcm_length = cached_sound->second.pcm_length;
    } else {
        FILE *file = fopen(path, "rb");
        if (!file) return -1;
        if (fseek(file, 0, SEEK_END) != 0) {
            fclose(file);
            return -1;
        }
        const long file_length = ftell(file);
        if (file_length < 44) {
            fclose(file);
            return -1;
        }
        AudioWavHeader header = {};
        if (!read_audio_wav_header(file, (size_t)file_length, &header)) {
            fclose(file);
            return -1;
        }
        const size_t header_block_size = (size_t)header.channels * 2;
        if (header.format == 1 && (header.channels == 1 || header.channels == 2) &&
            header.bits_per_sample == 16 && header.sample_rate > 0 &&
            header.data_length % header_block_size == 0 &&
            header.data_length > kAudioStreamThresholdBytes) {
            int channel = -1;
            for (int candidate = 0; candidate < kAudioChannelCount; ++candidate) {
                if (!g_audio_voices[candidate].pcms[0]) {
                    channel = candidate;
                    break;
                }
            }
            if (channel < 0) {
                fclose(file);
                return -1;
            }
            void *linear_pcm0 = alloc_linear_with_eviction(kAudioStreamBufferBytes);
            if (!linear_pcm0) {
                fclose(file);
                return -1;
            }
            void *linear_pcm1 = alloc_linear_with_eviction(kAudioStreamBufferBytes);
            if (fseek(file, (long)header.data_offset, SEEK_SET) != 0) {
                linearFree(linear_pcm0);
                if (linear_pcm1) linearFree(linear_pcm1);
                fclose(file);
                return -1;
            }

            AudioVoice &voice = g_audio_voices[channel];
            voice = {};
            voice.pcms[0] = linear_pcm0;
            voice.pcms[1] = linear_pcm1;
            voice.sound_id = sound_id;
            voice.loops_remaining = loops == F3D_SOUND_LOOP_FOREVER
                ? 0 : (uint16_t)(loops - 1);
            voice.volume = volume > 100 ? 100 : volume;
            voice.instance_id = instance_id;
            voice.stream_file = file;
            voice.stream_data_offset = header.data_offset;
            voice.stream_data_length = header.data_length;
            voice.stream_data_remaining = header.data_length;
            voice.stream_block_size = header_block_size;
            voice.stream_forever = loops == F3D_SOUND_LOOP_FOREVER;
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            ndspChnSetFormat(
                channel, header.channels == 1
                    ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
            ndspChnSetRate(channel, (float)header.sample_rate);
            ndspChnSetInterp(channel, NDSP_INTERP_POLYPHASE);
            set_audio_voice_volume(channel);
            if (!queue_audio_stream_chunk(voice, channel, 0)) {
                release_audio_voice(channel);
                return -1;
            }
            if (voice.pcms[1]) {
                queue_audio_stream_chunk(voice, channel, 1);
            }
            return 0;
        }
        if ((size_t)file_length > kMaxSoundDataBytes + 4096 ||
            fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            return -1;
        }
        wav_length = (size_t)file_length;
        wav_data = (uint8_t *)malloc(wav_length);
        if (!wav_data) {
            fclose(file);
            return -1;
        }
        const bool read_ok = fread(wav_data, 1, wav_length, file) == wav_length;
        fclose(file);
        if (!read_ok || memcmp(wav_data, "RIFF", 4) != 0 ||
            memcmp(wav_data + 8, "WAVE", 4) != 0) {
            free(wav_data);
            return -1;
        }

        size_t offset = 12;
        while (offset + 8 <= wav_length) {
            const uint8_t *chunk = wav_data + offset;
            const uint32_t chunk_length = read_u32_le(chunk + 4);
            const size_t chunk_data = offset + 8;
            if ((size_t)chunk_length > wav_length - chunk_data) break;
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
    }

    size_t block_size = (size_t)channels * 2;
    if (format != 1 || (channels != 1 && channels != 2) ||
        bits_per_sample != 16 || sample_rate == 0 ||
        pcm_length == 0 || pcm_length > kMaxSoundDataBytes ||
        pcm_length % block_size != 0 || !pcm_data) {
        free(wav_data);
        return -1;
    }
    if (cached_sound == g_audio_sample_cache.end() &&
        pcm_length <= kSoundCacheEntryLimit &&
        g_audio_sample_cache_bytes + pcm_length <= kSoundCacheLimit) {
        uint8_t *cached_pcm = (uint8_t *)malloc(pcm_length);
        if (cached_pcm) {
            memcpy(cached_pcm, pcm_data, pcm_length);
            CachedSound entry = {cached_pcm, pcm_length, channels, sample_rate};
            g_audio_sample_cache[path] = entry;
            g_audio_sample_cache_bytes += pcm_length;
        }
    }

    int channel = -1;
    for (int candidate = 0; candidate < kAudioChannelCount; ++candidate) {
        if (!g_audio_voices[candidate].pcms[0]) {
            channel = candidate;
            break;
        }
    }
    if (channel < 0) {
        free(wav_data);
        return -1;
    }

    // Duplicate short finite sounds; requeue the DMA buffer for larger repeats.
    const bool forever = loops == F3D_SOUND_LOOP_FOREVER;
    size_t repeats = 1;
    if (!forever && loops > 1 &&
        pcm_length <= kMaxSoundDataBytes / (size_t)loops) {
        repeats = loops;
    }
    const bool hardware_loop = forever;
    void *linear_pcm = alloc_linear_with_eviction(pcm_length * repeats);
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
    voice.pcms[0] = linear_pcm;
    voice.sound_id = sound_id;
    voice.loops_remaining = !forever && loops > repeats
        ? (uint16_t)(loops - repeats) : 0;
    voice.volume = volume > 100 ? 100 : volume;
    voice.instance_id = instance_id;
    voice.waves[0].data_vaddr = linear_pcm;
    voice.waves[0].nsamples = (uint32_t)(pcm_length * repeats / block_size);
    voice.waves[0].looping = hardware_loop;
    voice.waves[0].status = NDSP_WBUF_FREE;
    ndspChnWaveBufClear(channel);
    ndspChnReset(channel);
    ndspChnSetFormat(
        channel,
        channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetRate(channel, (float)sample_rate);
    ndspChnSetInterp(channel, NDSP_INTERP_POLYPHASE);
    set_audio_voice_volume(channel);
    DSP_FlushDataCache(linear_pcm, pcm_length * repeats);
    ndspChnWaveBufAdd(channel, &voice.waves[0]);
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
        if (g_audio_voices[channel].pcms[0] &&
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
        if (g_audio_voices[channel].pcms[0] &&
            g_audio_voices[channel].instance_id == instance_id) {
            ndspChnWaveBufClear(channel);
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            release_audio_voice(channel);
        }
    }
}

void f3d_platform_stop_sound(uint16_t sound_id)
{
    if (!g_audio_ready) {
        return;
    }
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        if (g_audio_voices[channel].pcms[0] && g_audio_voices[channel].sound_id == sound_id) {
            ndspChnWaveBufClear(channel);
            ndspChnWaveBufClear(channel);
            ndspChnReset(channel);
            release_audio_voice(channel);
        }
    }
}

void f3d_platform_stop_sounds(void)
{
    for (int channel = 0; channel < kAudioChannelCount; ++channel) {
        ndspChnWaveBufClear(channel);
        ndspChnReset(channel);
        if (g_audio_voices[channel].pcms[0] || g_audio_voices[channel].pcms[1] ||
            g_audio_voices[channel].stream_file) {
            release_audio_voice(channel);
        }
    }
}

static inline bool f3d_bounds_visible(float min_x, float min_y, float max_x, float max_y)
{
    if (max_x <= min_x || max_y <= min_y) return false;
    const float cull_x0 = g_clip_enabled ? (float)g_clip_x : 0.0f;
    const float cull_y0 = g_clip_enabled ? (float)g_clip_y : 0.0f;
    const float cull_x1 = g_clip_enabled ? (float)(g_clip_x + g_clip_w) : (float)g_stage_width;
    const float cull_y1 = g_clip_enabled ? (float)(g_clip_y + g_clip_h) : (float)g_stage_height;
    return max_x > cull_x0 && min_x < cull_x1 && max_y > cull_y0 && min_y < cull_y1;
}

static inline bool f3d_rect_visible(const F3DRect *rect)
{
    if (rect->is_polygon) {
        const float min_x = f3d_minf(f3d_minf(rect->points[0], rect->points[2]),
                                     f3d_minf(rect->points[4], rect->points[6]));
        const float max_x = f3d_maxf(f3d_maxf(rect->points[0], rect->points[2]),
                                     f3d_maxf(rect->points[4], rect->points[6]));
        const float min_y = f3d_minf(f3d_minf(rect->points[1], rect->points[3]),
                                     f3d_minf(rect->points[5], rect->points[7]));
        const float max_y = f3d_maxf(f3d_maxf(rect->points[1], rect->points[3]),
                                     f3d_maxf(rect->points[5], rect->points[7]));
        return f3d_bounds_visible(min_x, min_y, max_x, max_y);
    }
    const bool has_float_bounds =
        rect->points[2] > rect->points[0] && rect->points[5] > rect->points[1];
    const float rx = has_float_bounds ? rect->points[0] : (float)rect->x;
    const float ry = has_float_bounds ? rect->points[1] : (float)rect->y;
    const float rw = has_float_bounds
        ? (rect->points[2] - rect->points[0]) : (float)rect->width;
    const float rh = has_float_bounds
        ? (rect->points[5] - rect->points[1]) : (float)rect->height;
    return f3d_bounds_visible(rx, ry, rx + rw, ry + rh);
}

void f3d_platform_draw_rect(const F3DRect *rect)
{
    if (!g_graphics_ready || !rect || (rect->color & 0xFFu) == 0u ||
        !f3d_rect_visible(rect)) {
        return;
    }
    ++g_diag_rects;
    u32 color = swf_color_to_c2d(rect->color);
    if (rect->is_polygon) {
        C2D_DrawTriangle(rect->points[0], rect->points[1], color,
            rect->points[2], rect->points[3], color,
            rect->points[6], rect->points[7], color, 0.5f);
        C2D_DrawTriangle(rect->points[0], rect->points[1], color,
            rect->points[6], rect->points[7], color,
            rect->points[4], rect->points[5], color, 0.5f);
    } else {
        const bool has_float_bounds =
            rect->points[2] > rect->points[0] && rect->points[5] > rect->points[1];
        const float rx = has_float_bounds ? rect->points[0] : (float)rect->x;
        const float ry = has_float_bounds ? rect->points[1] : (float)rect->y;
        const float rw = has_float_bounds
            ? (rect->points[2] - rect->points[0]) : (float)rect->width;
        const float rh = has_float_bounds
            ? (rect->points[5] - rect->points[1]) : (float)rect->height;
        C2D_DrawRectSolid(rx, ry, 0.5f, rw, rh, color);
    }
}

void ensure_atlas_index_loaded(const char *asset_directory)
{
    const char *dir = (asset_directory && asset_directory[0]) ? asset_directory : "";
    if (g_atlas_index_loaded && (dir == g_atlas_index_dir_ptr || g_atlas_index_dir == dir)) {
        g_atlas_index_dir_ptr = dir;
        return;
    }
    g_atlas_index_loaded = true;
    g_atlas_index_dir = dir;
    g_atlas_index_dir_ptr = dir;
    g_atlas_map.clear();
    char path[256];
    if (dir[0]) {
        const size_t root_length = strlen(dir);
        snprintf(path, sizeof(path), "%s%simages/atlas_index.tsv", dir,
                 dir[root_length - 1] == '/' ? "" : "/");
    } else {
        snprintf(path, sizeof(path), "romfs:/images/atlas_index.tsv");
    }
    FILE *file = fopen(path, "rb");
    if (!file) return;
    char line[128];
    while (fgets(line, sizeof(line), file)) {
        unsigned asset_id = 0, atlas_id = 0, subtex_index = 0;
        if (sscanf(line, "%u\t%u\t%u", &asset_id, &atlas_id, &subtex_index) == 3 &&
            atlas_id <= 0xFFFFu && subtex_index <= 0xFFFFu) {
            g_atlas_map[(uint32_t)asset_id] = {
                (uint16_t)atlas_id, (uint16_t)subtex_index
            };
        }
    }
    fclose(file);
}

C2D_SpriteSheet acquire_bitmap_sheet(uint16_t bitmap_id, const char *asset_directory,
                                       uint16_t asset_file_id, bool *defer_sheet_free,
                                       uint16_t *subtex_index_out)
{
    *defer_sheet_free = false;
    *subtex_index_out = 0;
    ensure_atlas_index_loaded(asset_directory);
    static uint32_t s_mru_gen = 0;
    static uint64_t s_mru_frame_clock = 0;
    static const char *s_mru_dir = NULL;
    static uint16_t s_mru_file_id = 0;
    static uint16_t s_mru_bitmap_id = 0;
    static uint16_t s_mru_subtex = 0;
    static C2D_SpriteSheet s_mru_sheet = NULL;
    if (s_mru_sheet && s_mru_gen == g_bitmap_sheets_gen &&
        s_mru_frame_clock == g_frame_start_clock &&
        s_mru_dir == g_atlas_index_dir_ptr &&
        s_mru_file_id == asset_file_id &&
        s_mru_bitmap_id == bitmap_id) {
        *subtex_index_out = s_mru_subtex;
        return s_mru_sheet;
    }
    uint32_t cache_key = (uint32_t)bitmap_id;
    bool is_atlas = false;
    uint16_t atlas_id = 0;
    auto atlas_it = g_atlas_map.find((uint32_t)asset_file_id);
    if (atlas_it != g_atlas_map.end()) {
        is_atlas = true;
        atlas_id = atlas_it->second.atlas_id;
        *subtex_index_out = atlas_it->second.subtex_index;
        cache_key = 0x10000u + (uint32_t)atlas_id;
    }
    auto it = g_bitmap_sheets.find(cache_key);
    if (it != g_bitmap_sheets.end()) {
        if (it->second.last_used < g_frame_start_clock) {
            it->second.last_used = ++g_bitmap_clock;
            g_bitmap_lru.splice(g_bitmap_lru.end(), g_bitmap_lru, it->second.lru_it);
        }
        s_mru_gen = g_bitmap_sheets_gen;
        s_mru_frame_clock = g_frame_start_clock;
        s_mru_dir = g_atlas_index_dir_ptr;
        s_mru_file_id = asset_file_id;
        s_mru_bitmap_id = bitmap_id;
        s_mru_subtex = *subtex_index_out;
        s_mru_sheet = it->second.sheet;
        return it->second.sheet;
    }
    if (g_missing_bitmap_sheets.find(cache_key) != g_missing_bitmap_sheets.end()) return NULL;
    if (g_failed_bitmap_sheets_this_frame.find(cache_key) !=
        g_failed_bitmap_sheets_this_frame.end()) return NULL;

    char path[256];
    if (asset_directory && asset_directory[0]) {
        const size_t root_length = strlen(asset_directory);
        if (is_atlas) {
            snprintf(path, sizeof(path), "%s%simages/atlas_%u.t3x", asset_directory,
                     asset_directory[root_length - 1] == '/' ? "" : "/",
                     (unsigned)atlas_id);
        } else {
            snprintf(path, sizeof(path), "%s%simages/%u.t3x", asset_directory,
                     asset_directory[root_length - 1] == '/' ? "" : "/",
                     (unsigned)asset_file_id);
        }
    } else {
        if (is_atlas) {
            snprintf(path, sizeof(path), "romfs:/images/atlas_%u.t3x",
                     (unsigned)atlas_id);
        } else {
            snprintf(path, sizeof(path), "romfs:/images/%u.t3x",
                     (unsigned)asset_file_id);
        }
    }
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (!sheet && !g_bitmap_sheets.empty()) {
        if (evict_unused_bitmap_sheets(std::max<size_t>(g_bitmap_cache_bytes / 2, 1024 * 1024)) > 0) {
            sheet = C2D_SpriteSheetLoad(path);
        }
    }
    if (!sheet) {
        FILE *probe = fopen(path, "rb");
        if (probe) {
            fclose(probe);
            g_failed_bitmap_sheets_this_frame.insert(cache_key);
            if (g_reported_bitmap_load_failures.insert(cache_key).second) {
                fprintf(stderr,
                        "Flash3DS: chargement temporairement indisponible pour %s; nouvel essai a la prochaine frame\n",
                        path);
            }
        } else {
            g_missing_bitmap_sheets.insert(cache_key);
            g_reported_bitmap_load_failures.erase(cache_key);
            fprintf(stderr, "Flash3DS: image absente: %s\n", path);
        }
        return NULL;
    }
    C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, *subtex_index_out);
    if (!loaded.tex || !loaded.subtex ||
        loaded.subtex->width <= 0 || loaded.subtex->height <= 0) {
        C2D_SpriteSheetFree(sheet);
        g_failed_bitmap_sheets_this_frame.insert(cache_key);
        if (g_reported_bitmap_load_failures.insert(cache_key).second) {
            fprintf(stderr,
                    "Flash3DS: image illisible pour %u; nouvel essai a la prochaine frame\n",
                    (unsigned)asset_file_id);
        }
        return NULL;
    }
    C3D_TexSetFilter(loaded.tex, g_texture_filter, g_texture_filter);
    g_reported_bitmap_load_failures.erase(cache_key);
    const size_t bytes = loaded.tex->size;
    if (bytes > g_bitmap_cache_limit) {
        *defer_sheet_free = true;
    } else {
        while (!g_bitmap_lru.empty() &&
               g_bitmap_cache_bytes + g_deferred_sheet_bytes + bytes > g_bitmap_cache_limit) {
            const uint32_t oldest_key = g_bitmap_lru.front();
            auto evicted = g_bitmap_sheets.find(oldest_key);
            if (evicted != g_bitmap_sheets.end()) {
                if (evicted->second.last_used >= g_frame_start_clock) break;
                g_bitmap_cache_bytes -= evicted->second.bytes;
                g_deferred_sheet_bytes += evicted->second.bytes;
                g_deferred_sheet_frees.push_back({evicted->second.sheet, evicted->second.bytes});
                g_bitmap_sheets.erase(evicted);
                ++g_bitmap_sheets_gen;
            }
            g_bitmap_lru.pop_front();
        }
        const uint64_t last_used = ++g_bitmap_clock;
        g_bitmap_lru.push_back(cache_key);
        auto lru_it = std::prev(g_bitmap_lru.end());
        BitmapSheetEntry entry = {sheet, bytes, last_used, lru_it};
        g_bitmap_cache_bytes += bytes;
        g_bitmap_sheets[cache_key] = entry;
    }
    return sheet;
}

void f3d_platform_preload_bitmap(uint16_t bitmap_id, const char *asset_directory,
                                 uint16_t asset_file_id)
{
    if (!g_graphics_ready || g_bitmap_cache_bytes >= g_preload_budget_bytes) return;
    bool defer_sheet_free = false;
    uint16_t subtex_index = 0;
    C2D_SpriteSheet sheet = acquire_bitmap_sheet(
        bitmap_id, asset_directory, asset_file_id, &defer_sheet_free, &subtex_index);
    if (sheet && defer_sheet_free) {
        C2D_SpriteSheetFree(sheet);
    }
}

void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t bitmap_format,
                              const F3DRect *rect, const char *asset_directory,
                              uint16_t asset_file_id)
{
    (void)bitmap_format;
    if (!g_graphics_ready || !rect) return;
    ++g_diag_bitmaps;
    // Garde la plus grande image demandee pendant cette frame.
    if ((int64_t)rect->width * rect->height > (int64_t)g_diag_w * g_diag_h) {
        g_diag_x = rect->x;
        g_diag_y = rect->y;
        g_diag_w = rect->width;
        g_diag_h = rect->height;
        g_diag_alpha = (int32_t)(rect->color & 0xFF);
    }
    if ((rect->color & 0xFF) == 0 || !f3d_rect_visible(rect)) return;
    bool defer_sheet_free = false;
    uint16_t subtex_index = 0;
    C2D_SpriteSheet sheet = acquire_bitmap_sheet(
        bitmap_id, asset_directory, asset_file_id, &defer_sheet_free, &subtex_index);
    if (!sheet) return;
    C2D_Image image = C2D_SpriteSheetGetImage(sheet, subtex_index);
    if (!image.tex || !image.subtex || image.subtex->width <= 0 || image.subtex->height <= 0) {
        if (defer_sheet_free) C2D_SpriteSheetFree(sheet);
        return;
    }
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, swf_color_to_c2d(rect->color), 1.0f);
    if (rect->is_polygon) {
        const float dx = rect->points[2] - rect->points[0];
        const float dy = rect->points[3] - rect->points[1];
        const float ex = rect->points[4] - rect->points[0];
        const float ey = rect->points[5] - rect->points[1];
        const float image_width = sqrtf(dx * dx + dy * dy);
        const float image_height = sqrtf(ex * ex + ey * ey);
        const float determinant = dx * ey - dy * ex;
        const float dot_product = dx * ex + dy * ey;
        if (fabsf(dot_product) > 0.001f &&
            fabsf(determinant) > 0.001f &&
            image_width > 0.0f && image.subtex->height > 0) {
            C3D_Mtx previous_view;
            C2D_ViewSave(&previous_view);
            C2D_ViewTranslate(rect->points[0], rect->points[1]);
            C2D_ViewRotate(atan2f(dy, dx));
            C2D_ViewShear(dot_product / determinant, 0.0f);
            C2D_ViewScale(
                image_width / image.subtex->width,
                determinant / (image_width * image.subtex->height));
            C2D_DrawImageAt(image, 0.0f, 0.0f, 0.5f, &tint);
            C2D_ViewRestore(&previous_view);
            if (defer_sheet_free) {
                C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, 0);
                const size_t bytes = loaded.tex ? loaded.tex->size : 0;
                g_deferred_sheet_bytes += bytes;
                g_deferred_sheet_frees.push_back({sheet, bytes});
            }
            return;
        }
        const float center_x = (rect->points[0] + rect->points[2] + rect->points[4] + rect->points[6]) * 0.25f;
        const float center_y = (rect->points[1] + rect->points[3] + rect->points[5] + rect->points[7]) * 0.25f;
        const float det = dx * ey - dy * ex;
        if (det < 0.0f) {
            C3D_Mtx previous_view;
            C2D_ViewSave(&previous_view);
            C2D_ViewTranslate(center_x, center_y);
            C2D_ViewRotate(atan2f(dy, dx));
            C2D_ViewScale(
                image_width / image.subtex->width,
                -image_height / image.subtex->height);
            C2D_DrawImageAt(image, -image.subtex->width * 0.5f,
                            -image.subtex->height * 0.5f, 0.5f, &tint);
            C2D_ViewRestore(&previous_view);
        } else {
            const float angle = atan2f(dy, dx);
            const C2D_DrawParams params = {
                {center_x, center_y, image_width, image_height},
                {image_width * 0.5f, image_height * 0.5f},
                0.5f, angle
            };
            C2D_DrawImage(image, &params, &tint);
        }
    } else {
        const bool has_float_bounds =
            rect->points[2] > rect->points[0] && rect->points[5] > rect->points[1];
        const float rx = has_float_bounds ? rect->points[0] : (float)rect->x;
        const float ry = has_float_bounds ? rect->points[1] : (float)rect->y;
        const float rw = has_float_bounds
            ? (rect->points[2] - rect->points[0]) : (float)rect->width;
        const float rh = has_float_bounds
            ? (rect->points[5] - rect->points[1]) : (float)rect->height;
        C2D_DrawImageAt(image, rx, ry, 0.5f, &tint,
            rw / image.subtex->width,
            rh / image.subtex->height);
    }
    if (defer_sheet_free) {
        C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, 0);
        const size_t bytes = loaded.tex ? loaded.tex->size : 0;
        g_deferred_sheet_bytes += bytes;
        g_deferred_sheet_frees.push_back({sheet, bytes});
    }
}

void f3d_platform_draw_argb_bitmap(uintptr_t cache_id, uint32_t version,
                                   uint32_t width, uint32_t height,
                                   const uint32_t *pixels, const F3DRect *rect)
{
    if (!g_graphics_ready || !rect || !pixels || width == 0 || height == 0) return;
    if ((rect->color & 0xFFu) == 0u || !f3d_rect_visible(rect)) return;
    const uint32_t max_side = 1024;
    const uint32_t src_w = std::min(width, max_side);
    const uint32_t src_h = std::min(height, max_side);
    uint32_t tw = 8, th = 8;
    while (tw < src_w) tw *= 2;
    while (th < src_h) th *= 2;

    const size_t new_bytes = (size_t)tw * (size_t)th * 4u;
    if (new_bytes > g_dynamic_argb_budget) return;

    DynamicArgbTex &entry = g_dynamic_argb_textures[cache_id];
    const bool needs_realloc = !entry.valid || entry.tex.width != tw || entry.tex.height != th;
    if (needs_realloc) {
        if (entry.valid) {
            if (g_dynamic_argb_bytes >= entry.bytes) g_dynamic_argb_bytes -= entry.bytes;
            else g_dynamic_argb_bytes = 0;
            C3D_TexDelete(&entry.tex);
            entry.valid = false;
            entry.bytes = 0;
        }
        // Evict oldest dynamic BitmapData textures until total byte budget fits.
        while (g_dynamic_argb_bytes + new_bytes > g_dynamic_argb_budget) {
            auto victim = g_dynamic_argb_textures.end();
            uint64_t oldest_tick = UINT64_MAX;
            for (auto it = g_dynamic_argb_textures.begin(); it != g_dynamic_argb_textures.end(); ++it) {
                if (it->first != cache_id && it->second.valid && it->second.last_used < oldest_tick) {
                    oldest_tick = it->second.last_used;
                    victim = it;
                }
            }
            if (victim == g_dynamic_argb_textures.end()) break;
            if (g_dynamic_argb_bytes >= victim->second.bytes) g_dynamic_argb_bytes -= victim->second.bytes;
            else g_dynamic_argb_bytes = 0;
            C3D_TexDelete(&victim->second.tex);
            g_dynamic_argb_textures.erase(victim);
        }
        if (g_dynamic_argb_bytes + new_bytes > g_dynamic_argb_budget) return;
        if (!C3D_TexInit(&entry.tex, (u16)tw, (u16)th, GPU_RGBA8)) return;
        C3D_TexSetFilter(&entry.tex, g_texture_filter, g_texture_filter);
        entry.valid = true;
        entry.bytes = (size_t)entry.tex.size;
        g_dynamic_argb_bytes += entry.bytes;
        entry.version = 0;
    }
    entry.last_used = ++g_bitmap_clock;

    if (entry.version != version || entry.width != src_w || entry.height != src_h) {
        static constexpr uint32_t kMortonX[8] = {0, 1, 4, 5, 16, 17, 20, 21};
        static constexpr uint32_t kMortonY[8] = {0, 2, 8, 10, 32, 34, 40, 42};
        uint32_t *dst32 = static_cast<uint32_t *>(entry.tex.data);
        const bool shrunk = !needs_realloc && (src_w < entry.width || src_h < entry.height);
        if ((needs_realloc && (src_w < tw || src_h < th)) || shrunk) {
            memset(dst32, 0, entry.tex.size);
        }
        // Fast tile-ordered ARGB32 -> PICA200 RGBA8 (little-endian uint32: A, B, G, R).
        // Writing one 8x8 tile at a time keeps destination writes contiguous in L1 cache.
        const uint32_t tiles_per_row = tw >> 3;
        const uint32_t min_ty = th - src_h;
        const uint32_t first_tile_y = min_ty >> 3;
        const uint32_t tiles_x = (src_w + 7u) >> 3;
        for (uint32_t tile_y = first_tile_y; tile_y < (th >> 3); ++tile_y) {
            const uint32_t ty_base = tile_y << 3;
            const uint32_t y_local_start = (ty_base < min_ty) ? (min_ty - ty_base) : 0u;
            uint32_t *row_tile_base = dst32 + (tile_y * tiles_per_row << 6);
            for (uint32_t tile_x = 0; tile_x < tiles_x; ++tile_x) {
                const uint32_t x_base = tile_x << 3;
                const uint32_t x_end = (x_base + 8u <= src_w) ? 8u : (src_w - x_base);
                uint32_t *tile_dst = row_tile_base + (tile_x << 6);
                for (uint32_t ly = y_local_start; ly < 8u; ++ly) {
                    const uint32_t ty = ty_base + ly;
                    const uint32_t y = th - 1u - ty;
                    const uint32_t my = kMortonY[ly];
                    const uint32_t *src_row = pixels + (size_t)y * width + x_base;
                    if (x_end == 8u) {
                        for (uint32_t lx = 0; lx < 8u; ++lx) {
                            const uint32_t argb = src_row[lx];
                            tile_dst[my | kMortonX[lx]] = (argb << 8) | (argb >> 24);
                        }
                    } else {
                        for (uint32_t lx = 0; lx < x_end; ++lx) {
                            const uint32_t argb = src_row[lx];
                            tile_dst[my | kMortonX[lx]] = (argb << 8) | (argb >> 24);
                        }
                    }
                }
            }
        }
        C3D_TexFlush(&entry.tex);
        entry.width = src_w;
        entry.height = src_h;
        entry.version = version;
        entry.subtex.width = (u16)src_w;
        entry.subtex.height = (u16)src_h;
        entry.subtex.left = 0.0f;
        entry.subtex.right = (float)src_w / (float)tw;
        entry.subtex.top = 1.0f;
        entry.subtex.bottom = 1.0f - (float)src_h / (float)th;
    }

    C2D_Image image;
    image.tex = &entry.tex;
    image.subtex = &entry.subtex;
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, swf_color_to_c2d(rect->color), 1.0f);
    if (rect->is_polygon) {
        const float dx = rect->points[2] - rect->points[0];
        const float dy = rect->points[3] - rect->points[1];
        const float ex = rect->points[4] - rect->points[0];
        const float ey = rect->points[5] - rect->points[1];
        const float image_width = sqrtf(dx * dx + dy * dy);
        const float image_height = sqrtf(ex * ex + ey * ey);
        const float center_x = (rect->points[0] + rect->points[2] + rect->points[4] + rect->points[6]) * 0.25f;
        const float center_y = (rect->points[1] + rect->points[3] + rect->points[5] + rect->points[7]) * 0.25f;
        const C2D_DrawParams params = {
            {center_x, center_y, image_width, image_height},
            {image_width * 0.5f, image_height * 0.5f},
            0.5f, atan2f(dy, dx)
        };
        C2D_DrawImage(image, &params, &tint);
    } else {
        const bool has_float_bounds =
            rect->points[2] > rect->points[0] && rect->points[5] > rect->points[1];
        const float rx = has_float_bounds ? rect->points[0] : (float)rect->x;
        const float ry = has_float_bounds ? rect->points[1] : (float)rect->y;
        const float rw = has_float_bounds
            ? (rect->points[2] - rect->points[0]) : (float)rect->width;
        const float rh = has_float_bounds
            ? (rect->points[5] - rect->points[1]) : (float)rect->height;
        C2D_DrawImageAt(image, rx, ry, 0.5f, &tint,
            rw / (float)src_w, rh / (float)src_h);
    }
}

void f3d_platform_draw_text(const F3DTextDraw *text)
{
    if (!g_graphics_ready || !text || !text->text || (text->color & 0xFF) == 0) return;
    ++g_diag_texts;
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
    if (g_text_buffer) {
        std::string value(text->text);
        if (!(text->flags & 2)) {
            for (char &character : value) {
                if (character == '\r' || character == '\n') character = ' ';
            }
        }

        C2D_Font font = font_for_face(text->font_face, text->font_height);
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
        auto *font_info = parsed_ok ? C2D_FontGetInfo(font) : NULL;
        if (parsed_ok && font_info) {
            const float available_width = (float)std::max<int32_t>(1, text->width - 2);
            const float available_height = (float)std::max<int32_t>(1, text->height - 2);
            const float ref_px = font_info->lineFeed > 0
                ? std::max(8.0f, (float)font_info->lineFeed / 1.15f)
                : 30.0f;
            float scale_x = std::max(0.1f, text->font_height / ref_px);
            float scale_y = scale_x;
            const auto original_line_feed = font_info->lineFeed;
            float unit_width = 0.0f;
            float unit_height = 0.0f;
            C2D_TextGetDimensions(&parsed, 1.0f, 1.0f, &unit_width, &unit_height);
            if (!(text->flags & 4) && text->leading >= 0.0f) {
                const float leading_room =
                    text->leading * (float)std::max<u32>(1, parsed.lines);
                scale_x = f3d_fit_text_scale(
                    scale_x, kMinReadableTextPixels, g_fit_view_scale, ref_px,
                    unit_width, unit_height, available_width,
                    std::max(1.0f, available_height - leading_room));
                scale_y = scale_x;
            }
            const bool can_edit_line_feed = (font != g_system_font);
            if (can_edit_line_feed && text->leading != 0.0f) {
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

            const bool needs_clip =
                text->scroll_v > 1 ||
                measured_width > available_width + 0.5f ||
                measured_height > available_height + 0.5f;
            const bool previous_clip_enabled = g_clip_enabled;
            const int32_t previous_clip_x = g_clip_x;
            const int32_t previous_clip_y = g_clip_y;
            const int32_t previous_clip_w = g_clip_w;
            const int32_t previous_clip_h = g_clip_h;
            if (needs_clip) {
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
            }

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
                const float draw_x = floorf(x + x_offset + 0.5f);
                const float draw_y = floorf(y + 0.5f);
                if (text->flags & 4) {
                    C2D_DrawText(&parsed, draw_flags, draw_x, draw_y, 0.5f,
                                 scale_x, scale_y, color, wrap_width);
                } else {
                    C2D_DrawText(&parsed, draw_flags, draw_x, draw_y, 0.5f,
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
            if (needs_clip) {
                f3d_platform_set_clip_rect(
                    previous_clip_enabled, previous_clip_x, previous_clip_y,
                    previous_clip_w, previous_clip_h);
            }
            if (can_edit_line_feed) {
                font_info->lineFeed = original_line_feed;
            }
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
        const uint64_t now = osGetTime();
        g_frame_duration_ms = (uint32_t)std::min<uint64_t>(
            now - g_last_frame_start_ms, UINT32_MAX);
        if (!g_fps_window_start_ms) g_fps_window_start_ms = now;
        ++g_fps_frame_count;
        if (now - g_fps_window_start_ms >= 1000) {
            g_current_fps = (uint32_t)(
                (uint64_t)g_fps_frame_count * 1000 /
                (now - g_fps_window_start_ms));
            g_fps_frame_count = 0;
            g_fps_window_start_ms = now;
        }
        if (g_zoom_pass_rendered) {
            f3d_platform_set_clip_rect(false, 0, 0, 0, 0);
            draw_zoom_overlay();
            draw_pointer_cursor();
            g_hud_dirty_frames = 2;
        } else {
            draw_pointer_cursor();
            draw_hud_screen();
        }
        C3D_FrameEnd(0);
        g_zoom_pass_rendered = false;
    }
}

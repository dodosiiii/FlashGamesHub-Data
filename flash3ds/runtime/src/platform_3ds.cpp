#include "runtime_internal.hpp"

#include <3ds.h>
#include <citro2d.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <map>
#include <vector>

namespace {
const int kAudioChannelCount = 24;
const size_t kMaxSoundDataBytes = 8 * 1024 * 1024;

struct AudioVoice {
    ndspWaveBuf wave;
    void *pcm;
    uint16_t sound_id;
    uint8_t volume;
    uint32_t instance_id;
};

C3D_RenderTarget *g_target = NULL;
F3DConfig g_config = {};
bool g_graphics_ready = false;
bool g_romfs_ready = false;
bool g_audio_ready = false;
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
bool g_touch_was_down = false;
struct BitmapSheetEntry {
    C2D_SpriteSheet sheet;
    size_t bytes;
    uint64_t last_used;
};
std::map<uint16_t, BitmapSheetEntry> g_bitmap_sheets;
size_t g_bitmap_cache_bytes = 0;
uint64_t g_bitmap_clock = 0;
const size_t kBitmapCacheLimit = 6 * 1024 * 1024;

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
    gfxInitDefault();
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        gfxExit();
        return -1;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        C3D_Fini();
        gfxExit();
        return -1;
    }
    C2D_Prepare();
    g_target = C2D_CreateScreenTarget(
        config->use_bottom_screen ? GFX_BOTTOM : GFX_TOP, GFX_LEFT);
    if (!g_target) {
        C2D_Fini();
        C3D_Fini();
        gfxExit();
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
    g_pointer_x = g_stage_width / 2;
    g_pointer_y = g_stage_height / 2;
    return 0;
}

void f3d_platform_set_stage_size(int width, int height)
{
    g_stage_width = width;
    g_stage_height = height;
    g_pointer_x = width / 2;
    g_pointer_y = height / 2;
}

void f3d_platform_shutdown(void)
{
    for (std::map<uint16_t, BitmapSheetEntry>::iterator it = g_bitmap_sheets.begin();
         it != g_bitmap_sheets.end(); ++it) {
        C2D_SpriteSheetFree(it->second.sheet);
    }
    g_bitmap_sheets.clear();
    g_bitmap_cache_bytes = 0;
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
        C2D_Fini();
        C3D_Fini();
        gfxExit();
        g_target = NULL;
        g_graphics_ready = false;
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
    if (milliseconds < 8) {
        milliseconds = 8;
    }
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
            int touch_width = g_config.use_bottom_screen ? 320 : 320;
            g_pointer_x = touch.px * g_stage_width / touch_width;
            g_pointer_y = touch.py * g_stage_height / 240;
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
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TargetClear(g_target, swf_color_to_c2d(background_color));
    C2D_SceneBegin(g_target);
    float target_width = g_config.use_bottom_screen ? 320.0f : 400.0f;
    C2D_ViewReset();
    C2D_ViewScale(
        target_width / (float)g_stage_width,
        240.0f / (float)g_stage_height);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, (u32)target_width, 240);
}

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height)
{
    if (!g_graphics_ready) return;
    const int32_t screen_width = g_config.use_bottom_screen ? 320 : 400;
    if (!enabled) {
        C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, (u32)screen_width, 240);
        return;
    }
    int32_t left = (int32_t)floor((double)x * screen_width / g_stage_width);
    int32_t top = (int32_t)floor((double)y * 240.0 / g_stage_height);
    int32_t right = (int32_t)ceil((double)(x + width) * screen_width / g_stage_width);
    int32_t bottom = (int32_t)ceil((double)(y + height) * 240.0 / g_stage_height);
    left = std::max<int32_t>(0, std::min<int32_t>(screen_width, left));
    right = std::max<int32_t>(left, std::min<int32_t>(screen_width, right));
    top = std::max<int32_t>(0, std::min<int32_t>(240, top));
    bottom = std::max<int32_t>(top, std::min<int32_t>(240, bottom));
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
            rect->points[4], rect->points[5], color, 0.5f);
        C2D_DrawTriangle(rect->points[0], rect->points[1], color,
            rect->points[4], rect->points[5], color,
            rect->points[6], rect->points[7], color, 0.5f);
    } else {
        C2D_DrawRectSolid((float)rect->x, (float)rect->y, 0.5f,
            (float)rect->width, (float)rect->height, color);
    }
}

void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t bitmap_format,
                              const F3DRect *rect, const char *asset_directory,
                              uint16_t asset_file_id)
{
    (void)bitmap_format;
    if (!g_graphics_ready || !rect || (rect->color & 0xFF) == 0) return;
    C2D_SpriteSheet sheet = NULL;
    bool temporary = false;
    std::map<uint16_t, BitmapSheetEntry>::iterator it = g_bitmap_sheets.find(bitmap_id);
    if (it == g_bitmap_sheets.end()) {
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
        sheet = C2D_SpriteSheetLoad(path);
        if (!sheet) return;
        C2D_Image loaded = C2D_SpriteSheetGetImage(sheet, 0);
        if (!loaded.tex || !loaded.subtex) {
            C2D_SpriteSheetFree(sheet);
            return;
        }
        const size_t bytes = loaded.tex->size;
        if (bytes > kBitmapCacheLimit) {
            temporary = true;
        } else {
            while (!g_bitmap_sheets.empty() && g_bitmap_cache_bytes + bytes > kBitmapCacheLimit) {
                std::map<uint16_t, BitmapSheetEntry>::iterator oldest = g_bitmap_sheets.begin();
                for (std::map<uint16_t, BitmapSheetEntry>::iterator candidate = g_bitmap_sheets.begin();
                     candidate != g_bitmap_sheets.end(); ++candidate) {
                    if (candidate->second.last_used < oldest->second.last_used) oldest = candidate;
                }
                g_bitmap_cache_bytes -= oldest->second.bytes;
                C2D_SpriteSheetFree(oldest->second.sheet);
                g_bitmap_sheets.erase(oldest);
            }
            BitmapSheetEntry entry = {sheet, bytes, ++g_bitmap_clock};
            g_bitmap_cache_bytes += bytes;
            g_bitmap_sheets[bitmap_id] = entry;
        }
    } else {
        sheet = it->second.sheet;
        it->second.last_used = ++g_bitmap_clock;
    }
    C2D_Image image = C2D_SpriteSheetGetImage(sheet, 0);
    if (!image.tex || !image.subtex || image.subtex->width <= 0 || image.subtex->height <= 0) {
        if (temporary) C2D_SpriteSheetFree(sheet);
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
    if (temporary) C2D_SpriteSheetFree(sheet);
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
    const float scale_y = std::max(0.8f, text->font_height / 8.0f);
    const float scale_x = std::max(0.8f, text->font_height * 0.55f / 6.0f);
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
}

void f3d_platform_end_frame(void)
{
    if (g_graphics_ready) {
        draw_keymap_overlay();
        C3D_FrameEnd(0);
    }
}

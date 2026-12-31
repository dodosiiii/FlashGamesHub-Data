#include "runtime_internal.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace {
uint32_t g_time = 100;
int g_init_calls = 0;
int g_frame_calls = 0;
int g_click_calls = 0;
int g_draw_calls = 0;
std::vector<uint8_t> g_drawn_bitmap_ids(1u << 16);
int g_clip_apply_calls = 0;
bool g_clip_was_enabled = false;
int32_t g_clip_x = 0, g_clip_y = 0, g_clip_w = 0, g_clip_h = 0;
int g_polygon_draw_calls = 0;
int g_text_draw_calls = 0;
std::string g_last_text;
std::string g_last_text_font;
float g_last_text_leading = 0.0f;
std::vector<std::string> g_drawn_texts;
int g_shutdown_calls = 0;
int g_test_poll_count = 0;
int g_sound_calls = 0;
bool g_headless_playback = false;
bool g_headless_click_seen = false;
uint8_t g_headless_key_code = 0;
int g_headless_poll_count = 0;
int g_headless_poll_limit = 1;
bool g_test_text_input_playback = false;
bool g_test_swf10_preloader_playback = false;
int g_test_text_input_poll_count = 0;
int g_test_text_input_calls = 0;
int g_test_text_input_pointer_x = 12;
int g_test_text_input_pointer_y = 15;
const char *g_test_text_input_value = "";
std::vector<std::pair<int, int>> g_name_draw_positions;
uint16_t g_last_sound_id = 0;
uint16_t g_last_sound_loops = 0;
uint8_t g_last_sound_flags = 0;
uint8_t g_last_sound_volume = 0;
uint32_t g_last_sound_instance = 0;
int g_stop_calls = 0;
int g_stop_all_calls = 0;
uint16_t g_last_stopped_sound = 0;
int g_stop_instance_calls = 0;
uint32_t g_last_stopped_instance = 0;
int g_master_volume_calls = 0;
uint8_t g_last_master_volume = 0;
int g_clip_volume_calls = 0;
uint32_t g_last_volume_instance_id = 0;
uint8_t g_last_clip_volume = 0;
uint32_t g_last_background = 0;
F3DConfig g_platform_config = {};
int g_platform_stage_width = 0;
int g_platform_stage_height = 0;
F3DRect g_last_rect = {};
F3DTextDraw g_last_text_draw = {};
uint8_t g_test_key_down[256] = {};
uint8_t g_test_key_pressed[256] = {};
uint8_t g_test_key_released[256] = {};
std::string g_test_romfs_root;
std::string g_test_save_namespace;

void on_init()
{
    ++g_init_calls;
}

void on_frame()
{
    ++g_frame_calls;
}

void on_click(int x, int y)
{
    if (x == 12 && y == 15) {
        ++g_click_calls;
    }
}

void on_headless_playback_click(int x, int y)
{
    g_headless_click_seen =
        x == 12 && y == 15 && f3d_button_pressed(F3D_BUTTON_A) &&
        f3d_pointer_down() && f3d_pointer_x() == x && f3d_pointer_y() == y;
}

bool write_u16(FILE *file, uint16_t value)
{
    uint8_t bytes[] = {(uint8_t)value, (uint8_t)(value >> 8)};
    return fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
}

bool write_u32(FILE *file, uint32_t value)
{
    uint8_t bytes[] = {
        (uint8_t)value,
        (uint8_t)(value >> 8),
        (uint8_t)(value >> 16),
        (uint8_t)(value >> 24),
    };
    return fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
}

bool write_timeline(const char *path, uint16_t version, uint32_t background_color)
{
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    const uint8_t magic[] = {'F', '3', 'D', 'T'};
    bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
              write_u16(file, version) &&
              write_u16(file, 640) &&
              write_u16(file, 480) &&
              write_u16(file, 30) &&
              write_u16(file, 1) &&
              write_u32(file, 1);
    if (ok && version >= 2) {
        ok = write_u32(file, background_color);
    }
    if (ok && version == 3) {
        ok = write_u16(file, 1) && write_u16(file, 7);
    }
    if (ok && version >= 4) {
        ok = write_u16(file, 0);
    }
    ok = ok &&
         write_u16(file, 1) &&
         write_u16(file, 3) &&
         write_u32(file, 12) &&
         write_u32(file, 15) &&
         write_u32(file, 20) &&
         write_u32(file, 30) &&
         write_u32(file, 0x112233FF);
    if (fclose(file) != 0) ok = false;
    return ok;
}

bool write_action_timeline(
    const char *path,
    bool execute_goto = true,
    bool gate_value = true,
    uint8_t test_script = 0)
{
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    const uint8_t magic[] = {'F', '3', 'D', 'T'};
    const uint8_t gate_script[] = {
        0x96, 3, 0, 0, 'x', 0,
        0x96, 9, 0, 6, 0, 0, (uint8_t)(gate_value ? 0xF8 : 0xF4),
        0x3F, 0, 0, 0, 0,
        0x96, 5, 0, 0, '1', '.', '5', 0,
        0x49,
        0x87, 1, 0, 1,
        0x17,
        0x96, 2, 0, 4, 1,
        0x1D,
        0x96, 3, 0, 0, 'x', 0, 0x1C,
        0x96, 2, 0, 5, 1, 0x49,
        0x9D, 2, 0, 6, 0,
        0x07,
        0x99, 2, 0, 5, 0,
        0x81, 2, 0, 1, 0,
        0,
    };
    const uint8_t read_variable_script[] = {
        0x96, 3, 0, 0, 'x', 0,
        0x1C,
        0x96, 2, 0, 5, 1, 0x49,
        0x9D, 2, 0, 6, 0,
        0x07,
        0x99, 2, 0, 5, 0,
        0x81, 2, 0, 1, 0,
        0,
    };
    const uint8_t member_script[] = {
        0x96, 5, 0, 0, 'o', 'b', 'j', 0,
        0x96, 7, 0, 0, 's', 'c', 'o', 'r', 'e', 0,
        0x96, 5, 0, 7, 42, 0, 0, 0,
        0x96, 5, 0, 7, 1, 0, 0, 0,
        0x43, 0x1D,
        0x96, 5, 0, 0, 'o', 'b', 'j', 0, 0x1C,
        0x96, 7, 0, 0, 's', 'c', 'o', 'r', 'e', 0,
        0x96, 5, 0, 7, 43, 0, 0, 0, 0x4F,
        0x96, 5, 0, 0, 'o', 'b', 'j', 0, 0x1C,
        0x96, 7, 0, 0, 's', 'c', 'o', 'r', 'e', 0, 0x4E,
        0x96, 5, 0, 7, 43, 0, 0, 0, 0x49,
        0x9D, 2, 0, 6, 0,
        0x07,
        0x99, 2, 0, 5, 0,
        0x81, 2, 0, 1, 0,
        0,
    };
    const uint8_t array_script[] = {
        0x96, 7, 0, 0, 'a', 'r', 'r', 'a', 'y', 0,
        0x96, 3, 0, 0, 'a', 0,
        0x96, 3, 0, 0, 'b', 0,
        0x96, 5, 0, 7, 2, 0, 0, 0,
        0x42, 0x1D,
        0x96, 7, 0, 0, 'a', 'r', 'r', 'a', 'y', 0, 0x1C,
        0x96, 3, 0, 0, '0', 0, 0x4E,
        0x96, 3, 0, 0, 'b', 0, 0x49,
        0x9D, 2, 0, 6, 0,
        0x07,
        0x99, 2, 0, 5, 0,
        0x81, 2, 0, 1, 0,
        0,
    };
    const uint8_t timeline_var_script[] = {
        0x96, 3, 0, 0, 'x', 0,
        0x96, 5, 0, 7, 1, 0, 0, 0,
        0x3C,
        0x96, 3, 0, 0, 'x', 0, 0x1C,
        0x96, 5, 0, 7, 1, 0, 0, 0, 0x49,
        0x9D, 2, 0, 6, 0,
        0x07,
        0x99, 2, 0, 5, 0,
        0x81, 2, 0, 1, 0,
        0,
    };
    const uint8_t sound_mixer_script[] = {
        0x96, 5, 0, 0, '1', '5', '0', 0,
        0x96, 5, 0, 7, 1, 0, 0, 0,
        0x96, 12, 0, 0, 'S', 'o', 'u', 'n', 'd', 'M', 'i', 'x', 'e', 'r', 0,
        0x1C,
        0x96, 11, 0, 0, 's', 'e', 't', 'V', 'o', 'l', 'u', 'm', 'e', 0,
        0x52, 0x17,
        0x96, 5, 0, 7, 0, 0, 0, 0,
        0x96, 12, 0, 0, 'S', 'o', 'u', 'n', 'd', 'M', 'i', 'x', 'e', 'r', 0,
        0x1C,
        0x96, 9, 0, 0, 's', 't', 'o', 'p', 'A', 'l', 'l', 0,
        0x52, 0x17,
        0,
    };
    const uint8_t stop[] = {0x07, 0};
    bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
              write_u16(file, 4) &&
              write_u16(file, 640) &&
              write_u16(file, 480) &&
              write_u16(file, 30) &&
              write_u16(file, 1) &&
              write_u32(file, 2);
    for (uint16_t frame = 0; ok && frame < 2; ++frame) {
        const uint8_t *script = stop;
        size_t script_size = sizeof(stop);
        if (frame == 0) {
            switch (test_script) {
            case 1:
                script = read_variable_script;
                script_size = sizeof(read_variable_script);
                break;
            case 2:
                script = member_script;
                script_size = sizeof(member_script);
                break;
            case 3:
                script = array_script;
                script_size = sizeof(array_script);
                break;
            case 4:
                script = timeline_var_script;
                script_size = sizeof(timeline_var_script);
                break;
            case 5:
                script = sound_mixer_script;
                script_size = sizeof(sound_mixer_script);
                break;
            default:
                script = gate_script;
                script_size = sizeof(gate_script);
                break;
            }
        }
        const uint8_t executable = frame == 0 && !execute_goto ? 0 : 1;
        ok = write_u32(file, frame == 0 ? 0x111111FF : 0x222222FF) &&
             write_u16(file, 0) &&
             write_u16(file, 1) &&
             fwrite(&executable, 1, sizeof(executable), file) == sizeof(executable) &&
             write_u32(file, (uint32_t)script_size) &&
             fwrite(script, 1, script_size, file) == script_size &&
             write_u16(file, 0);
    }
    if (fclose(file) != 0) ok = false;
    return ok;
}

bool write_garbage_collection_timeline(const char *path)
{
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    const uint8_t magic[] = {'F', '3', 'D', 'T'};
    std::vector<uint8_t> script;
    script.reserve(13000 * 10 + 1);
    for (size_t i = 0; i < 13000; ++i) {
        const uint8_t create_and_discard[] = {
            0x96, 5, 0, 7, 0, 0, 0, 0, 0x42, 0x17
        };
        script.insert(script.end(), create_and_discard,
                      create_and_discard + sizeof(create_and_discard));
    }
    script.push_back(0);
    bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
              write_u16(file, 4) &&
              write_u16(file, 640) &&
              write_u16(file, 480) &&
              write_u16(file, 30) &&
              write_u16(file, 1) &&
              write_u32(file, 2);
    for (int frame = 0; ok && frame < 2; ++frame) {
        const uint8_t executable = 1;
        ok = write_u32(file, 0x111111FF) &&
             write_u16(file, 0) &&
             write_u16(file, 1) &&
             fwrite(&executable, 1, sizeof(executable), file) == sizeof(executable) &&
             write_u32(file, (uint32_t)script.size()) &&
             fwrite(script.data(), 1, script.size(), file) == script.size() &&
             write_u16(file, 0);
    }
    if (fclose(file) != 0) ok = false;
    return ok;
}
}

FILE *f3d_platform_open(const char *path, const char *mode)
{
    if (path && strncmp(path, "romfs:/", 7) == 0 && !g_test_romfs_root.empty()) {
        std::string resolved = g_test_romfs_root + "\\" + (path + 7);
        std::replace(resolved.begin(), resolved.end(), '/', '\\');
        return fopen(resolved.c_str(), mode);
    }
    return fopen(path, mode);
}

void f3d_platform_debug_log(const char *, const char *) {}

int f3d_platform_save_path(
    const F3DConfig *, const char *key, char *out, size_t capacity)
{
    const std::string name = g_test_save_namespace.empty()
        ? key : g_test_save_namespace + "-" + key;
    int written = snprintf(out, capacity, "%s.sav", name.c_str());
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

int f3d_platform_replace_file(const char *source, const char *destination)
{
    if (!source || !destination) return -1;
    remove(destination);
    return rename(source, destination) == 0 ? 0 : -1;
}

int f3d_platform_user_ini_path(
    const F3DConfig *config, char *out, size_t capacity)
{
    if (!config || !out || capacity == 0) return -1;
    int written = snprintf(out, capacity, "user-%s.ini", config->game_id);
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

void f3d_platform_learn_key(uint8_t)
{
}

int f3d_platform_init(const F3DConfig *config)
{
    g_platform_config = *config;
    g_test_poll_count = 0;
    return 0;
}

void f3d_platform_set_stage_size(int width, int height)
{
    g_platform_stage_width = width;
    g_platform_stage_height = height;
}

void f3d_platform_shutdown(void)
{
    ++g_shutdown_calls;
}

uint32_t f3d_platform_milliseconds(void)
{
    return g_time;
}

void f3d_platform_sleep(uint32_t)
{
}

bool f3d_platform_is_paused(void)
{
    return false;
}

void f3d_platform_set_runtime_timings(
    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)
{
}

void f3d_platform_poll(F3DPlatformInput *input)
{
    memset(input, 0, sizeof(*input));
    g_time += 35;
    if (g_headless_playback) {
        input->quit = ++g_headless_poll_count > g_headless_poll_limit;
        if (g_headless_poll_count == 1) {
            input->pointer_pressed = true;
            input->pointer_down = true;
            input->pointer_x = 12;
            input->pointer_y = 15;
            input->buttons[F3D_BUTTON_A] = true;
            input->key_down[g_headless_key_code] = 1;
            input->key_pressed[g_headless_key_code] = 1;
        }
        return;
    }
    if (g_test_text_input_playback) {
        const int poll_count = ++g_test_text_input_poll_count;
        if (g_test_swf10_preloader_playback) {
            input->quit = poll_count > 2;
            if (poll_count == 2) {
                const uint8_t advance_key = g_platform_config.key_codes[F3D_KEYMAP_A];
                input->key_down[advance_key] = 1;
                input->key_pressed[advance_key] = 1;
            }
            return;
        }
        input->quit = poll_count > 1;
        if (poll_count == 1) {
            input->pointer_pressed = true;
            input->pointer_x = g_test_text_input_pointer_x;
            input->pointer_y = g_test_text_input_pointer_y;
        }
        return;
    }
    input->quit = ++g_test_poll_count > 1;
    input->pointer_pressed = true;
    input->pointer_down = true;
    input->pointer_x = 12;
    input->pointer_y = 15;
    input->buttons[F3D_BUTTON_A] = true;
    memcpy(input->key_down, g_test_key_down, sizeof(g_test_key_down));
    memcpy(input->key_pressed, g_test_key_pressed, sizeof(g_test_key_pressed));
    memcpy(input->key_released, g_test_key_released, sizeof(g_test_key_released));
}

int f3d_platform_text_input(const char *, char *output, size_t capacity, bool, bool)
{
    if (g_test_text_input_playback) {
        ++g_test_text_input_calls;
        const size_t length = strlen(g_test_text_input_value);
        if (!output || capacity <= length) return -1;
        memcpy(output, g_test_text_input_value, length + 1);
        return 1;
    }
    return 0;
}

void f3d_platform_set_hand_cursor(bool)
{
}

void f3d_platform_set_mouse_visible(bool)
{
}

void f3d_platform_begin_frame(uint32_t background_color)
{
    g_last_background = background_color;
}

bool f3d_platform_begin_zoom_pass(uint32_t)
{
    return false;
}

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height)
{
    ++g_clip_apply_calls;
    if (enabled) {
        g_clip_was_enabled = true;
        g_clip_x = x; g_clip_y = y; g_clip_w = width; g_clip_h = height;
    }
}

int f3d_platform_play_sound(uint16_t sound_id, uint16_t loops, uint8_t flags,
                            uint8_t volume, uint32_t instance_id, const char *,
                            uint16_t)
{
    ++g_sound_calls;
    g_last_sound_id = sound_id;
    g_last_sound_loops = loops;
    g_last_sound_flags = flags;
    g_last_sound_volume = volume;
    g_last_sound_instance = instance_id;
    return 0;
}

void f3d_platform_stop_sound_instance(uint32_t instance_id)
{
    ++g_stop_instance_calls;
    g_last_stopped_instance = instance_id;
}

void f3d_platform_set_master_volume(uint8_t volume)
{
    ++g_master_volume_calls;
    g_last_master_volume = volume;
}

void f3d_platform_set_sound_volume(uint32_t instance_id, uint8_t volume)
{
    ++g_clip_volume_calls;
    g_last_volume_instance_id = instance_id;
    g_last_clip_volume = volume;
}

void f3d_platform_stop_sound(uint16_t sound_id)
{
    ++g_stop_calls;
    g_last_stopped_sound = sound_id;
}

void f3d_platform_draw_rect(const F3DRect *rect)
{
    ++g_draw_calls;
    if (rect && rect->is_polygon) ++g_polygon_draw_calls;
    g_last_rect = *rect;
}

void f3d_platform_stop_sounds(void)
{
    ++g_stop_all_calls;
}

void f3d_platform_preload_bitmap(uint16_t, const char *, uint16_t)
{
}

void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t, const F3DRect *rect, const char *,
                              uint16_t)
{
    ++g_draw_calls;
    g_drawn_bitmap_ids[bitmap_id] = 1;
    g_last_rect = *rect;
}

void f3d_platform_draw_text(const F3DTextDraw *text)
{
    ++g_text_draw_calls;
    if (text && text->text) {
        if (strcmp(text->text, "PlayerOne") == 0) {
            if (g_name_draw_positions.size() < 1024) {
                g_name_draw_positions.emplace_back(text->x, text->y);
            }
        }
        g_last_text_draw = *text;
        g_last_text = text->text;
        g_last_text_font = text->font_face ? text->font_face : "";
        g_last_text_leading = text->leading;
        if (g_drawn_texts.size() < 1024) {
            g_drawn_texts.push_back(text->text);
        }
    }
}

void f3d_platform_set_blend_mode(uint8_t mode)
{
    (void)mode;
}

bool f3d_platform_supports_stencil(void)
{
    return false;
}

void f3d_platform_stencil_begin_mask(void) {}
void f3d_platform_stencil_apply_mask(void) {}
void f3d_platform_stencil_end_mask(void) {}
void f3d_platform_stencil_close_mask(void) {}

void f3d_platform_draw_argb_bitmap(uintptr_t, uint32_t, uint32_t, uint32_t,
                                   const uint32_t *, const F3DRect *rect)
{
    ++g_draw_calls;
    if (rect) g_last_rect = *rect;
}

void f3d_platform_end_frame(void)
{
}

int run_headless_game_playback(const char *games_root)
{
    struct GameProfile {
        const char *name;
        F3DCursorMode cursor_mode;
        uint8_t action_key;
    };
    const GameProfile profiles[] = {
        {"age-of-war", F3D_CURSOR_DPAD, 32},
        {"1", F3D_CURSOR_TOUCH, 13},
        {"5-1", F3D_CURSOR_TOUCH, 13},
        {"5-2", F3D_CURSOR_TOUCH, 13},
        {"duck-life", F3D_CURSOR_DPAD, 32},
        {"10", F3D_CURSOR_DPAD, 13},
    };
    std::ofstream compat_summary("compat-summary.tsv", std::ios::trunc);
    if (!compat_summary) {
        fprintf(stderr, "Could not create compat-summary.tsv.\n");
        return 64;
    }
    compat_summary << "game\tcount\tapi\n";

    for (const GameProfile &profile : profiles) {
        std::fill(g_drawn_bitmap_ids.begin(), g_drawn_bitmap_ids.end(), uint8_t{0});
        char ini_path[1024];
        char movie_path[1024];
        int ini_length = snprintf(ini_path, sizeof(ini_path),
                                  "%s\\%s\\romfs\\game.ini",
                                  games_root, profile.name);
        int movie_length = snprintf(movie_path, sizeof(movie_path),
                                    "%s\\%s\\romfs\\timeline.bin",
                                    games_root, profile.name);
        if (ini_length <= 0 || (size_t)ini_length >= sizeof(ini_path) ||
            movie_length <= 0 || (size_t)movie_length >= sizeof(movie_path)) {
            fprintf(stderr, "Headless input playback path is too long.\n");
            return 60;
        }

        F3DConfig config = {};
        FILE *probe_ini = fopen(ini_path, "rb");
        if (!probe_ini) {
            fprintf(stderr, "Skipping missing headless input profile: %s\n", profile.name);
            continue;
        }
        fclose(probe_ini);
        if (f3d_load_ini(ini_path, &config) != 0 ||
            config.cursor_mode != profile.cursor_mode ||
            config.key_codes[F3D_KEYMAP_A] != profile.action_key) {
            fprintf(stderr, "Unexpected input profile for %s: %s\n",
                    profile.name, f3d_last_error());
            return 61;
        }
        if (f3d_init(&config) != 0 || f3d_load_movie(movie_path) != 0) {
            fprintf(stderr, "Could not load %s for headless input playback: %s\n",
                    profile.name, f3d_last_error());
            return 62;
        }

        g_headless_key_code = profile.action_key;
        g_headless_click_seen = false;
        g_headless_poll_count = 0;
        g_headless_poll_limit = 1;
        g_headless_playback = true;
        const F3DGameHooks hooks = {nullptr, nullptr, on_headless_playback_click};
        f3d_set_hooks(&hooks);
        int run_status = f3d_run();
        g_headless_playback = false;
        if (run_status != 0 || !g_headless_click_seen) {
            fprintf(stderr, "Expected A action/pointer tap was not delivered for %s: %s\n",
                    profile.name, f3d_last_error());
            return 63;
        }
        if (strcmp(profile.name, "10") == 0 &&
            !g_drawn_bitmap_ids[289]) {
            fprintf(stderr, "SWF10 startup did not draw the SMASH logo bitmap.\n");
            return 70;
        }

        const std::string report = f3d_compat_report();
        bool wrote_gap = false;
        size_t start = 0;
        while (start < report.size()) {
            const size_t end = report.find('\n', start);
            const size_t row_end = end == std::string::npos ? report.size() : end;
            const size_t separator = report.find('\t', start);
            if (separator == std::string::npos || separator >= row_end) {
                fprintf(stderr, "Malformed compatibility report for %s.\n", profile.name);
                return 65;
            }
            compat_summary << profile.name << '\t'
                           << report.substr(start, separator - start) << '\t'
                           << report.substr(separator + 1, row_end - separator - 1) << '\n';
            wrote_gap = true;
            start = end == std::string::npos ? report.size() : end + 1;
        }
        if (!wrote_gap) {
            compat_summary << profile.name << "\t0\t(no unsupported API calls)\n";
        }
        if (!compat_summary) {
            fprintf(stderr, "Could not write compat-summary.tsv.\n");
            return 66;
        }
    }

    compat_summary.close();
    if (!compat_summary) {
        fprintf(stderr, "Could not finish compat-summary.tsv.\n");
        return 67;
    }

    char name_ini_path[1024];
    char name_movie_path[1024];
    const int name_ini_length = snprintf(name_ini_path, sizeof(name_ini_path),
                                         "%s\\10\\romfs\\game.ini", games_root);
    const int name_movie_length = snprintf(name_movie_path, sizeof(name_movie_path),
                                           "%s\\10\\romfs\\timeline.bin", games_root);
    F3DConfig name_config = {};
    if (name_ini_length <= 0 || (size_t)name_ini_length >= sizeof(name_ini_path) ||
        name_movie_length <= 0 || (size_t)name_movie_length >= sizeof(name_movie_path) ||
        f3d_load_ini(name_ini_path, &name_config) != 0) {
        fprintf(stderr, "Could not load SWF10 test profile: %s\n", f3d_last_error());
        return 68;
    }
    if (name_config.cursor_mode != F3D_CURSOR_DPAD ||
        name_config.key_codes[F3D_KEYMAP_DPAD_UP] != 38 ||
        name_config.key_codes[F3D_KEYMAP_DPAD_DOWN] != 40 ||
        name_config.key_codes[F3D_KEYMAP_DPAD_LEFT] != 37 ||
        name_config.key_codes[F3D_KEYMAP_DPAD_RIGHT] != 39 ||
        name_config.key_codes[F3D_KEYMAP_CIRCLE_UP] != 0 ||
        name_config.key_codes[F3D_KEYMAP_CIRCLE_DOWN] != 0 ||
        name_config.key_codes[F3D_KEYMAP_CIRCLE_LEFT] != 0 ||
        name_config.key_codes[F3D_KEYMAP_CIRCLE_RIGHT] != 0) {
        fprintf(stderr, "SWF10 controls must use the D-pad for arrows and pointer.\n");
        return 68;
    }

    g_drawn_texts.clear();
    g_name_draw_positions.clear();
    g_test_save_namespace = "swf10-flow-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    if (f3d_init(&name_config) != 0 || f3d_load_movie(name_movie_path) != 0) {
        fprintf(stderr, "Could not load SWF10 for startup test: %s\n", f3d_last_error());
        g_test_save_namespace.clear();
        return 68;
    }
    g_test_text_input_poll_count = 0;
    g_test_swf10_preloader_playback = true;
    g_test_text_input_playback = true;
    f3d_set_hooks(nullptr);
    const int startup_run_status = f3d_run();
    g_test_text_input_playback = false;
    g_test_swf10_preloader_playback = false;
    const bool title_screen_seen =
        std::find(g_drawn_texts.begin(), g_drawn_texts.end(), "Click here to Start!") !=
        g_drawn_texts.end();
    bool save_cleanup_ok = true;
    for (const char *save_key : {"so-ssfsavedata-0e8a2bba", "compat-report", "last-error"}) {
        std::error_code remove_error;
        std::filesystem::remove(g_test_save_namespace + "-" + save_key + ".sav",
                                remove_error);
        if (remove_error) {
            fprintf(stderr, "Could not remove isolated SWF10 test save %s: %s\n",
                    save_key, remove_error.message().c_str());
            save_cleanup_ok = false;
        }
    }
    g_test_save_namespace.clear();
    if (startup_run_status != 0 || !title_screen_seen || !save_cleanup_ok) {
        fprintf(stderr, "SWF10 preloader check failed: run=%d title=%d cleanup=%d\n",
                startup_run_status, title_screen_seen, save_cleanup_ok);
        return 69;
    }

    if (f3d_init(&name_config) != 0 || f3d_load_movie(name_movie_path) != 0 ||
        f3d_goto_and_hold(4) != 0) {
        fprintf(stderr, "Could not prepare SWF10 name-entry frame: %s\n", f3d_last_error());
        return 70;
    }
    g_drawn_texts.clear();
    g_name_draw_positions.clear();
    g_test_text_input_value = "PlayerOne";
    g_test_text_input_poll_count = 0;
    g_test_text_input_calls = 0;
    g_test_text_input_pointer_x = 330;
    g_test_text_input_pointer_y = 330;
    g_test_text_input_playback = true;
    f3d_set_hooks(nullptr);
    const int name_run_status = f3d_run();
    g_test_text_input_playback = false;
    g_test_text_input_pointer_x = 12;
    g_test_text_input_pointer_y = 15;
    const bool name_shown_in_actual_field = std::find_if(
        g_name_draw_positions.begin(), g_name_draw_positions.end(),
        [](const std::pair<int, int> &position) {
            return position.first >= 295 && position.first <= 310 &&
                   position.second >= 315 && position.second <= 325;
        }) != g_name_draw_positions.end();
    if (name_run_status != 0 || g_test_text_input_calls != 1 ||
        !name_shown_in_actual_field) {
        fprintf(stderr, "SWF10 name entry failed: run=%d calls=%d positions=%zu err=%s\n",
                name_run_status, g_test_text_input_calls, g_name_draw_positions.size(),
                f3d_last_error());
        return 71;
    }

    puts("Headless input playback passed for 6 game profiles, SWF10 preloader, and name entry.");
    puts("Aggregated compatibility report written to compat-summary.tsv.");
    return 0;
}

int run_headless_timeline(const char *ini_path, const char *timeline_path,
                          const char *poll_limit_arg)
{
    char *end = NULL;
    const long poll_limit = strtol(poll_limit_arg, &end, 10);
    if (!end || *end != '\0' || poll_limit < 1 || poll_limit > 10000) {
        fprintf(stderr, "Headless poll limit must be between 1 and 10000.\n");
        return 64;
    }

    F3DConfig config = {};
    if (f3d_load_ini(ini_path, &config) != 0 ||
        f3d_init(&config) != 0 || f3d_load_movie(timeline_path) != 0) {
        fprintf(stderr, "Could not load headless timeline: %s\n", f3d_last_error());
        return 68;
    }

    g_headless_key_code = config.key_codes[F3D_KEYMAP_A];
    g_headless_poll_count = 0;
    g_headless_poll_limit = (int)poll_limit;
    g_headless_click_seen = false;
    g_headless_playback = true;
    f3d_set_hooks(nullptr);
    const int run_status = f3d_run();
    g_headless_playback = false;
    if (run_status != 0) {
        fprintf(stderr, "Headless timeline failed after %d polls: %s\n",
                g_headless_poll_count, f3d_last_error());
        return 69;
    }
    printf("Headless timeline completed %d polls.\n", g_headless_poll_count);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--headless-input") == 0) {
        return run_headless_game_playback(argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "--headless-timeline") == 0) {
        return run_headless_timeline(argv[2], argv[3], argv[4]);
    }
    if (argc != 1) return 64;

    if (f3d_map_touch_coordinate(0, 320, 400, 0.0f, 0.5f, 800) != 0 ||
        f3d_map_touch_coordinate(160, 320, 400, 0.0f, 0.5f, 800) != 400 ||
        f3d_map_touch_coordinate(319, 320, 400, 0.0f, 0.5f, 800) != 797 ||
        f3d_map_touch_coordinate(319, 320, 320, 0.0f, 1.0f, 320) != 319 ||
        f3d_map_touch_coordinate(160, 320, 320, -80.0f, 0.8f, 650) != 300 ||
        f3d_map_touch_coordinate(0, 320, 320, 0.0f, 1.0f, 10) != 0) return 72;

    const float enlarged_scale = f3d_fit_text_scale(
        0.2f, 9.0f, 0.571f, 30.0f, 100.0f, 30.0f, 150.0f, 40.0f);
    if (fabsf(enlarged_scale - (9.0f / (0.571f * 30.0f))) > 0.001f) {
        fprintf(stderr, "Readable text was not enlarged when its field had room.\n");
        return 70;
    }
    const float constrained_scale = f3d_fit_text_scale(
        0.2f, 9.0f, 0.571f, 30.0f, 100.0f, 30.0f, 40.0f, 10.0f);
    if (constrained_scale > 10.0f / 30.0f ||
        constrained_scale > 40.0f / 100.0f) {
        fprintf(stderr, "Readable text exceeded its field bounds.\n");
        return 71;
    }

    if (F3D_CLIP_EVENT_KEY_DOWN != 0x00000002 ||
        F3D_CLIP_EVENT_MOUSE_UP != 0x00000004 ||
        F3D_CLIP_EVENT_MOUSE_DOWN != 0x00000008 ||
        F3D_CLIP_EVENT_MOUSE_MOVE != 0x00000010 ||
        F3D_CLIP_EVENT_DRAG_OVER != 0x00000100 ||
        F3D_CLIP_EVENT_ROLL_OUT != 0x00000200 ||
        F3D_CLIP_EVENT_ROLL_OVER != 0x00000400 ||
        F3D_CLIP_EVENT_RELEASE_OUTSIDE != 0x00000800 ||
        F3D_CLIP_EVENT_RELEASE != 0x00001000 ||
        F3D_CLIP_EVENT_PRESS != 0x00002000 ||
        F3D_CLIP_EVENT_DRAG_OUT != 0x00004000 ||
        F3D_CLIP_EVENT_KEY_PRESS != 0x00020000) return 46;

    FILE *config_file = fopen("test-game.ini", "wb");
    if (!config_file) return 1;
    fputs("[display]\nwidth=320\nheight=200\nfps=25\nscreen=bottom\n"
          "[input]\ncursor=dpad\n[keys]\nA=space\nL=q\nDPAD_LEFT=a\n"
          "ZL=tab\nCSTICK_UP=i\nCSTICK_RIGHT=l\nSELECT=keycode-112\n"
          "[game]\nid=core-test\n", config_file);
    if (fclose(config_file) != 0 ||
        !write_timeline("test-timeline-v1.bin", 1, 0) ||
        !write_timeline("test-timeline-v2.bin", 2, 0x204060FF) ||
        !write_timeline("test-timeline-v3.bin", 3, 0x306090FF)) return 2;

    F3DConfig config = {};
    if (f3d_load_ini("test-game.ini", &config) != 0 ||
        config.screen_width != 320 || config.screen_height != 200 ||
        config.frame_rate != 25 || !config.use_bottom_screen ||
        config.cursor_mode != F3D_CURSOR_DPAD ||
        config.key_codes[F3D_KEYMAP_A] != 32 ||
        config.key_codes[F3D_KEYMAP_L] != 'Q' ||
        config.key_codes[F3D_KEYMAP_DPAD_LEFT] != 'A' ||
        config.key_codes[F3D_KEYMAP_ZL] != 9 ||
        config.key_codes[F3D_KEYMAP_CSTICK_UP] != 'I' ||
        config.key_codes[F3D_KEYMAP_CSTICK_RIGHT] != 'L' ||
        config.key_codes[F3D_KEYMAP_SELECT] != 112 ||
        strcmp(config.game_id, "core-test") != 0) return 3;

    FILE *override_base = fopen("test-user-base.ini", "wb");
    if (!override_base) return 60;
    fputs("[input]\ncursor=touch\n[keys]\nA=space\n"
          "[game]\nid=override-test\n", override_base);
    if (fclose(override_base) != 0) return 61;
    F3DConfig override_config = {};
    char override_path[512];
    if (f3d_load_ini("test-user-base.ini", &override_config) != 0 ||
        f3d_platform_user_ini_path(&override_config, override_path,
                                   sizeof(override_path)) != 0) return 62;
    FILE *override_file = fopen(override_path, "wb");
    if (!override_file) return 63;
    fputs("[input]\ncursor=dpad\n[keys]\nA=z\nDPAD_UP=w\n", override_file);
    if (fclose(override_file) != 0 ||
        f3d_load_ini("test-user-base.ini", &override_config) != 0 ||
        override_config.cursor_mode != F3D_CURSOR_DPAD ||
        override_config.key_codes[F3D_KEYMAP_A] != 'Z' ||
        override_config.key_codes[F3D_KEYMAP_DPAD_UP] != 'W') return 64;
    remove(override_path);
    remove("test-user-base.ini");

    if (f3d_init(&config) != 0 ||
        g_platform_config.screen_width != 320 ||
        f3d_load_movie("test-timeline-v1.bin") != 0 ||
        g_platform_stage_width != 640 ||
        g_platform_stage_height != 480) return 4;

    const F3DGameHooks hooks = {on_init, on_frame, on_click};
    f3d_set_hooks(&hooks);
    const char save_data[] = "save-data";
    char save_path[512];
    if (f3d_platform_save_path(&config, "slot1", save_path, sizeof(save_path)) != 0)
        return 5;
    char backup_path[520];
    snprintf(backup_path, sizeof(backup_path), "%s.bak", save_path);
    remove(save_path);
    remove(backup_path);
    const char updated_save_data[] = "updated-save";
    const char latest_save_data[] = "latest-save";
    if (f3d_save_write("slot1", save_data, sizeof(save_data)) != 0 ||
        f3d_save_write("slot1", updated_save_data, sizeof(updated_save_data)) != 0 ||
        f3d_save_write("slot1", latest_save_data, sizeof(latest_save_data)) != 0)
        return 5;
    FILE *backup_file = fopen(backup_path, "rb");
    char backup_data[sizeof(updated_save_data)] = {};
    if (!backup_file) return 65;
    const size_t backup_size = fread(backup_data, 1, sizeof(backup_data), backup_file);
    const int backup_close_status = fclose(backup_file);
    if (backup_size != sizeof(backup_data) || backup_close_status != 0 ||
        memcmp(backup_data, updated_save_data, sizeof(updated_save_data)) != 0) return 65;
    char loaded[sizeof(latest_save_data)] = {};
    size_t loaded_size = 0;
    if (f3d_save_read("slot1", loaded, sizeof(loaded), &loaded_size) != 0 ||
        loaded_size != sizeof(latest_save_data) ||
        memcmp(loaded, latest_save_data, sizeof(latest_save_data)) != 0) return 6;
    remove(save_path);
    char recovered[sizeof(updated_save_data)] = {};
    if (f3d_save_read("slot1", recovered, sizeof(recovered), &loaded_size) != 0 ||
        loaded_size != sizeof(updated_save_data) ||
        memcmp(recovered, updated_save_data, sizeof(updated_save_data)) != 0) return 73;
    remove(backup_path);
    if (f3d_save_write("../escape", save_data, sizeof(save_data)) == 0) return 7;
    if (f3d_goto_and_play(0) == 0 || f3d_goto_and_play(2) == 0 ||
        f3d_goto_and_play(1) != 0) return 8;
    if (f3d_run() != 0 || g_last_background != 0x000000FF) return 9;

    if (f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v2.bin") != 0) return 10;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x204060FF) return 11;
    if (g_sound_calls != 0) return 12;

    if (f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v3.bin") != 0) return 13;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x306090FF ||
        g_sound_calls != 2 || g_last_sound_id != 7) return 14;
    if (g_init_calls != 3 || g_frame_calls != 3 || g_click_calls != 3 ||
        g_draw_calls != 3 || g_shutdown_calls != 3 ||
        !f3d_button_pressed(F3D_BUTTON_A) ||
        g_last_rect.x != 12 || g_last_rect.y != 15 ||
        g_last_rect.width != 20 || g_last_rect.height != 30 ||
        g_last_rect.color != 0x112233FF) return 15;

    const int frames_before_actions = g_frame_calls;
    if (!write_action_timeline("test-timeline-v4.bin") ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4.bin") != 0) return 16;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x222222FF ||
        g_frame_calls != frames_before_actions || g_shutdown_calls != 4) return 17;

    const int frames_before_reset_check = g_frame_calls;
    if (!write_action_timeline(
            "test-timeline-v4-reset.bin", true, true, 1) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-reset.bin") != 0) return 18;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x111111FF ||
        g_frame_calls != frames_before_reset_check || g_shutdown_calls != 5) return 19;

    const int frames_before_false_gate = g_frame_calls;
    if (!write_action_timeline("test-timeline-v4-false.bin", true, false) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-false.bin") != 0) return 20;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x111111FF ||
        g_frame_calls != frames_before_false_gate || g_shutdown_calls != 6) return 21;

    const int frames_before_skipped_action = g_frame_calls;
    if (!write_action_timeline("test-timeline-v4-skipped.bin", false) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-skipped.bin") != 0) return 22;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x222222FF ||
        g_frame_calls != frames_before_skipped_action + 1 ||
        g_shutdown_calls != 7) return 23;

    const int frames_before_member_test = g_frame_calls;
    if (!write_action_timeline(
            "test-timeline-v4-members.bin", true, true, 2) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-members.bin") != 0) return 24;
    f3d_set_hooks(&hooks);
    int member_result = f3d_run();
    if (member_result != 0) {
        fprintf(stderr, "Member script failed: %s\n", f3d_last_error());
        return 25;
    }
    if (g_last_background != 0x222222FF ||
        g_frame_calls != frames_before_member_test || g_shutdown_calls != 8) {
        fprintf(stderr, "Member result: bg=%08X frames=%d shutdown=%d\n",
                g_last_background, g_frame_calls, g_shutdown_calls);
        return 25;
    }

    const int frames_before_array_test = g_frame_calls;
    if (!write_action_timeline(
            "test-timeline-v4-array.bin", true, true, 3) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-array.bin") != 0) return 26;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x222222FF ||
        g_frame_calls != frames_before_array_test || g_shutdown_calls != 9) return 27;

    const int frames_before_var_test = g_frame_calls;
    if (!write_action_timeline(
            "test-timeline-v4-var.bin", true, true, 4) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-var.bin") != 0) return 28;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_last_background != 0x222222FF ||
        g_frame_calls != frames_before_var_test || g_shutdown_calls != 10) return 29;

    if (!write_action_timeline(
            "test-timeline-v4-sound-mixer.bin", true, true, 5) ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-v4-sound-mixer.bin") != 0) return 30;
    f3d_set_hooks(&hooks);
    if (f3d_run() != 0 || g_master_volume_calls != 2 ||
        g_last_master_volume != 100 || g_stop_all_calls != 1) return 31;

    // Helper to build a 2-frame F3DT v4 test timeline with custom AVM1 bytecode.
    // Frame 1 bg = 0x111111FF (fail), Frame 2 bg = 0x222222FF (pass).
    auto write_bc_timeline = [&](const char *path, const std::vector<uint8_t> &bc,
                                 uint16_t format_version = 4,
                                 uint8_t source_swf_version = 10,
                                 bool add_clip_test = false,
                                 bool add_sound_linkage = false,
                                 bool add_text_input_test = false,
                                 bool add_v14_clip_action_test = false) -> bool {
        FILE *file = fopen(path, "wb");
        if (!file) return false;
        const uint8_t magic[] = {'F', '3', 'D', 'T'};
        const uint8_t stop[] = {0x07, 0};
        const uint8_t exec = 1;
        bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
                  write_u16(file, format_version) && write_u16(file, 640) && write_u16(file, 480) &&
                  write_u16(file, 30) && write_u16(file, 1) && write_u32(file, 2);
        if (ok && format_version >= 15) {
            ok = fwrite(&source_swf_version, 1, 1, file) == 1;
        }
        if (ok && format_version >= 6) {
            ok = write_u16(file, 1) && write_u16(file, 0) && write_u16(file, 0) &&
                 write_u16(file, 0) && write_u32(file, 2) && write_u16(file, 0) &&
                 write_u16(file, 0);
            if (ok && format_version >= 8) ok = write_u16(file, 0);
        }
        if (ok && format_version >= 11) {
            ok = write_u16(file, add_sound_linkage ? 1 : 0);
            if (ok && add_sound_linkage) {
                ok = write_u16(file, 7) && write_u16(file, 5) &&
                     fwrite("music", 1, 5, file) == 5;
            }
        }
        if (ok && format_version >= 12) ok = write_u16(file, 0);
        // Frame 1: bg 0x111111FF, 1 action script
        ok = ok && write_u32(file, 0x111111FF) && write_u16(file, 0) && write_u16(file, 1) &&
             fwrite(&exec, 1, 1, file) == 1;
        if (ok && format_version >= 6) ok = write_u16(file, 0) && write_u16(file, 0);
        ok = ok && write_u32(file, (uint32_t)bc.size()) &&
             fwrite(bc.data(), 1, bc.size(), file) == bc.size();
        if (ok && format_version >= 5) ok = write_u16(file, 0);
        if (ok && format_version >= 6) ok = write_u16(file, 0);
        ok = ok && write_u16(file, 0);
        // Frame 2: bg 0x222222FF, 1 stop script
        ok = ok && write_u32(file, 0x222222FF) && write_u16(file, 0) && write_u16(file, 1) &&
             fwrite(&exec, 1, 1, file) == 1;
        if (ok && format_version >= 6) ok = write_u16(file, 0) && write_u16(file, 0);
        ok = ok && write_u32(file, (uint32_t)sizeof(stop)) &&
             fwrite(stop, 1, sizeof(stop), file) == sizeof(stop);
        if (ok && format_version >= 5) ok = write_u16(file, 0);
        if (ok && format_version >= 6) ok = write_u16(file, 0);
        ok = ok && write_u16(file, 0);
        if (ok && format_version >= 14) {
            if (add_clip_test) {
                const uint8_t graphic_flags[] = {0, 0};
                const int16_t cxform[] = {256, 256, 256, 256, 0, 0, 0, 0};
                const float matrix[] = {1, 0, 0, 1, 0, 0};
                ok = write_u32(file, 2);
                for (uint16_t cid = 1; ok && cid <= 2; ++cid) {
                    const int32_t max = cid == 1 ? 200 : 400;
                    const uint32_t color = cid == 1 ? 0xFF0000FF : 0x0000FFFF;
                    ok = write_u16(file, cid) && write_u32(file, 0) && write_u32(file, max) &&
                         write_u32(file, 0) && write_u32(file, max) && write_u32(file, color) &&
                         fwrite(graphic_flags, 1, sizeof(graphic_flags), file) == sizeof(graphic_flags) &&
                         write_u16(file, 0);
                }
                ok = ok && write_u16(file, 0) && write_u16(file, 0) && write_u16(file, 1);
                ok = ok && write_u16(file, 0) && write_u16(file, 1) &&
                     write_u16(file, 0) && write_u16(file, 0);
                // Root frame with a mask at depth 1 and a drawable at depth 2.
                ok = ok && write_u16(file, 0) && write_u16(file, 0) && write_u16(file, 2);
                for (uint16_t depth = 1; ok && depth <= 2; ++depth) {
                    const uint16_t cid = depth;
                    const uint8_t kind = 3;
                    ok = write_u16(file, depth) && write_u16(file, cid) &&
                         fwrite(&kind, 1, 1, file) == 1 &&
                         fwrite(matrix, sizeof(float), 6, file) == 6 &&
                         fwrite(cxform, sizeof(int16_t), 8, file) == 8 &&
                         write_u16(file, 0) && write_u16(file, depth == 1 ? 2 : 0) &&
                         write_u16(file, 0);
                }
            } else if (add_text_input_test) {
                const int16_t cxform[] = {256, 256, 256, 256, 0, 0, 0, 0};
                const float matrix[] = {1, 0, 0, 1, 0, 0};
                const float font_height = 12.0f;
                const char variable[] = "playerName";
                const uint8_t kind = 4;
                const uint8_t text_properties[] = {0, 0};
                ok = write_u32(file, 0) && write_u16(file, 1) &&
                     write_u16(file, 42) && write_u32(file, 0) &&
                     write_u32(file, 400) && write_u32(file, 0) &&
                     write_u32(file, 400) &&
                     fwrite(&font_height, sizeof(float), 1, file) == 1 &&
                     write_u32(file, 0xFFFFFFFF) &&
                     fwrite(text_properties, 1, sizeof(text_properties), file) ==
                         sizeof(text_properties) &&
                     write_u16(file, (uint16_t)(sizeof(variable) - 1)) &&
                     fwrite(variable, 1, sizeof(variable) - 1, file) == sizeof(variable) - 1 &&
                     write_u16(file, 0);
                if (ok && format_version >= 17) {
                    const float leading = 3.5f;
                    const char font_face[] = "Custom Family";
                    ok = fwrite(&leading, sizeof(leading), 1, file) == 1 &&
                         write_u16(file, (uint16_t)(sizeof(font_face) - 1)) &&
                         fwrite(font_face, 1, sizeof(font_face) - 1, file) ==
                             sizeof(font_face) - 1;
                }
                ok = ok && write_u16(file, 0) && write_u16(file, 1) &&
                     write_u16(file, 0) && write_u16(file, 1) &&
                     write_u16(file, 0) && write_u16(file, 0) &&
                     write_u16(file, 0) && write_u16(file, 0) && write_u16(file, 1) &&
                     write_u16(file, 1) && write_u16(file, 42) &&
                     fwrite(&kind, 1, 1, file) == 1 &&
                     fwrite(matrix, sizeof(float), 6, file) == 6 &&
                     fwrite(cxform, sizeof(int16_t), 8, file) == 8 &&
                     write_u16(file, 0) && write_u16(file, 0) && write_u16(file, 0);
            } else if (add_v14_clip_action_test) {
                const uint8_t graphic_flags[] = {0, 0};
                const int16_t cxform[] = {256, 256, 256, 256, 0, 0, 0, 0};
                const float matrix[] = {1, 0, 0, 1, 0, 0};
                const uint8_t sprite_kind = 1;
                const uint8_t graphic_kind = 3;
                const uint8_t executable = 1;
                const uint8_t key_code = 0;
                const char instance_name[] = "playb";
                const uint8_t press_action[] = {
                    0x96, 5, 0, 7, 0, 0, 0, 0,
                    0x96, 7, 0, 0, 'p', 'r', 'o', 'b', 'e', 0,
                    0x3D, 0x17, 0
                };
                auto write_clip_placement = [&](uint16_t character_id, uint8_t kind,
                                                const char *name, bool with_press) {
                    const uint16_t name_length = (uint16_t)strlen(name);
                    return write_u16(file, 1) && write_u16(file, character_id) &&
                           fwrite(&kind, 1, 1, file) == 1 &&
                           fwrite(matrix, sizeof(float), 6, file) == 6 &&
                           fwrite(cxform, sizeof(int16_t), 8, file) == 8 &&
                           write_u16(file, name_length) &&
                           fwrite(name, 1, name_length, file) == name_length &&
                           write_u16(file, 0) &&
                           write_u16(file, with_press ? 1 : 0) &&
                           (!with_press ||
                            (fwrite(&executable, 1, 1, file) == 1 &&
                             write_u32(file, F3D_CLIP_EVENT_PRESS) &&
                             fwrite(&key_code, 1, 1, file) == 1 &&
                             write_u32(file, (uint32_t)sizeof(press_action)) &&
                             fwrite(press_action, 1, sizeof(press_action), file) ==
                                 sizeof(press_action)));
                };
                auto write_sprite = [&](uint16_t character_id, bool root) {
                    const uint16_t placement_count = 1;
                    return write_u16(file, character_id) &&
                           write_u16(file, 1) &&
                           write_u16(file, 0) &&
                           write_u16(file, 0) &&
                           write_u16(file, 0) &&
                           write_u16(file, 0) &&
                           write_u16(file, placement_count) &&
                           (root
                                ? write_clip_placement(8, sprite_kind, instance_name, true)
                                : write_clip_placement(5, graphic_kind, "", false));
                };
                ok = write_u32(file, 1) &&
                     write_u16(file, 5) && write_u32(file, 0) && write_u32(file, 400) &&
                     write_u32(file, 0) && write_u32(file, 400) &&
                     write_u32(file, 0xFFFFFFFF) &&
                     fwrite(graphic_flags, 1, sizeof(graphic_flags), file) ==
                         sizeof(graphic_flags) &&
                     write_u16(file, 0) &&
                     write_u16(file, 0) &&
                     write_u16(file, 0) &&
                     write_u16(file, 2) &&
                     write_sprite(0, true) &&
                     write_sprite(8, false);
            } else {
                ok = write_u32(file, 0) && write_u16(file, 0) &&
                     write_u16(file, 0) && write_u16(file, 0);
            }
        }
        if (fclose(file) != 0) ok = false;
        return ok;
    };

    struct BcAsm {
        std::vector<uint8_t> b;
        void push_str(const char *s) {
            uint16_t len = (uint16_t)(strlen(s) + 2);
            b.push_back(0x96); b.push_back((uint8_t)len); b.push_back((uint8_t)(len >> 8));
            b.push_back(0);
            while (*s) b.push_back((uint8_t)*s++);
            b.push_back(0);
        }
        void push_i32(int32_t v) {
            b.push_back(0x96); b.push_back(5); b.push_back(0); b.push_back(7);
            b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8));
            b.push_back((uint8_t)(v >> 16)); b.push_back((uint8_t)(v >> 24));
        }
        void push_bool(bool v) {
            b.push_back(0x96); b.push_back(2); b.push_back(0); b.push_back(5);
            b.push_back(v ? 1 : 0);
        }
        void op(uint8_t c) { b.push_back(c); }
        void define_function(const char *name, const std::vector<std::string> &params,
                             const std::vector<uint8_t> &body) {
            std::vector<uint8_t> payload;
            while (*name) payload.push_back((uint8_t)*name++);
            payload.push_back(0);
            payload.push_back((uint8_t)params.size());
            payload.push_back((uint8_t)(params.size() >> 8));
            for (const std::string &param : params) {
                payload.insert(payload.end(), param.begin(), param.end());
                payload.push_back(0);
            }
            payload.push_back((uint8_t)body.size());
            payload.push_back((uint8_t)(body.size() >> 8));
            b.push_back(0x9B);
            b.push_back((uint8_t)payload.size());
            b.push_back((uint8_t)(payload.size() >> 8));
            b.insert(b.end(), payload.begin(), payload.end());
            b.insert(b.end(), body.begin(), body.end());
        }
        void define_function2(const char *name, uint8_t register_count, uint16_t flags,
                              const std::vector<std::string> &params,
                              const std::vector<uint8_t> &body) {
            std::vector<uint8_t> payload;
            while (*name) payload.push_back((uint8_t)*name++);
            payload.push_back(0);
            payload.push_back((uint8_t)params.size());
            payload.push_back((uint8_t)(params.size() >> 8));
            payload.push_back(register_count);
            payload.push_back((uint8_t)flags);
            payload.push_back((uint8_t)(flags >> 8));
            for (const std::string &param : params) {
                payload.push_back(0);
                payload.insert(payload.end(), param.begin(), param.end());
                payload.push_back(0);
            }
            payload.push_back((uint8_t)body.size());
            payload.push_back((uint8_t)(body.size() >> 8));
            b.push_back(0x8E);
            b.push_back((uint8_t)payload.size());
            b.push_back((uint8_t)(payload.size() >> 8));
            b.insert(b.end(), payload.begin(), payload.end());
            b.insert(b.end(), body.begin(), body.end());
        }
        void push_register(uint8_t index) {
            b.push_back(0x96); b.push_back(2); b.push_back(0); b.push_back(4);
            b.push_back(index);
        }
        void get_var(const char *s) { push_str(s); op(0x1C); }
        void set_var(const char *s) { push_str(s); } // caller pushes value after or before
        void new_obj(const char *cls, int argc) { push_i32(argc); push_str(cls); op(0x40); }
        void call_method_top(const char *m, int argc) {
            // Stack on entry must have: [args reversed..., object] -> we pop object?
            // Note: CallMethod pops method, object, count, then args!
            (void)m; (void)argc;
        }
        void assert_eq_i32(int32_t expected) {
            // top of stack == expected; if false, halt on frame 1 (ActionStop + End)
            push_i32(expected);
            op(0x49); // Equal2
            // If true, jump over Stop+End (7 bytes)
            b.push_back(0x9D); b.push_back(2); b.push_back(0); b.push_back(2); b.push_back(0);
            op(0x07); // Stop
            op(0x00); // End
        }
        void assert_eq_str(const char *expected) {
            push_str(expected);
            op(0x49);
            b.push_back(0x9D); b.push_back(2); b.push_back(0); b.push_back(2); b.push_back(0);
            op(0x07);
            op(0x00);
        }
        void pass_and_stop() {
            // GotoFrame 1 (0-based -> frame 2) + Stop + End
            b.push_back(0x81); b.push_back(2); b.push_back(0); b.push_back(1); b.push_back(0);
            op(0x07);
            op(0x00);
        }
    };

    {
        BcAsm a;
        a.push_str("soundObject");
        a.new_obj("Sound", 0);
        a.op(0x1D);
        a.push_str("music");
        a.push_i32(1);
        a.get_var("soundObject");
        a.push_str("attachSound");
        a.op(0x52);
        a.op(0x17);
        a.push_str("42");
        a.push_i32(1);
        a.get_var("soundObject");
        a.push_str("setVolume");
        a.op(0x52);
        a.op(0x17);
        a.push_i32(0);
        a.get_var("soundObject");
        a.push_str("getVolume");
        a.op(0x52);
        a.assert_eq_i32(42);
        a.pass_and_stop();

        if (!write_bc_timeline(
                "test-timeline-v11-sound-volume.bin", a.b, 11, 10, false, true) ||
            f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v11-sound-volume.bin") != 0) return 32;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_clip_volume_calls != 1 ||
            g_last_clip_volume != 42 || g_last_volume_instance_id == 0) return 33;
    }

    // Test 30: Color, ColorTransform, Matrix, Point, Rectangle, Error, LoadVars, XML,
    //          TextFormat + createTextField, Drawing API, BitmapData, loadMovie, Object.addProperty
    {
        BcAsm a;
        // 1) Error: var e = new Error("boom"); assert(e.toString() == "Error: boom")
        a.push_str("e");
        a.push_str("boom"); a.push_i32(1); a.push_str("Error"); a.op(0x40); // new Error("boom")
        a.op(0x1D); // SetVariable e = ...
        a.push_i32(0); a.get_var("e"); a.push_str("toString"); a.op(0x52);
        a.assert_eq_str("Error: boom");

        // 2) Point & flash.geom.Point.distance:
        // var p1 = new flash.geom.Point(3, 4); assert(p1.length == 5)
        a.push_str("p1");
        a.push_i32(4); a.push_i32(3); a.push_i32(2);
        a.get_var("flash"); a.push_str("geom"); a.op(0x4E);
        a.push_str("Point"); a.op(0x53); // NewMethod
        a.op(0x1D);
        a.get_var("p1"); a.push_str("length"); a.op(0x4E);
        a.assert_eq_i32(5);

        // 3) Rectangle: var r = new Rectangle(10, 20, 30, 40); assert(r.right == 40 && r.bottom == 60)
        a.push_str("r");
        a.push_i32(40); a.push_i32(30); a.push_i32(20); a.push_i32(10); a.push_i32(4);
        a.push_str("Rectangle"); a.op(0x40);
        a.op(0x1D);
        a.get_var("r"); a.push_str("right"); a.op(0x4E); a.assert_eq_i32(40);
        a.get_var("r"); a.push_str("bottom"); a.op(0x4E); a.assert_eq_i32(60);

        // 4) Matrix: var m = new Matrix(); m.translate(5, 7); assert(m.tx == 5)
        a.push_str("m"); a.push_i32(0); a.push_str("Matrix"); a.op(0x40); a.op(0x1D);
        a.push_i32(7); a.push_i32(5); a.push_i32(2); a.get_var("m"); a.push_str("translate"); a.op(0x52); a.op(0x17);
        a.get_var("m"); a.push_str("tx"); a.op(0x4E); a.assert_eq_i32(5);

        // 5) Color & ColorTransform: var c = new Color(_root); c.setRGB(0x112233); assert(c.getRGB() == 0x112233)
        a.push_str("c"); a.get_var("_root"); a.push_i32(1); a.push_str("Color"); a.op(0x40); a.op(0x1D);
        a.push_i32(0x112233); a.push_i32(1); a.get_var("c"); a.push_str("setRGB"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("c"); a.push_str("getRGB"); a.op(0x52);
        a.assert_eq_i32(0x112233);

        // ColorTransform: var ct = new ColorTransform(1,1,1,1,10,20,30,0); assert(ct.rgb == 0x0A141E)
        a.push_str("ct");
        a.push_i32(0); a.push_i32(30); a.push_i32(20); a.push_i32(10);
        a.push_i32(1); a.push_i32(1); a.push_i32(1); a.push_i32(1);
        a.push_i32(8); a.push_str("ColorTransform"); a.op(0x40); a.op(0x1D);
        a.get_var("ct"); a.push_str("rgb"); a.op(0x4E);
        a.assert_eq_i32(0x0A141E);

        // 6) LoadVars: var lv = new LoadVars(); lv.decode("a=hello&b=42"); assert(lv.a == "hello")
        a.push_str("lv"); a.push_i32(0); a.push_str("LoadVars"); a.op(0x40); a.op(0x1D);
        a.push_str("a=hello&b=42"); a.push_i32(1); a.get_var("lv"); a.push_str("decode"); a.op(0x52); a.op(0x17);
        a.get_var("lv"); a.push_str("a"); a.op(0x4E); a.assert_eq_str("hello");

        // 7) XML: var x = new XML("<root id=\"7\"><item>ok</item></root>");
        // assert(x.firstChild.nodeName == "root" && x.firstChild.attributes.id == "7" && x.firstChild.firstChild.firstChild.nodeValue == "ok")
        a.push_str("x"); a.push_str("<root id=\"7\"><item>ok</item></root>");
        a.push_i32(1); a.push_str("XML"); a.op(0x40); a.op(0x1D);
        a.get_var("x"); a.push_str("firstChild"); a.op(0x4E); a.push_str("nodeName"); a.op(0x4E);
        a.assert_eq_str("root");
        a.get_var("x"); a.push_str("firstChild"); a.op(0x4E); a.push_str("attributes"); a.op(0x4E);
        a.push_str("id"); a.op(0x4E); a.assert_eq_str("7");
        a.get_var("x"); a.push_str("firstChild"); a.op(0x4E); a.push_str("firstChild"); a.op(0x4E);
        a.push_str("firstChild"); a.op(0x4E); a.push_str("nodeValue"); a.op(0x4E);
        a.assert_eq_str("ok");

        // 8) BitmapData: var bmp = new flash.display.BitmapData(16, 16, true, 0);
        // bmp.setPixel32(2, 3, 0xFF123456); assert(bmp.getPixel(2, 3) == 0x123456)
        a.push_str("bmp");
        a.push_i32(0); a.push_bool(true); a.push_i32(16); a.push_i32(16); a.push_i32(4);
        a.get_var("flash"); a.push_str("display"); a.op(0x4E);
        a.push_str("BitmapData"); a.op(0x53); a.op(0x1D);
        a.push_i32((int32_t)0xFF123456); a.push_i32(3); a.push_i32(2); a.push_i32(3);
        a.get_var("bmp"); a.push_str("setPixel32"); a.op(0x52); a.op(0x17);
        a.push_i32(3); a.push_i32(2); a.push_i32(2);
        a.get_var("bmp"); a.push_str("getPixel"); a.op(0x52);
        a.assert_eq_i32(0x123456);

        // 9) TextFormat + createTextField:
        // var tf = _root.createTextField("lbl", 1, 10, 20, 120, 30); tf.text = "Hello3DS";
        // var fmt = new TextFormat("Arial", 14, 0xFF0000); tf.setTextFormat(fmt);
        a.push_str("tf");
        a.push_i32(30); a.push_i32(120); a.push_i32(20); a.push_i32(10); a.push_i32(1); a.push_str("lbl");
        a.push_i32(6); a.get_var("_root"); a.push_str("createTextField"); a.op(0x52); a.op(0x1D);
        a.get_var("tf"); a.push_str("text"); a.push_str("Hello3DS"); a.op(0x4F); // SetMember
        a.push_str("fmt"); a.push_i32(0xFF0000); a.push_i32(14); a.push_str("Arial");
        a.push_i32(3); a.push_str("TextFormat"); a.op(0x40); a.op(0x1D);
        a.get_var("fmt"); a.push_str("bold"); a.push_bool(true); a.op(0x4F);
        a.get_var("fmt"); a.push_str("italic"); a.push_bool(true); a.op(0x4F);
        a.get_var("fmt"); a.push_str("underline"); a.push_bool(true); a.op(0x4F);
        a.get_var("fmt"); a.push_i32(1); a.get_var("tf"); a.push_str("setTextFormat"); a.op(0x52); a.op(0x17);
        a.get_var("tf"); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(8);
        const char *html = "<b>A&amp;B</b><br/>C<p>D</p>";
        a.get_var("tf"); a.push_str("htmlText"); a.push_str(html); a.op(0x4F);
        a.get_var("tf"); a.push_str("text"); a.op(0x4E); a.assert_eq_str("A&B\nC\nD\n");
        a.get_var("tf"); a.push_str("htmlText"); a.op(0x4E); a.assert_eq_str(html);
        a.get_var("tf"); a.push_str("multiline"); a.push_bool(true); a.op(0x4F);
        a.get_var("tf"); a.push_str("wordWrap"); a.push_bool(true); a.op(0x4F);
        a.get_var("tf"); a.push_str("text"); a.push_str("A\nB\nC\nD"); a.op(0x4F);
        a.get_var("tf"); a.push_str("scrollV"); a.push_i32(99); a.op(0x4F);
        a.get_var("tf"); a.push_str("maxscroll"); a.op(0x4E); a.assert_eq_i32(4);
        a.get_var("tf"); a.push_str("scrollV"); a.op(0x4E); a.assert_eq_i32(4);
        a.get_var("tf"); a.push_str("bottomScrollV"); a.op(0x4E); a.assert_eq_i32(4);
        a.get_var("tf"); a.push_str("multiline"); a.push_bool(false); a.op(0x4F);
        a.get_var("tf"); a.push_str("wordWrap"); a.push_bool(false); a.op(0x4F);
        a.get_var("tf"); a.push_str("text"); a.push_str("Hello3DS"); a.op(0x4F);

        // 10) Drawing API:
        // var mc = _root.createEmptyMovieClip("draw_mc", 2);
        // mc.beginFill(0x00FF00, 100); mc.moveTo(0,0); mc.lineTo(40,0); mc.curveTo(40,40,0,40); mc.endFill();
        a.push_str("mc");
        a.push_i32(2); a.push_str("draw_mc"); a.push_i32(2);
        a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x1D);
        a.push_i32(100); a.push_i32(0x00FF00); a.push_i32(2); a.get_var("mc"); a.push_str("beginFill"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(0); a.push_i32(2); a.get_var("mc"); a.push_str("moveTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(40); a.push_i32(2); a.get_var("mc"); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(40); a.push_i32(0); a.push_i32(40); a.push_i32(40); a.push_i32(4);
        a.get_var("mc"); a.push_str("curveTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("mc"); a.push_str("endFill"); a.op(0x52); a.op(0x17);

        // 11) Object.addProperty:
        // var obj = new Object(); obj._v = 10;
        // function getV() { return this._v * 2; }
        // function setV(nv) { this._v = nv + 1; }
        // obj.addProperty("v", getV, setV); obj.v = 20; assert(obj.v == 42)
        a.push_str("obj"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.get_var("obj"); a.push_str("_v"); a.push_i32(10); a.op(0x4F);
        // DefineFunction getV(): this._v * 2
        {
            const uint8_t fn_get[] = {
                0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
                0x96, 4, 0, 0, '_', 'v', 0, 0x4E,
                0x96, 5, 0, 7, 2, 0, 0, 0, 0x0C, 0x3E, 0x00
            };
            // DefineFunction header: name="getV" (5) + paramCount (2) + codeSize (2)
            a.b.push_back(0x9B);
            uint16_t hdr = 5 + 2 + 2;
            a.b.push_back((uint8_t)hdr); a.b.push_back((uint8_t)(hdr >> 8));
            const char *nm = "getV"; while (*nm) a.b.push_back((uint8_t)*nm++); a.b.push_back(0);
            a.b.push_back(0); a.b.push_back(0);
            uint16_t bsz = sizeof(fn_get);
            a.b.push_back((uint8_t)bsz); a.b.push_back((uint8_t)(bsz >> 8));
            a.b.insert(a.b.end(), fn_get, fn_get + sizeof(fn_get));
        }
        // DefineFunction setV(nv): this._v = nv + 1
        {
            const uint8_t fn_set[] = {
                0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
                0x96, 4, 0, 0, '_', 'v', 0,
                0x96, 4, 0, 0, 'n', 'v', 0, 0x1C,
                0x96, 5, 0, 7, 1, 0, 0, 0, 0x47,
                0x4F, 0x00
            };
            a.b.push_back(0x9B);
            uint16_t hdr = 5 + 2 + 3 + 2;
            a.b.push_back((uint8_t)hdr); a.b.push_back((uint8_t)(hdr >> 8));
            const char *nm = "setV"; while (*nm) a.b.push_back((uint8_t)*nm++); a.b.push_back(0);
            a.b.push_back(1); a.b.push_back(0);
            a.b.push_back('n'); a.b.push_back('v'); a.b.push_back(0);
            uint16_t bsz = sizeof(fn_set);
            a.b.push_back((uint8_t)bsz); a.b.push_back((uint8_t)(bsz >> 8));
            a.b.insert(a.b.end(), fn_set, fn_set + sizeof(fn_set));
        }
        a.get_var("setV"); a.get_var("getV"); a.push_str("v"); a.push_i32(3);
        a.get_var("obj"); a.push_str("addProperty"); a.op(0x52);
        a.assert_eq_i32(1);
        a.get_var("obj"); a.push_str("v"); a.push_i32(20); a.op(0x4F);
        a.get_var("obj"); a.push_str("v"); a.op(0x4E);
        a.assert_eq_i32(42);

        // 12) loadMovie / unloadMovie: loadMovie("missing.swf", mc) doesn't crash
        a.get_var("mc"); a.push_str("missing.swf"); a.push_i32(2); a.push_str("loadMovie"); a.op(0x3D); a.op(0x17);

        // arguments.callee identifies the currently executing function.
        a.define_function("selfFn", {}, {
            0x96, 11, 0, 0, 'a', 'r', 'g', 'u', 'm', 'e', 'n', 't', 's', 0, 0x1C,
            0x96, 8, 0, 0, 'c', 'a', 'l', 'l', 'e', 'e', 0, 0x4E, 0x3E, 0x00
        });
        a.get_var("selfFn"); a.push_i32(0); a.push_str("selfFn"); a.op(0x3D);
        a.get_var("selfFn"); a.op(0x66); a.assert_eq_i32(1);
        a.define_function("innerFn", {}, {
            0x96, 11, 0, 0, 'a', 'r', 'g', 'u', 'm', 'e', 'n', 't', 's', 0, 0x1C,
            0x96, 8, 0, 0, 'c', 'a', 'l', 'l', 'e', 'r', 0, 0x4E, 0x3E, 0x00
        });
        a.define_function("outerFn", {}, {
            0x96, 5, 0, 7, 0, 0, 0, 0, 0x96, 9, 0, 0,
            'i', 'n', 'n', 'e', 'r', 'F', 'n', 0, 0x3D, 0x3E, 0x00
        });
        a.push_i32(0); a.push_str("outerFn"); a.op(0x3D);
        a.get_var("outerFn"); a.op(0x66); a.assert_eq_i32(1);

        // Object.watch can transform assigned values, and unwatch disables the callback.
        a.define_function("watcher", {"property", "oldValue", "newValue", "data"}, {
            0x96, 10, 0, 0, 'n', 'e', 'w', 'V', 'a', 'l', 'u', 'e', 0, 0x1C,
            0x96, 5, 0, 7, 1, 0, 0, 0, 0x47, 0x3E, 0x00
        });
        a.push_str("watched"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.push_str("value"); a.push_i32(1); a.get_var("watched"); a.op(0x4F);
        a.push_str("userdata"); a.get_var("watcher"); a.push_str("value"); a.push_i32(3);
        a.get_var("watched"); a.push_str("watch"); a.op(0x52); a.op(0x17);
        a.push_str("value"); a.push_i32(10); a.get_var("watched"); a.op(0x4F);
        a.get_var("watched"); a.push_str("value"); a.op(0x4E); a.assert_eq_i32(11);
        a.push_str("value"); a.push_i32(1); a.get_var("watched"); a.push_str("unwatch");
        a.op(0x52); a.op(0x17);
        a.push_str("value"); a.push_i32(12); a.get_var("watched"); a.op(0x4F);
        a.get_var("watched"); a.push_str("value"); a.op(0x4E); a.assert_eq_i32(12);

        // _global is distinct from the root timeline; _lockroot is stored per clip.
        a.get_var("_global"); a.push_str("sharedValue"); a.push_i32(23); a.op(0x4F);
        a.get_var("_global"); a.push_str("sharedValue"); a.op(0x4E); a.assert_eq_i32(23);
        a.push_str("sharedValue"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(23);
        a.get_var("_root"); a.get_var("MovieClip"); a.op(0x54);
        a.assert_eq_i32(1);
        a.get_var("_root"); a.get_var("Object"); a.op(0x54);
        a.assert_eq_i32(1);
        a.get_var("_root"); a.push_str("_x"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("_root"); a.push_str("_lockroot"); a.push_bool(true); a.op(0x4F);
        a.get_var("_root"); a.push_str("_lockroot"); a.op(0x4E); a.assert_eq_i32(1);

        // A missing property is resolved through an object's __resolve function.
        a.define_function("resolver", {}, {
            0x96, 5, 0, 7, 73, 0, 0, 0, 0x3E, 0x00
        });
        a.push_str("dynamicObject"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.get_var("dynamicObject"); a.push_str("__resolve"); a.get_var("resolver"); a.op(0x4F);
        a.get_var("dynamicObject"); a.push_str("runtimeProperty"); a.op(0x4E);
        a.assert_eq_i32(73);

        // With reads and writes resolve against the active object scope.
        a.push_str("withObject"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.get_var("withObject"); a.push_str("score"); a.push_i32(1); a.op(0x4F);
        const std::vector<uint8_t> with_body = {
            0x96, 7, 0, 0, 's', 'c', 'o', 'r', 'e', 0,
            0x96, 5, 0, 7, 8, 0, 0, 0, 0x1D, 0x00
        };
        a.get_var("withObject");
        a.b.push_back(0x94); a.b.push_back(2); a.b.push_back(0);
        a.b.push_back((uint8_t)with_body.size());
        a.b.push_back((uint8_t)(with_body.size() >> 8));
        a.b.insert(a.b.end(), with_body.begin(), with_body.end());
        a.get_var("withObject"); a.push_str("score"); a.op(0x4E);
        a.assert_eq_i32(8);
        a.push_str("shadow"); a.push_i32(99); a.op(0x1D);
        a.get_var("withObject"); a.push_str("shadow");
        a.b.insert(a.b.end(), {0x96, 1, 0, 3, 0x4F});
        a.get_var("withObject"); a.push_str("observed"); a.push_i32(0); a.op(0x4F);
        const std::vector<uint8_t> undefined_with_body = {
            0x96, 8, 0, 0, 's', 'h', 'a', 'd', 'o', 'w', 0, 0x1C,
            0x96, 10, 0, 0, 'o', 'b', 's', 'e', 'r', 'v', 'e', 'd', 0, 0x1D,
            0x96, 8, 0, 0, 's', 'h', 'a', 'd', 'o', 'w', 0,
            0x96, 5, 0, 7, 8, 0, 0, 0, 0x1D, 0x00
        };
        a.get_var("withObject");
        a.b.push_back(0x94); a.b.push_back(2); a.b.push_back(0);
        a.b.push_back((uint8_t)undefined_with_body.size());
        a.b.push_back((uint8_t)(undefined_with_body.size() >> 8));
        a.b.insert(a.b.end(), undefined_with_body.begin(), undefined_with_body.end());
        a.get_var("withObject"); a.push_str("observed"); a.op(0x4E); a.op(0x44);
        a.assert_eq_str("undefined");
        a.get_var("withObject"); a.push_str("shadow"); a.op(0x4E);
        a.assert_eq_i32(8);
        a.get_var("shadow"); a.assert_eq_i32(99);

        // Both SetTarget and SetTarget2 switch the active MovieClip context.
        a.b.insert(a.b.end(), {0x8B, 6, 0, '_', 'r', 'o', 'o', 't', 0});
        a.push_str("legacyTargetValue"); a.push_i32(81); a.op(0x1D);
        a.b.insert(a.b.end(), {0x8B, 1, 0, 0});
        a.push_str("_root"); a.op(0x20);
        a.push_str("target2Value"); a.push_i32(82); a.op(0x1D);
        a.push_str(""); a.op(0x20);
        a.get_var("_root"); a.push_str("legacyTargetValue"); a.op(0x4E);
        a.assert_eq_i32(81);
        a.get_var("_root"); a.push_str("target2Value"); a.op(0x4E);
        a.assert_eq_i32(82);

        // Enumerate resolves a variable name; Enumerate2 accepts an object.
        a.get_var("watched"); a.op(0x55); a.push_str("value"); a.op(0x13);
        a.assert_eq_i32(1);
        a.push_str("watched"); a.op(0x46); a.push_str("value"); a.op(0x13);
        a.assert_eq_i32(1);

        // ASSetPropFlags applies read-only flags and allows them to be cleared.
        a.push_str("flagged"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.get_var("flagged"); a.push_str("score"); a.push_i32(1); a.op(0x4F);
        a.push_i32(0); a.push_i32(1); a.push_str("score"); a.get_var("flagged");
        a.push_i32(4); a.push_str("ASSetPropFlags"); a.op(0x3D); a.op(0x17);
        a.get_var("flagged"); a.push_str("score"); a.push_i32(9); a.op(0x4F);
        a.get_var("flagged"); a.push_str("score"); a.op(0x4E); a.assert_eq_i32(1);
        a.push_i32(1); a.push_i32(0); a.push_str("score"); a.get_var("flagged");
        a.push_i32(4); a.push_str("ASSetPropFlags"); a.op(0x3D); a.op(0x17);
        a.get_var("flagged"); a.push_str("score"); a.push_i32(9); a.op(0x4F);
        a.get_var("flagged"); a.push_str("score"); a.op(0x4E); a.assert_eq_i32(9);

        // Delete2 returns true when a configurable property is removed.
        a.push_str("deletable"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.get_var("deletable"); a.push_str("value"); a.push_i32(1); a.op(0x4F);
        a.get_var("deletable"); a.push_str("value"); a.op(0x3A);
        a.assert_eq_i32(1);

        // Deleting a flagged property fails and leaves its value unchanged.
        a.push_str("deletedFlag"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.get_var("deletedFlag"); a.push_str("value"); a.push_i32(1); a.op(0x4F);
        a.push_i32(0); a.push_i32(1); a.push_str("value");
        a.get_var("deletedFlag"); a.push_i32(4); a.push_str("ASSetPropFlags");
        a.op(0x3D); a.op(0x17);
        a.get_var("deletedFlag"); a.push_str("value"); a.op(0x3A);
        a.assert_eq_i32(0);
        a.get_var("deletedFlag"); a.push_str("value"); a.push_i32(2); a.op(0x4F);
        a.get_var("deletedFlag"); a.push_str("value"); a.push_i32(3); a.op(0x4F);
        a.get_var("deletedFlag"); a.push_str("value"); a.op(0x4E); a.assert_eq_i32(3);

        // eval evaluates bounded literals and dotted property reads.
        a.push_str("23"); a.push_i32(1); a.push_str("eval"); a.op(0x3D);
        a.assert_eq_i32(23);
        a.push_str("flagged.score"); a.push_i32(1); a.push_str("eval"); a.op(0x3D);
        a.assert_eq_i32(9);
        a.push_str("1 + 2 * 3"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(7);
        a.push_str("(10 - 4) / 2"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(3);
        a.push_str("flagged['score'] + 1"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(10);
        a.push_str("String.fromCharCode(65)"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_str("A");
        a.define_function("evalFunction", {}, {
            0x96, 5, 0, 7, 17, 0, 0, 0, 0x3E, 0x00
        });
        a.push_str("evalFunction()"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(17);
        a.push_str("false && notCallable()"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(0);
        a.push_str("true || notCallable()"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(1);
        a.push_str("true ? 1 : notCallable()"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(1);
        a.push_str("flagged.score = 12; flagged.score + 1");
        a.push_i32(1); a.push_str("eval"); a.op(0x3D); a.assert_eq_i32(13);
        a.push_str("flagged['score'] = 14"); a.push_i32(1); a.push_str("eval");
        a.op(0x3D); a.assert_eq_i32(14);
        a.get_var("flagged"); a.push_str("score"); a.op(0x4E); a.assert_eq_i32(14);

        // DefineFunction2 preloads _global and honors suppressed implicit names.
        a.define_function2("readGlobal", 1, 0x0100, {}, {
            0x96, 2, 0, 4, 1,
            0x96, 13, 0, 0, 's', 'h', 'a', 'r', 'e', 'd', 'V', 'a', 'l', 'u', 'e', 0,
            0x4E, 0x3E, 0x00
        });
        a.push_i32(0); a.push_str("readGlobal"); a.op(0x3D);
        a.assert_eq_i32(23);
        a.define_function2("suppressedNames", 0, 0x000A, {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C, 0x44,
            0x96, 11, 0, 0, 'u', 'n', 'd', 'e', 'f', 'i', 'n', 'e', 'd', 0, 0x13,
            0x96, 11, 0, 0, 'a', 'r', 'g', 'u', 'm', 'e', 'n', 't', 's', 0, 0x1C, 0x44,
            0x96, 11, 0, 0, 'u', 'n', 'd', 'e', 'f', 'i', 'n', 'e', 'd', 0, 0x13,
            0x10, 0x3E, 0x00
        });
        a.push_i32(0); a.push_str("suppressedNames"); a.op(0x3D);
        a.assert_eq_i32(1);

        // DefineFunction2 PreloadSuper resolves and invokes the base constructor.
        a.define_function("BaseClass", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 6, 0, 0, 'b', 'a', 's', 'e', 0,
            0x96, 5, 0, 7, 41, 0, 0, 0, 0x4F, 0x00
        });
        a.define_function("baseMethod", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 6, 0, 0, 'b', 'a', 's', 'e', 0, 0x4E,
            0x96, 5, 0, 7, 1, 0, 0, 0, 0x0A, 0x3E, 0x00
        });
        a.get_var("BaseClass"); a.push_str("prototype"); a.op(0x4E);
        a.push_str("getBase"); a.get_var("baseMethod"); a.op(0x4F);
        a.define_function2("ChildClass", 2, 0x0011, {}, {
            0x96, 5, 0, 7, 0, 0, 0, 0,
            0x96, 2, 0, 4, 2,
            0x96, 2, 0, 0, 0,
            0x52, 0x17,
            0x96, 17, 0, 0, 'i', 'n', 'h', 'e', 'r', 'i', 't', 'e', 'd',
                'R', 'e', 's', 'u', 'l', 't', 0, 0x1C,
            0x96, 5, 0, 7, 0, 0, 0, 0,
            0x96, 2, 0, 4, 2,
            0x96, 9, 0, 0, 'g', 'e', 't', 'B', 'a', 's', 'e', 0,
            0x52,
            0x96, 2, 0, 4, 1, 0x4F,
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 7, 0, 0, 'c', 'h', 'i', 'l', 'd', 0,
            0x96, 5, 0, 7, 7, 0, 0, 0, 0x4F, 0x00
        });
        a.get_var("ChildClass"); a.get_var("BaseClass"); a.op(0x69);
        a.push_str("childInstance"); a.push_i32(0); a.push_str("ChildClass"); a.op(0x40); a.op(0x1D);
        a.get_var("childInstance"); a.push_str("base"); a.op(0x4E); a.assert_eq_i32(41);
        a.get_var("childInstance"); a.push_str("child"); a.op(0x4E); a.assert_eq_i32(7);
        a.get_var("childInstance"); a.push_str("inheritedResult");
        a.op(0x4E); a.assert_eq_i32(42);
        a.get_var("childInstance"); a.op(0x55); a.push_str("getBase"); a.op(0x13);
        a.assert_eq_i32(1);
        a.get_var("childInstance"); a.get_var("BaseClass"); a.op(0x54);
        a.assert_eq_i32(1);
        a.get_var("childInstance"); a.get_var("ChildClass"); a.op(0x54);
        a.assert_eq_i32(1);
        a.get_var("childInstance"); a.get_var("Object"); a.op(0x54);
        a.assert_eq_i32(1);

        // MovieClipLoader reports unsupported loads instead of claiming success.
        a.push_str("loader"); a.push_i32(0); a.push_str("MovieClipLoader"); a.op(0x40); a.op(0x1D);
        a.push_str("listener"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.define_function("loaderError", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 8, 0, 0, 'c', 'a', 'l', 'l', 'e', 'd', 0,
            0x96, 2, 0, 5, 1, 0x4F, 0x00
        });
        a.get_var("listener"); a.push_str("onLoadError"); a.get_var("loaderError"); a.op(0x4F);
        a.get_var("listener"); a.push_i32(1); a.get_var("loader"); a.push_str("addListener");
        a.op(0x52); a.op(0x17);
        a.get_var("_root"); a.push_str("missing.swf"); a.push_i32(2);
        a.get_var("loader"); a.push_str("loadClip"); a.op(0x52); a.assert_eq_i32(0);
        a.get_var("listener"); a.push_str("called"); a.op(0x4E); a.assert_eq_i32(1);

        // AsBroadcaster.initialize equips plain objects with listener dispatch.
        a.get_var("listener"); a.push_str("called"); a.push_bool(false); a.op(0x4F);
        a.get_var("listener"); a.push_str("ping"); a.get_var("loaderError"); a.op(0x4F);
        a.get_var("target"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.get_var("target"); a.push_i32(1); a.get_var("AsBroadcaster");
        a.push_str("initialize"); a.op(0x52); a.op(0x17);
        a.get_var("listener"); a.push_i32(1); a.get_var("target");
        a.push_str("addListener"); a.op(0x52); a.op(0x17);
        a.push_str("ping"); a.push_i32(1); a.get_var("target");
        a.push_str("broadcastMessage"); a.op(0x52); a.op(0x17);
        a.get_var("listener"); a.push_str("called"); a.op(0x4E); a.assert_eq_i32(1);

        // Host integration is explicitly unavailable but its capability objects exist.
        a.get_var("System"); a.push_str("capabilities"); a.op(0x4E);
        a.push_str("hasVideo"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("System"); a.push_str("capabilities"); a.op(0x4E);
        a.push_str("playerType"); a.op(0x4E); a.assert_eq_str("StandAlone");
        a.get_var("ExternalInterface"); a.push_str("available"); a.op(0x4E);
        a.assert_eq_i32(0);
        a.push_i32(0); a.get_var("ExternalInterface"); a.push_str("call");
        a.op(0x52); a.op(0x17);

        // Selection tracks bounded text indices; ContextMenu exposes built-in
        // item state but does not create a host menu.
        a.push_i32(4); a.push_i32(4); a.push_i32(2); a.get_var("Selection");
        a.push_str("setSelection"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("Selection"); a.push_str("getCaretIndex");
        a.op(0x52); a.assert_eq_i32(4);
        a.push_str("menu"); a.push_i32(0); a.push_str("ContextMenu");
        a.op(0x40); a.op(0x1D);
        a.get_var("menu"); a.push_str("customItems"); a.op(0x4E);
        a.push_str("length"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("menu"); a.push_str("builtInItems"); a.op(0x4E);
        a.push_str("play"); a.op(0x4E); a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("menu"); a.push_str("hideBuiltInItems");
        a.op(0x52); a.op(0x17);
        a.get_var("menu"); a.push_str("builtInItems"); a.op(0x4E);
        a.push_str("play"); a.op(0x4E); a.assert_eq_i32(0);

        // LocalConnection dispatches to an in-process client; network/media
        // APIs and filters remain constructible without claiming host support.
        a.push_str("lcServer"); a.push_i32(0); a.push_str("LocalConnection");
        a.op(0x40); a.op(0x1D);
        a.push_str("lcSender"); a.push_i32(0); a.push_str("LocalConnection");
        a.op(0x40); a.op(0x1D);
        a.push_str("lcClient"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.define_function("onPing", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 8, 0, 0, 'c', 'a', 'l', 'l', 'e', 'd', 0,
            0x96, 5, 0, 7, 1, 0, 0, 0, 0x4F, 0x00
        });
        a.get_var("lcClient"); a.push_str("onPing"); a.get_var("onPing"); a.op(0x4F);
        a.get_var("lcServer"); a.push_str("client"); a.get_var("lcClient"); a.op(0x4F);
        a.push_str("loopback"); a.push_i32(1); a.get_var("lcServer");
        a.push_str("connect"); a.op(0x52); a.assert_eq_i32(1);
        a.push_str("loopback"); a.push_str("onPing"); a.push_i32(2);
        a.get_var("lcSender"); a.push_str("send"); a.op(0x52); a.assert_eq_i32(1);
        a.get_var("lcClient"); a.push_str("called"); a.op(0x4E); a.assert_eq_i32(1);

        a.push_str("socket"); a.push_i32(0); a.push_str("XMLSocket");
        a.op(0x40); a.op(0x1D);
        a.push_str("localhost"); a.push_i32(1234); a.push_i32(2);
        a.get_var("socket"); a.push_str("connect"); a.op(0x52); a.assert_eq_i32(0);
        a.push_str("connection"); a.push_i32(0); a.push_str("NetConnection");
        a.op(0x40); a.op(0x1D);
        a.push_str("rtmp://unsupported"); a.push_i32(1); a.get_var("connection");
        a.push_str("connect"); a.op(0x52); a.assert_eq_i32(0);
        a.push_str("filter"); a.push_i32(0); a.push_str("BlurFilter");
        a.op(0x40); a.op(0x1D);
        a.get_var("filter"); a.get_var("BitmapFilter"); a.op(0x54);
        a.assert_eq_i32(1);
        a.get_var("filter"); a.get_var("BlurFilter"); a.op(0x54);
        a.assert_eq_i32(1);
        a.push_str("sortA"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.get_var("sortA"); a.push_str("score"); a.push_i32(10); a.op(0x4F);
        a.push_str("sortB"); a.push_i32(0); a.push_str("Object");
        a.op(0x40); a.op(0x1D);
        a.get_var("sortB"); a.push_str("score"); a.push_i32(2); a.op(0x4F);
        a.push_str("sortValues"); a.get_var("sortB"); a.get_var("sortA");
        a.push_i32(2); a.push_str("Array"); a.op(0x40); a.op(0x1D);
        a.push_str("sortFields"); a.push_str("score"); a.push_i32(1);
        a.push_str("Array"); a.op(0x40); a.op(0x1D);
        a.push_str("sortOptions"); a.push_i32(16); a.push_i32(1);
        a.push_str("Array"); a.op(0x40); a.op(0x1D);
        a.get_var("sortOptions"); a.get_var("sortFields"); a.push_i32(2);
        a.get_var("sortValues"); a.push_str("sortOn"); a.op(0x52);
        a.get_var("sortValues"); a.push_str("0"); a.op(0x4E);
        a.push_str("score"); a.op(0x4E); a.assert_eq_i32(2);
        a.push_str("sourceArray"); a.push_i32(2); a.push_i32(2); a.push_i32(1);
        a.push_str("Array"); a.op(0x40); a.op(0x1D);
        a.push_str("joinedArray"); a.push_i32(3); a.push_i32(1);
        a.get_var("sourceArray"); a.push_str("concat"); a.op(0x52); a.op(0x1D);
        a.get_var("sourceArray"); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(2);
        a.get_var("joinedArray"); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(3);
        a.push_i32(-2); a.push_i32(1); a.push_i32(2);
        a.get_var("sourceArray"); a.push_str("lastIndexOf"); a.op(0x52);
        a.assert_eq_i32(-1);
        a.push_str("numberTen"); a.push_i32(10); a.op(0x1D);
        a.push_i32(2); a.push_i32(1); a.get_var("numberTen");
        a.push_str("toString"); a.op(0x52); a.assert_eq_str("1010");
        a.push_str("numberValue"); a.push_i32(125); a.op(0x1D);
        a.push_i32(2); a.push_i32(1); a.get_var("numberValue");
        a.push_str("toFixed"); a.op(0x52); a.assert_eq_str("125.00");
        a.push_i32(0); a.get_var("numberValue"); a.push_str("toExponential");
        a.op(0x52); a.assert_eq_str("1.25e+2");
        a.push_i32(0); a.get_var("numberValue"); a.push_str("toPrecision");
        a.op(0x52); a.assert_eq_str("125");
        a.push_str("unicodeText"); a.push_i32(233); a.push_i32(1);
        a.get_var("String"); a.push_str("fromCharCode"); a.op(0x52); a.op(0x1D);
        a.get_var("unicodeText"); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(1);
        a.get_var("unicodeText"); a.push_i32(0); a.push_i32(1);
        a.push_str("charCodeAt"); a.op(0x52); a.assert_eq_i32(233);
        a.push_str("supplementaryText"); a.push_i32(0xDE00); a.push_i32(0xD83D);
        a.push_i32(2); a.get_var("String"); a.push_str("fromCharCode");
        a.op(0x52); a.op(0x1D);
        a.get_var("supplementaryText"); a.push_str("length"); a.op(0x4E);
        a.assert_eq_i32(2);
        a.get_var("supplementaryText"); a.push_i32(1); a.push_i32(1);
        a.push_str("charCodeAt"); a.op(0x52); a.assert_eq_i32(0xDE00);
        a.push_str("splitText"); a.push_str("a,b,c"); a.op(0x1D);
        a.push_str("splitParts"); a.push_i32(2); a.push_str(",");
        a.push_i32(2); a.get_var("splitText"); a.push_str("split");
        a.op(0x52); a.op(0x1D);
        a.get_var("splitParts"); a.push_str("length"); a.op(0x4E);
        a.assert_eq_i32(2);

        // A returned function retains its lexical local and updates it across calls.
        BcAsm increment_body;
        increment_body.get_var("counter");
        increment_body.push_i32(1);
        increment_body.op(0x47);
        increment_body.push_str("counter");
        increment_body.op(0x1D);
        increment_body.get_var("counter");
        increment_body.op(0x3E);

        BcAsm make_counter_body;
        make_counter_body.b.insert(make_counter_body.b.end(), {0x96, 1, 0, 3});
        make_counter_body.push_str("counter");
        make_counter_body.op(0x3C);
        make_counter_body.push_i32(0);
        make_counter_body.push_str("counter");
        make_counter_body.op(0x1D);
        make_counter_body.b.insert(make_counter_body.b.end(), {0x96, 1, 0, 3});
        make_counter_body.push_str("increment");
        make_counter_body.op(0x3C);
        make_counter_body.define_function("", {}, increment_body.b);
        make_counter_body.push_str("increment");
        make_counter_body.op(0x1D);
        make_counter_body.get_var("increment");
        make_counter_body.op(0x3E);
        a.define_function("makeCounter", {}, make_counter_body.b);
        a.get_var("makeCounter"); a.push_i32(0); a.push_str("makeCounter");
        a.op(0x3D); a.push_str("counterFn"); a.op(0x1D);
        a.get_var("counterFn"); a.push_i32(0); a.push_str("counterFn");
        a.op(0x3D); a.push_str("incrementFn"); a.op(0x1D);
        a.push_i32(0); a.get_var("incrementFn"); a.push_str(""); a.op(0x52);
        a.assert_eq_i32(1);
        a.get_var("makeCounter"); a.push_i32(0); a.push_str("makeCounter");
        a.op(0x3D); a.push_str("counterFn2"); a.op(0x1D);
        a.get_var("counterFn2"); a.push_i32(0); a.push_str("counterFn2");
        a.op(0x3D); a.push_str("incrementFn2"); a.op(0x1D);
        a.push_i32(0); a.get_var("incrementFn2"); a.push_str(""); a.op(0x52);
        a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("incrementFn"); a.push_str(""); a.op(0x52);
        a.assert_eq_i32(2);

        a.get_var("getBytesLoaded"); a.push_i32(0); a.push_str("getBytesLoaded");
        a.op(0x3D); a.assert_eq_i32(100);
        a.get_var("getBytesTotal"); a.push_i32(0); a.push_str("getBytesTotal");
        a.op(0x3D); a.assert_eq_i32(100);

        a.pass_and_stop();

        g_text_draw_calls = 0;
        g_polygon_draw_calls = 0;
        g_last_text.clear();
        if (!write_bc_timeline("test-timeline-v4-missing-apis.bin", a.b) ||
            f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v4-missing-apis.bin") != 0) return 30;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x222222FF) {
            fprintf(stderr, "Missing APIs test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 31;
        }
        const std::string compat = f3d_compat_report();
        if (compat.find("new ContextMenu()") != std::string::npos ||
            compat.find("appel sur undefined/null : .hideBuiltInItems()") !=
                std::string::npos ||
            compat.find("fonction globale : getBytesLoaded()") != std::string::npos ||
            compat.find("fonction globale : getBytesTotal()") != std::string::npos) return 33;
        if (g_text_draw_calls < 1 || g_last_text != "Hello3DS" || g_polygon_draw_calls < 1 ||
            !g_last_text_draw.bold || !g_last_text_draw.italic || !g_last_text_draw.underline ||
            !g_last_text_draw.font_face || strcmp(g_last_text_draw.font_face, "Arial") != 0) {
            fprintf(stderr, "Render check failed: text_calls=%d last_text=%s poly_calls=%d\n",
                    g_text_draw_calls, g_last_text.c_str(), g_polygon_draw_calls);
            return 32;
        }
    }

    // A preconverted movie in romfs:/movies is synchronously attached to a clip.
    {
        std::error_code fs_error;
        const std::string unique = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const std::filesystem::path romfs_root =
            std::filesystem::temp_directory_path() /
            ("flash3ds-dynamic-movie-" + unique);
        const std::filesystem::path movie_dir = romfs_root / "movies" / "clip";
        std::filesystem::path source_timeline =
            std::filesystem::current_path() / ".." / ".." / ".." / "games" /
            "test-rectangle" / "romfs" / "timeline.bin";
        if (!std::filesystem::exists(source_timeline, fs_error)) {
            source_timeline =
                std::filesystem::current_path() / ".." / ".." / ".." / "dist" /
                "test-rectangle" / "pc" / "romfs" / "timeline.bin";
        }
        std::filesystem::create_directories(movie_dir, fs_error);
        if (fs_error) return 52;
        std::filesystem::copy_file(
            source_timeline, movie_dir / "timeline.bin",
            std::filesystem::copy_options::overwrite_existing, fs_error);
        if (fs_error) {
            std::filesystem::remove_all(romfs_root, fs_error);
            return 53;
        }
        g_test_romfs_root = romfs_root.string();

        BcAsm a;
        a.push_str("mc");
        a.push_i32(2); a.push_str("target"); a.push_i32(2);
        a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x1D);
        a.get_var("mc"); a.push_str("clip"); a.push_i32(2);
        a.push_str("loadMovie"); a.op(0x3D); a.op(0x17);
        a.get_var("mc"); a.push_str("_totalframes"); a.op(0x4E);
        a.assert_eq_i32(1);
        a.push_str("loader"); a.push_i32(0); a.push_str("MovieClipLoader"); a.op(0x40); a.op(0x1D);
        a.push_str("listener"); a.push_i32(0); a.push_str("Object"); a.op(0x40); a.op(0x1D);
        a.define_function("loaderComplete", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 11, 0, 0, 'c', 'o', 'm', 'p', 'l', 'e', 't', 'e', 'd', 0,
            0x96, 2, 0, 5, 1, 0x4F, 0x00
        });
        a.define_function("loaderInit", {}, {
            0x96, 6, 0, 0, 't', 'h', 'i', 's', 0, 0x1C,
            0x96, 13, 0, 0, 'i', 'n', 'i', 't', 'i', 'a', 'l', 'i', 'z', 'e', 'd', 0,
            0x96, 2, 0, 5, 1, 0x4F, 0x00
        });
        a.get_var("listener"); a.push_str("onLoadComplete"); a.get_var("loaderComplete"); a.op(0x4F);
        a.get_var("listener"); a.push_str("onLoadInit"); a.get_var("loaderInit"); a.op(0x4F);
        a.get_var("listener"); a.push_i32(1); a.get_var("loader"); a.push_str("addListener");
        a.op(0x52); a.op(0x17);
        a.get_var("mc"); a.push_str("clip"); a.push_i32(2);
        a.get_var("loader"); a.push_str("loadClip"); a.op(0x52); a.assert_eq_i32(1);
        a.get_var("listener"); a.push_str("completed"); a.op(0x4E); a.assert_eq_i32(1);
        a.get_var("listener"); a.push_str("initialized"); a.op(0x4E); a.assert_eq_i32(1);
        a.pass_and_stop();

        g_draw_calls = 0;
        bool dynamic_load_ok = write_bc_timeline("test-timeline-local-load.bin", a.b) &&
                               f3d_init(&config) == 0 &&
                               f3d_load_movie("test-timeline-local-load.bin") == 0;
        if (dynamic_load_ok) {
            f3d_set_hooks(&hooks);
            dynamic_load_ok = f3d_run() == 0 && g_draw_calls == 1 &&
                              g_last_rect.color == 0xFF0000FF;
        }
        g_test_romfs_root.clear();
        std::filesystem::remove_all(romfs_root, fs_error);
        if (!dynamic_load_ok) {
            fprintf(stderr, "Local F3DT load failed: draws=%d color=%08X error=%s\n",
                    g_draw_calls, g_last_rect.color, f3d_last_error());
            return 54;
        }
    }

    // A v15 timeline carries the source SWF version used to decode legacy strings.
    {
        BcAsm a;
        a.push_str("\xE9"); a.push_str("legacyText"); a.op(0x1D);
        a.get_var("legacyText"); a.assert_eq_str("\xC3\xA9");
        a.pass_and_stop();

        if (!write_bc_timeline("test-timeline-v15-legacy-string.bin", a.b, 15, 5) ||
            f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v15-legacy-string.bin") != 0) return 47;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x222222FF) {
            fprintf(stderr, "Legacy SWF string test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 48;
        }
    }

    // F3DT v16 extends interactive placements with ClipDepth metadata.
    {
        BcAsm a;
        a.pass_and_stop();
        g_draw_calls = 0;
        g_clip_apply_calls = 0;
        g_clip_was_enabled = false;
        if (!write_bc_timeline("test-timeline-v16.bin", a.b, 16, 10, true) ||
            f3d_init(&config) != 0 || f3d_load_movie("test-timeline-v16.bin") != 0 ||
            f3d_run() != 0 || g_draw_calls != 1 || !g_clip_was_enabled ||
            g_clip_x != 0 || g_clip_y != 0 || g_clip_w != 10 || g_clip_h != 10) {
            fprintf(stderr, "ClipDepth runtime mask failed: draws=%d clip=%d,%d %dx%d enabled=%d calls=%d err=%s\n",
                    g_draw_calls, g_clip_x, g_clip_y, g_clip_w, g_clip_h,
                    g_clip_was_enabled, g_clip_apply_calls, f3d_last_error());
            return 53;
        }
    }

    // Clicking an editable v14 field should accept and render the entered name.
    {
        BcAsm a;
        a.pass_and_stop();
        g_drawn_texts.clear();
        g_test_text_input_value = "PlayerOne";
        g_test_text_input_poll_count = 0;
        g_test_text_input_calls = 0;
        g_test_text_input_playback = true;
        const bool editable_timeline_loaded = write_bc_timeline(
                                                  "test-timeline-v16-edit-text.bin", a.b,
                                                  16, 10, false, false, true) &&
                                              f3d_init(&config) == 0 &&
                                              f3d_load_movie(
                                                  "test-timeline-v16-edit-text.bin") == 0;
        if (editable_timeline_loaded) {
            f3d_set_hooks(&hooks);
        }
        const int run_result = editable_timeline_loaded ? f3d_run() : -1;
        g_test_text_input_playback = false;
        if (!editable_timeline_loaded || run_result != 0 || g_test_text_input_calls != 1 ||
            std::find(g_drawn_texts.begin(), g_drawn_texts.end(), "PlayerOne") ==
                g_drawn_texts.end()) {
            fprintf(stderr, "Editable text input failed: loaded=%d run=%d calls=%d err=%s\n",
                    editable_timeline_loaded, run_result, g_test_text_input_calls,
                    f3d_last_error());
            return 57;
        }
    }

    // MovieClip ClipActions on v14 placements should receive pointer presses.
    {
        BcAsm a;
        a.pass_and_stop();
        const bool clip_action_timeline_loaded = write_bc_timeline(
                                                    "test-timeline-v17-clip-action.bin",
                                                    a.b, 17, 10, false, false, false, true) &&
                                                f3d_init(&config) == 0 &&
                                                f3d_load_movie(
                                                    "test-timeline-v17-clip-action.bin") == 0;
        if (clip_action_timeline_loaded) f3d_set_hooks(&hooks);
        const int run_result = clip_action_timeline_loaded ? f3d_run() : -1;
        const char *compat_report = f3d_compat_report();
        if (!clip_action_timeline_loaded || run_result != 0 ||
            !strstr(compat_report, "fonction globale : probe()")) {
            fprintf(stderr, "v14 MovieClip press action failed: loaded=%d run=%d report=%s err=%s\n",
                    clip_action_timeline_loaded, run_result, compat_report, f3d_last_error());
            return 58;
        }
    }

    // F3DT v17 carries the SWF font family and paragraph leading.
    {
        BcAsm a;
        a.pass_and_stop();
        g_drawn_texts.clear();
        g_test_text_input_value = "PlayerOne";
        g_test_text_input_poll_count = 0;
        g_test_text_input_calls = 0;
        g_test_text_input_playback = true;
        const bool text_style_loaded = write_bc_timeline(
                                           "test-timeline-v17-edit-text.bin", a.b,
                                           17, 10, false, false, true) &&
                                       f3d_init(&config) == 0 &&
                                       f3d_load_movie("test-timeline-v17-edit-text.bin") == 0;
        if (text_style_loaded) f3d_set_hooks(&hooks);
        const int run_result = text_style_loaded ? f3d_run() : -1;
        g_test_text_input_playback = false;
        if (!text_style_loaded || run_result != 0 || g_test_text_input_calls != 1 ||
            g_last_text_font != "Custom Family" || g_last_text_leading != 3.5f ||
            std::find(g_drawn_texts.begin(), g_drawn_texts.end(), "PlayerOne") ==
                g_drawn_texts.end()) {
            fprintf(stderr, "F3DT v17 text style failed: loaded=%d run=%d calls=%d font=%s leading=%.2f err=%s\n",
                    text_style_loaded, run_result, g_test_text_input_calls,
                    g_last_text_font.c_str(), g_last_text_leading, f3d_last_error());
            return 58;
        }
    }

    // Signed depths determine painter order even when instances are created
    // in the opposite order.
    {
        BcAsm a;
        a.push_str("high");
        a.push_i32(20); a.push_i32(100); a.push_i32(10); a.push_i32(10);
        a.push_i32(10); a.push_str("high");
        a.push_i32(6); a.get_var("_root"); a.push_str("createTextField");
        a.op(0x52); a.op(0x1D);
        a.get_var("high"); a.push_str("text"); a.push_str("HIGH"); a.op(0x4F);

        a.push_str("low");
        a.push_i32(20); a.push_i32(100); a.push_i32(10); a.push_i32(10);
        a.push_i32(-1); a.push_str("low");
        a.push_i32(6); a.get_var("_root"); a.push_str("createTextField");
        a.op(0x52); a.op(0x1D);
        a.get_var("low"); a.push_str("text"); a.push_str("LOW"); a.op(0x4F);
        a.pass_and_stop();

        g_drawn_texts.clear();
        if (!write_bc_timeline("test-timeline-v15-z-order.bin", a.b, 15) ||
            f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v15-z-order.bin") != 0) return 50;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_drawn_texts.size() != 2 ||
            g_drawn_texts[0] != "LOW" || g_drawn_texts[1] != "HIGH") {
            fprintf(stderr, "Signed depth order failed: draws=%zu [%s, %s] err=%s\n",
                    g_drawn_texts.size(),
                    g_drawn_texts.empty() ? "" : g_drawn_texts[0].c_str(),
                    g_drawn_texts.size() < 2 ? "" : g_drawn_texts[1].c_str(),
                    f3d_last_error());
            return 51;
        }
    }

    // A press and release received in one poll still constitutes a click.
    {
        F3DPlatformInput input = {};
        input.pointer_pressed = true;
        if (!f3d_pointer_released(false, input)) {
            fprintf(stderr, "Same-poll pointer release was not detected\n");
            return 55;
        }

        input.pointer_down = true;
        if (f3d_pointer_released(false, input)) {
            fprintf(stderr, "Held pointer was incorrectly treated as released\n");
            return 56;
        }

        input.pointer_pressed = false;
        input.pointer_down = false;
        if (!f3d_pointer_released(true, input) ||
            f3d_pointer_released(false, input)) {
            fprintf(stderr, "Pointer release transition was not detected correctly\n");
            return 57;
        }
    }

    // Multiple held keys must survive a single platform poll.
    {
        BcAsm a;
        a.push_i32('A'); a.push_i32(1); a.get_var("Key");
        a.push_str("isDown"); a.op(0x52); a.assert_eq_i32(1);
        a.push_i32('B'); a.push_i32(1); a.get_var("Key");
        a.push_str("isDown"); a.op(0x52); a.assert_eq_i32(1);
        a.pass_and_stop();

        memset(g_test_key_down, 0, sizeof(g_test_key_down));
        memset(g_test_key_pressed, 0, sizeof(g_test_key_pressed));
        memset(g_test_key_released, 0, sizeof(g_test_key_released));
        g_test_key_down['A'] = g_test_key_down['B'] = 1;
        g_test_key_pressed['A'] = g_test_key_pressed['B'] = 1;
        if (!write_bc_timeline("test-timeline-multiple-keys.bin", a.b) ||
            f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-multiple-keys.bin") != 0) return 49;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x222222FF) return 50;
        memset(g_test_key_down, 0, sizeof(g_test_key_down));
        memset(g_test_key_pressed, 0, sizeof(g_test_key_pressed));
        memset(g_test_key_released, 0, sizeof(g_test_key_released));
    }

    if (!write_garbage_collection_timeline("test-timeline-gc.bin") ||
        f3d_init(&config) != 0 ||
        f3d_load_movie("test-timeline-gc.bin") != 0) return 59;
    g_headless_poll_count = 0;
    g_headless_poll_limit = 3;
    g_headless_playback = true;
    const int garbage_collection_result = f3d_run();
    g_headless_playback = false;
    remove("test-timeline-gc.bin");
    if (garbage_collection_result != 0) {
        fprintf(stderr, "AVM1 garbage collection failed: %s\n", f3d_last_error());
        return 59;
    }

    // Test 31: Missing opcodes (0x8F Try, 0x2B CastOp, 0x2C ImplementsOp, 0x24 CloneSprite,
    //          0x13 StringEquals, 0x15 StringExtract, 0x31/0x35/0x36/0x37 MB string ops,
    //          0x8A WaitForFrame, 0x8D WaitForFrame2, 0x9E Call, 0x2D FSCommand2)
    {
        BcAsm a;
        // Previously omitted valid AVM1 actions: ToggleQuality, Less,
        // TargetPath and StrictMode.
        a.op(0x08); // backend quality is fixed; consume as a defined no-op
        a.push_i32(2); a.push_i32(3); a.op(0x0F); a.assert_eq_i32(1);
        a.get_var("_root"); a.op(0x45); a.assert_eq_str("/_level0");
        a.b.push_back(0x89); a.b.push_back(1); a.b.push_back(0); a.b.push_back(1);
        a.b.insert(a.b.end(), {0x83, 4, 0, 'u', 0, 't', 0}); // GetURL is safely suppressed
        a.push_str("url"); a.push_str("_root");
        a.b.insert(a.b.end(), {0x9A, 1, 0, 0}); // GetURL2 without external navigation

        // 1) 0x13 StringEquals
        a.push_str("abc"); a.push_str("abc"); a.op(0x13); a.assert_eq_i32(1);
        a.push_str("abc"); a.push_str("xyz"); a.op(0x13); a.assert_eq_i32(0);

        // 2) 0x15 StringExtract (1-based index): substring("HelloWorld", 6, 5) == "World"
        a.push_str("HelloWorld"); a.push_i32(6); a.push_i32(5); a.op(0x15);
        a.assert_eq_str("World");

        // 3) 0x31 / 0x35 / 0x36 / 0x37 (UTF-8 multibyte ops with "h\xC3\xA9llo")
        a.push_str("h\xC3\xA9llo"); a.op(0x31); a.assert_eq_i32(5);
        a.push_str("h\xC3\xA9llo"); a.push_i32(2); a.push_i32(2); a.op(0x35);
        a.assert_eq_str("\xC3\xA9l");
        a.push_str("\xC3\xA9"); a.op(0x36); a.assert_eq_i32(233);
        a.push_i32(233); a.op(0x37); a.assert_eq_str("\xC3\xA9");

        // 4) 0x8A WaitForFrame (3 bytes: frame=1, skip=1) & 0x8D WaitForFrame2 (1 byte: skip=1)
        a.b.push_back(0x8A); a.b.push_back(3); a.b.push_back(0);
        a.b.push_back(1); a.b.push_back(0); a.b.push_back(1);
        a.push_i32(1);
        a.b.push_back(0x8D); a.b.push_back(1); a.b.push_back(0); a.b.push_back(1);

        // 5) 0x2D FSCommand2: GetDevice == "Nintendo3DS", GetBatteryLevel == 100
        a.push_str("GetDevice"); a.push_i32(0); a.op(0x2D); a.assert_eq_str("Nintendo3DS");
        a.push_str("GetBatteryLevel"); a.push_i32(0); a.op(0x2D); a.assert_eq_i32(100);

        // 6) 0x2C ImplementsOp + 0x2B CastOp:
        // function MyCtor() {} ; function MyIface() {} ; ImplementsOp(MyCtor, [MyIface])
        auto emit_empty_fn = [&](const char *name) {
            a.b.push_back(0x9B);
            uint16_t hdr = (uint16_t)(strlen(name) + 1 + 2 + 2);
            a.b.push_back((uint8_t)hdr); a.b.push_back((uint8_t)(hdr >> 8));
            while (*name) a.b.push_back((uint8_t)*name++); a.b.push_back(0);
            a.b.push_back(0); a.b.push_back(0); // 0 params
            a.b.push_back(1); a.b.push_back(0); // code_size = 1
            a.b.push_back(0x00); // End
        };
        emit_empty_fn("MyCtor");
        emit_empty_fn("MyIface");
        a.get_var("MyIface"); a.push_i32(1); a.get_var("MyCtor"); a.op(0x2C); // ImplementsOp
        a.push_str("inst"); a.push_i32(0); a.push_str("MyCtor"); a.op(0x40); a.op(0x1D);
        // CastOp(inst, MyIface) != null -> == inst
        a.get_var("MyIface"); a.get_var("inst"); a.op(0x2B);
        a.get_var("inst"); a.op(0x49); a.assert_eq_i32(1);
        // CastOp(inst, Error) == null
        a.get_var("Error"); a.get_var("inst"); a.op(0x2B);
        a.b.push_back(0x96); a.b.push_back(1); a.b.push_back(0); a.b.push_back(2); // push null
        a.op(0x49); a.assert_eq_i32(1);

        // 7) 0x8F Try (try { throw "err"; } catch (ex) { res = ex; } finally { fin = 99; })
        {
            BcAsm t, c, f;
            t.push_str("err"); t.op(0x2A); // Throw "err"
            c.push_str("res"); c.get_var("ex"); c.op(0x1D);
            f.push_str("fin"); f.push_i32(99); f.op(0x1D);

            a.b.push_back(0x8F);
            uint16_t hdr_len = (uint16_t)(7 + 3); // flags(1)+sizes(6)+"ex\0"(3)
            a.b.push_back((uint8_t)hdr_len); a.b.push_back((uint8_t)(hdr_len >> 8));
            a.b.push_back(0x03); // has_catch | has_finally
            a.b.push_back((uint8_t)t.b.size()); a.b.push_back((uint8_t)(t.b.size() >> 8));
            a.b.push_back((uint8_t)c.b.size()); a.b.push_back((uint8_t)(c.b.size() >> 8));
            a.b.push_back((uint8_t)f.b.size()); a.b.push_back((uint8_t)(f.b.size() >> 8));
            a.b.push_back('e'); a.b.push_back('x'); a.b.push_back(0);
            a.b.insert(a.b.end(), t.b.begin(), t.b.end());
            a.b.insert(a.b.end(), c.b.begin(), c.b.end());
            a.b.insert(a.b.end(), f.b.begin(), f.b.end());
        }
        a.get_var("res"); a.assert_eq_str("err");
        a.get_var("fin"); a.assert_eq_i32(99);

        // 8) 0x24 CloneSprite (executes cleanly)
        a.push_str("_root"); a.push_str("dup"); a.push_i32(5); a.op(0x24);

        // 9) 0x9E Call (call Frame 2 which sets called_ok = 77)
        a.push_i32(2); a.b.push_back(0x9E); a.b.push_back(0); a.b.push_back(0);
        a.get_var("called_ok"); a.assert_eq_i32(77);

        a.pass_and_stop();

        // Build 2-frame timeline where Frame 2 sets called_ok = 77 and stops.
        BcAsm f2;
        f2.push_str("called_ok"); f2.push_i32(77); f2.op(0x1D); f2.op(0x07); f2.op(0x00);
        FILE *file = fopen("test-timeline-v4-opcodes.bin", "wb");
        if (!file) return 33;
        const uint8_t magic[] = {'F', '3', 'D', 'T'};
        const uint8_t exec = 1;
        bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
                  write_u16(file, 4) && write_u16(file, 640) && write_u16(file, 480) &&
                  write_u16(file, 30) && write_u16(file, 1) && write_u32(file, 2);
        ok = ok && write_u32(file, 0x111111FF) && write_u16(file, 0) && write_u16(file, 1) &&
             fwrite(&exec, 1, 1, file) == 1 && write_u32(file, (uint32_t)a.b.size()) &&
             fwrite(a.b.data(), 1, a.b.size(), file) == a.b.size() && write_u16(file, 0);
        ok = ok && write_u32(file, 0x222222FF) && write_u16(file, 0) && write_u16(file, 1) &&
             fwrite(&exec, 1, 1, file) == 1 && write_u32(file, (uint32_t)f2.b.size()) &&
             fwrite(f2.b.data(), 1, f2.b.size(), file) == f2.b.size() && write_u16(file, 0);
        if (fclose(file) != 0) ok = false;
        if (!ok || f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v4-opcodes.bin") != 0) return 34;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x222222FF) {
            fprintf(stderr, "Missing opcodes test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 35;
        }
    }

    // Test MovieClip default properties, rotated localToGlobal/globalToLocal, setMask, and _levelN.
    {
        BcAsm a;
        // _root.createEmptyMovieClip("box", 10)
        a.push_i32(10); a.push_str("box"); a.push_i32(2); a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        // _root.createEmptyMovieClip("msk", 11)
        a.push_i32(11); a.push_str("msk"); a.push_i32(2); a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        // Check defaults on box
        a.get_var("box"); a.push_str("cacheAsBitmap"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("box"); a.push_str("enabled"); a.op(0x4E); a.assert_eq_i32(1);
        a.get_var("box"); a.push_str("useHandCursor"); a.op(0x4E); a.assert_eq_i32(1);
        a.get_var("box"); a.push_str("blendMode"); a.op(0x4E); a.assert_eq_str("normal");
        // box._x = 100; box._y = 50; box._rotation = 90;
        a.get_var("box"); a.push_str("_x"); a.push_i32(100); a.op(0x4F);
        a.get_var("box"); a.push_str("_y"); a.push_i32(50); a.op(0x4F);
        a.get_var("box"); a.push_str("_rotation"); a.push_i32(90); a.op(0x4F);
        // pt = {x: 10, y: 0}; box.localToGlobal(pt);
        a.push_str("pt"); a.push_str("x"); a.push_i32(10); a.push_str("y"); a.push_i32(0); a.push_i32(2); a.op(0x43); a.op(0x1D);
        a.get_var("pt"); a.push_i32(1); a.get_var("box"); a.push_str("localToGlobal"); a.op(0x52); a.op(0x17);
        a.get_var("pt"); a.push_str("x"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(100);
        a.get_var("pt"); a.push_str("y"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(60);
        // box.globalToLocal(pt); -> (10, 0)
        a.get_var("pt"); a.push_i32(1); a.get_var("box"); a.push_str("globalToLocal"); a.op(0x52); a.op(0x17);
        a.get_var("pt"); a.push_str("x"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(10);
        a.get_var("pt"); a.push_str("y"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(0);
        // box.setMask(msk); box.setMask(null);
        a.get_var("msk"); a.push_i32(1); a.get_var("box"); a.push_str("setMask"); a.op(0x52); a.op(0x17);
        a.b.push_back(0x96); a.b.push_back(1); a.b.push_back(0); a.b.push_back(2); // null
        a.push_i32(1); a.get_var("box"); a.push_str("setMask"); a.op(0x52); a.op(0x17);
        // box.getRect(_root)
        a.get_var("_root"); a.push_i32(1); a.get_var("box"); a.push_str("getRect"); a.op(0x52); a.op(0x17);
        // box.filters.length == 0
        a.get_var("box"); a.push_str("filters"); a.op(0x4E); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(0);
        // Array.prototype.customTag = 77; [1].customTag == 77
        a.get_var("Array"); a.push_str("prototype"); a.op(0x4E); a.push_str("customTag"); a.push_i32(77); a.op(0x4F);
        a.push_i32(1); a.push_i32(1); a.op(0x42); a.push_str("customTag"); a.op(0x4E); a.assert_eq_i32(77);
        // MovieClip.prototype.mcTag = 88; box.mcTag == 88
        a.get_var("MovieClip"); a.push_str("prototype"); a.op(0x4E); a.push_str("mcTag"); a.push_i32(88); a.op(0x4F);
        a.get_var("box"); a.push_str("mcTag"); a.op(0x4E); a.assert_eq_i32(88);
        // Mouse.hide() == 0; Mouse.show() == 1
        a.push_i32(0); a.get_var("Mouse"); a.push_str("hide"); a.op(0x52); a.assert_eq_i32(0);
        a.push_i32(0); a.get_var("Mouse"); a.push_str("show"); a.op(0x52); a.assert_eq_i32(1);
        // box.startDrag(true); box.stopDrag()
        a.push_i32(1); a.push_i32(1); a.get_var("box"); a.push_str("startDrag"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("box"); a.push_str("stopDrag"); a.op(0x52); a.op(0x17);
        // unloadMovieNum(1)
        a.push_i32(1); a.push_i32(1); a.push_str("unloadMovieNum"); a.op(0x3D); a.op(0x17);
        a.pass_and_stop();

        FILE *file = fopen("test-timeline-v4-mc-apis.bin", "wb");
        if (!file) return 36;
        const uint8_t magic[] = {'F', '3', 'D', 'T'};
        const uint8_t exec = 1;
        bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
                  write_u16(file, 4) && write_u16(file, 640) && write_u16(file, 480) &&
                  write_u16(file, 30) && write_u16(file, 1) && write_u32(file, 1) &&
                  write_u32(file, 0x333333FF) && write_u16(file, 0) && write_u16(file, 1) &&
                  fwrite(&exec, 1, 1, file) == 1 && write_u32(file, (uint32_t)a.b.size()) &&
                  fwrite(a.b.data(), 1, a.b.size(), file) == a.b.size() && write_u16(file, 0);
        if (fclose(file) != 0) ok = false;
        if (!ok || f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v4-mc-apis.bin") != 0) return 37;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x333333FF) {
            fprintf(stderr, "MovieClip APIs test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 38;
        }
    }

    // Test AS1/AS2 completeness: typeof(null), Date setters/UTC, flash.* packages,
    // ContextMenuItem/Transform constructors, AS1 global functions, and constructor return values.
    {
        BcAsm a;
        // typeof(null) == "null"
        a.b.push_back(0x96); a.b.push_back(1); a.b.push_back(0); a.b.push_back(2); // null
        a.op(0x44);
        a.assert_eq_str("null");

        // chr(65) == "A", ord("A") == 65, length("hello") == 5, substring("HelloWorld", 6, 5) == "World"
        a.push_i32(65); a.push_i32(1); a.push_str("chr"); a.op(0x3D); a.assert_eq_str("A");
        a.push_str("A"); a.push_i32(1); a.push_str("ord"); a.op(0x3D); a.assert_eq_i32(65);
        a.push_str("hello"); a.push_i32(1); a.push_str("length"); a.op(0x3D); a.assert_eq_i32(5);
        a.push_i32(5); a.push_i32(6); a.push_str("HelloWorld"); a.push_i32(3); a.push_str("substring"); a.op(0x3D); a.assert_eq_str("World");

        // targetPath(_root) == "_level0"
        a.get_var("_root"); a.push_i32(1); a.push_str("targetPath"); a.op(0x3D); a.assert_eq_str("_level0");

        // Date.UTC(2020, 0, 1, 0, 0, 0, 0) == 1577836800000
        a.push_i32(0); a.push_i32(0); a.push_i32(0); a.push_i32(0); a.push_i32(1); a.push_i32(0); a.push_i32(2020);
        a.push_i32(7); a.get_var("Date"); a.push_str("UTC"); a.op(0x52);
        a.push_str("d"); a.push_i32(0); a.push_i32(1); a.push_str("Date"); a.op(0x40); a.op(0x1D);
        // d.setTime(0); d.setUTCFullYear(2020, 0, 1); d.setUTCHours(12, 30, 45, 500);
        a.push_i32(0); a.push_i32(1); a.get_var("d"); a.push_str("setTime"); a.op(0x52); a.op(0x17);
        a.push_i32(1); a.push_i32(0); a.push_i32(2020); a.push_i32(3); a.get_var("d"); a.push_str("setUTCFullYear"); a.op(0x52); a.op(0x17);
        a.push_i32(500); a.push_i32(45); a.push_i32(30); a.push_i32(12); a.push_i32(4); a.get_var("d"); a.push_str("setUTCHours"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCFullYear"); a.op(0x52); a.assert_eq_i32(2020);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCMonth"); a.op(0x52); a.assert_eq_i32(0);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCDate"); a.op(0x52); a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCHours"); a.op(0x52); a.assert_eq_i32(12);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCMinutes"); a.op(0x52); a.assert_eq_i32(30);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCSeconds"); a.op(0x52); a.assert_eq_i32(45);
        a.push_i32(0); a.get_var("d"); a.push_str("getUTCMilliseconds"); a.op(0x52); a.assert_eq_i32(500);
        // d.getYear() == 120; d.toUTCString() returns non-empty string
        a.push_i32(0); a.get_var("d"); a.push_str("getYear"); a.op(0x52); a.assert_eq_i32(120);
        a.push_i32(0); a.get_var("d"); a.push_str("toUTCString"); a.op(0x52); a.op(0x44); a.assert_eq_str("string");
        // Verify Date.UTC result matches d.setUTCHours(0,0,0,0)
        a.push_i32(0); a.push_i32(0); a.push_i32(0); a.push_i32(0); a.push_i32(4); a.get_var("d"); a.push_str("setUTCHours"); a.op(0x52);
        a.op(0x49); a.assert_eq_i32(1);

        // flash.filters.BlurFilter, flash.external.ExternalInterface, flash.geom.Transform exist
        a.get_var("flash"); a.push_str("filters"); a.op(0x4E); a.push_str("BlurFilter"); a.op(0x4E); a.op(0x44); a.assert_eq_str("object");
        a.get_var("flash"); a.push_str("external"); a.op(0x4E); a.push_str("ExternalInterface"); a.op(0x4E); a.push_str("available"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("flash"); a.push_str("geom"); a.op(0x4E); a.push_str("Transform"); a.op(0x4E); a.op(0x44); a.assert_eq_str("object");

        // System.IME, System.useCodepage, System.exactSettings, flash.system
        a.get_var("System"); a.push_str("useCodepage"); a.op(0x4E); a.assert_eq_i32(0);
        a.get_var("System"); a.push_str("exactSettings"); a.op(0x4E); a.assert_eq_i32(1);
        a.get_var("System"); a.push_str("IME"); a.op(0x4E); a.push_str("ALPHANUMERIC_FULL"); a.op(0x4E); a.assert_eq_str("ALPHANUMERIC_FULL");
        a.push_i32(0); a.get_var("IME"); a.push_str("getEnabled"); a.op(0x52); a.assert_eq_i32(0);
        a.push_bool(true); a.push_i32(1); a.get_var("IME"); a.push_str("setEnabled"); a.op(0x52); a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("IME"); a.push_str("getEnabled"); a.op(0x52); a.assert_eq_i32(1);
        a.push_str("JAPANESE_HIRAGANA"); a.push_i32(1); a.get_var("IME"); a.push_str("setConversionMode"); a.op(0x52); a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("IME"); a.push_str("getConversionMode"); a.op(0x52); a.assert_eq_str("JAPANESE_HIRAGANA");
        a.get_var("flash"); a.push_str("system"); a.op(0x4E); a.push_str("IME"); a.op(0x4E); a.op(0x44); a.assert_eq_str("object");

        // Camera & Microphone stubs
        a.push_i32(0); a.get_var("Camera"); a.push_str("get"); a.op(0x52); a.op(0x44); a.assert_eq_str("null");
        a.get_var("Camera"); a.push_str("names"); a.op(0x4E); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(0);
        a.push_i32(0); a.get_var("Microphone"); a.push_str("get"); a.op(0x52); a.op(0x44); a.assert_eq_str("null");
        a.get_var("Microphone"); a.push_str("names"); a.op(0x4E); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(0);

        // StyleSheet (global & flash.text.StyleSheet)
        a.get_var("flash"); a.push_str("text"); a.op(0x4E); a.push_str("StyleSheet"); a.op(0x4E); a.op(0x44); a.assert_eq_str("object");
        a.push_str("ss"); a.push_i32(0); a.push_str("StyleSheet"); a.op(0x40); a.op(0x1D);
        a.push_str("color"); a.push_str("#FF0000"); a.push_i32(1); a.op(0x43); a.push_str("body"); a.push_i32(2); a.get_var("ss"); a.push_str("setStyle"); a.op(0x52); a.op(0x17);
        a.push_str("body"); a.push_i32(1); a.get_var("ss"); a.push_str("getStyle"); a.op(0x52); a.push_str("color"); a.op(0x4E); a.assert_eq_str("#FF0000");
        a.push_i32(0); a.get_var("ss"); a.push_str("getStyleNames"); a.op(0x52); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(1);
        a.push_i32(0); a.get_var("ss"); a.push_str("clear"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("ss"); a.push_str("getStyleNames"); a.op(0x52); a.push_str("length"); a.op(0x4E); a.assert_eq_i32(0);

        // Sound.getBytesLoaded / getBytesTotal / loadSound
        a.push_str("sndTest"); a.push_i32(0); a.push_str("Sound"); a.op(0x40); a.op(0x1D);
        a.push_i32(0); a.get_var("sndTest"); a.push_str("getBytesLoaded"); a.op(0x52); a.assert_eq_i32(0);
        a.push_i32(0); a.get_var("sndTest"); a.push_str("getBytesTotal"); a.op(0x52); a.assert_eq_i32(0);
        a.push_bool(false); a.push_str("missing.mp3"); a.push_i32(2); a.get_var("sndTest"); a.push_str("loadSound"); a.op(0x52); a.op(0x17);

        // ContextMenuItem constructor & copy()
        a.push_str("cmi"); a.push_i32(1); a.push_str("Play"); a.push_i32(2); a.push_str("ContextMenuItem"); a.op(0x40); a.op(0x1D);
        a.get_var("cmi"); a.push_str("caption"); a.op(0x4E); a.assert_eq_str("Play");
        a.push_i32(0); a.get_var("cmi"); a.push_str("copy"); a.op(0x52); a.push_str("caption"); a.op(0x4E); a.assert_eq_str("Play");

        // Transform constructor with MovieClip
        a.push_str("tr"); a.get_var("_root"); a.push_i32(1); a.push_str("Transform"); a.op(0x40); a.op(0x1D);
        a.get_var("tr"); a.push_str("matrix"); a.op(0x4E); a.op(0x44); a.assert_eq_str("object");

        // print/printAsBitmap/showRedrawRegions no-ops
        a.push_i32(0); a.push_str("showRedrawRegions"); a.op(0x3D); a.op(0x17);
        a.push_i32(0); a.push_str("print"); a.op(0x3D); a.op(0x17);

        // User constructor returning explicit object
        {
            std::vector<uint8_t> body;
            // return {tag: 42};
            auto push_s = [&](const char *s) {
                size_t len = strlen(s) + 1;
                body.push_back(0x96);
                body.push_back((uint8_t)(len + 1));
                body.push_back(0);
                body.push_back(0);
                body.insert(body.end(), s, s + len);
            };
            auto push_i = [&](int32_t v) {
                body.push_back(0x96);
                body.push_back(5);
                body.push_back(0);
                body.push_back(7);
                for (int i = 0; i < 4; ++i) body.push_back((uint8_t)((v >> (8 * i)) & 0xFF));
            };
            push_s("tag");
            push_i(42);
            push_i(1);
            body.push_back(0x43); // InitObject
            body.push_back(0x3E); // Return
            const char *fn = "ReturningCtor";
            size_t fn_len = strlen(fn) + 1;
            uint16_t hdr_len = (uint16_t)(fn_len + 2 + 2);
            a.b.push_back(0x9B);
            a.b.push_back((uint8_t)(hdr_len & 0xFF));
            a.b.push_back((uint8_t)(hdr_len >> 8));
            a.b.insert(a.b.end(), fn, fn + fn_len);
            a.b.push_back(0); a.b.push_back(0); // 0 params
            a.b.push_back((uint8_t)(body.size() & 0xFF));
            a.b.push_back((uint8_t)(body.size() >> 8));
            a.b.insert(a.b.end(), body.begin(), body.end());
        }
        a.push_i32(0); a.push_str("ReturningCtor"); a.op(0x40);
        a.push_str("tag"); a.op(0x4E); a.assert_eq_i32(42);

        // Regression: matrix decomposition via clip.transform.matrix for 180-deg rotation
        // must keep positive scale (det > 0) and avoid double-flipping.
        a.push_i32(50); a.push_str("rot180"); a.push_i32(2); a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        a.get_var("rot180"); a.push_str("_rotation"); a.push_i32(180); a.op(0x4F);
        a.push_i32(0); a.push_i32(1); a.get_var("rot180"); a.push_str("beginFill"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(0); a.push_i32(2); a.get_var("rot180"); a.push_str("moveTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(40); a.push_i32(2); a.get_var("rot180"); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(40); a.push_i32(40); a.push_i32(2); a.get_var("rot180"); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(40); a.push_i32(0); a.push_i32(2); a.get_var("rot180"); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("rot180"); a.push_str("endFill"); a.op(0x52); a.op(0x17);
        a.get_var("rot180"); a.push_str("_xscale"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(100);
        a.get_var("rot180"); a.push_str("_yscale"); a.op(0x4E); a.push_i32(1); a.get_var("Math"); a.push_str("round"); a.op(0x52); a.assert_eq_i32(100);

        // Regression: hitTest(x, y, true) respects setMask() and parent _visible=false
        a.push_i32(51); a.push_str("host"); a.push_i32(2); a.get_var("_root"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        a.push_i32(1); a.push_str("target"); a.push_i32(2); a.get_var("host"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        a.push_i32(2); a.push_str("maskClip"); a.push_i32(2); a.get_var("host"); a.push_str("createEmptyMovieClip"); a.op(0x52); a.op(0x17);
        // target covers (0,0)-(100,100)
        a.push_i32(0xFF0000); a.push_i32(1); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("beginFill"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(0); a.push_i32(2); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("moveTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(100); a.push_i32(2); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(100); a.push_i32(100); a.push_i32(2); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(100); a.push_i32(0); a.push_i32(2); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("endFill"); a.op(0x52); a.op(0x17);
        // mask covers (0,0)-(50,50)
        a.push_i32(0x00FF00); a.push_i32(1); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("beginFill"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(0); a.push_i32(2); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("moveTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.push_i32(50); a.push_i32(2); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(50); a.push_i32(50); a.push_i32(2); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(50); a.push_i32(0); a.push_i32(2); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("lineTo"); a.op(0x52); a.op(0x17);
        a.push_i32(0); a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_str("endFill"); a.op(0x52); a.op(0x17);
        // host.target.setMask(host.maskClip)
        a.get_var("host"); a.push_str("maskClip"); a.op(0x4E); a.push_i32(1); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("setMask"); a.op(0x52); a.op(0x17);
        // Point (25, 25) is inside mask -> hitTest true; (75, 75) is outside mask -> hitTest false
        a.push_i32(1); a.push_i32(25); a.push_i32(25); a.push_i32(3); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("hitTest"); a.op(0x52); a.assert_eq_i32(1);
        a.push_i32(1); a.push_i32(75); a.push_i32(75); a.push_i32(3); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("hitTest"); a.op(0x52); a.assert_eq_i32(0);
        // With host._visible = false, even (25, 25) is rejected when calling shape hitTest
        a.get_var("host"); a.push_str("_visible"); a.push_bool(false); a.op(0x4F);
        a.push_i32(1); a.push_i32(25); a.push_i32(25); a.push_i32(3); a.get_var("host"); a.push_str("target"); a.op(0x4E); a.push_str("hitTest"); a.op(0x52); a.assert_eq_i32(0);

        a.pass_and_stop();

        FILE *file = fopen("test-timeline-v4-as2-complete.bin", "wb");
        if (!file) return 39;
        const uint8_t magic[] = {'F', '3', 'D', 'T'};
        const uint8_t exec = 1;
        bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
                  write_u16(file, 4) && write_u16(file, 640) && write_u16(file, 480) &&
                  write_u16(file, 30) && write_u16(file, 1) && write_u32(file, 1) &&
                  write_u32(file, 0x444444FF) && write_u16(file, 0) && write_u16(file, 1) &&
                  fwrite(&exec, 1, 1, file) == 1 && write_u32(file, (uint32_t)a.b.size()) &&
                  fwrite(a.b.data(), 1, a.b.size(), file) == a.b.size() && write_u16(file, 0);
        if (fclose(file) != 0) ok = false;
        if (!ok || f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v4-as2-complete.bin") != 0) return 40;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x444444FF) {
            fprintf(stderr, "AS2 completeness test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 41;
        }
    }

    // Regression: ActionGotoFrame (0x81) must stop playback (playing=false)
    // per the SWF specification, preventing multi-frame sprites from looping/strobing.
    {
        FILE *file = fopen("test-timeline-v4-goto-stop.bin", "wb");
        if (!file) return 42;
        const uint8_t magic[] = {'F', '3', 'D', 'T'};
        const uint8_t exec = 1;
        // Frame 0: GotoFrame(1) (0x81 02 00 01 00 00)
        const uint8_t f0[] = {0x81, 0x02, 0x00, 0x01, 0x00, 0x00};
        // Frame 1: no script (if GotoFrame didn't stop, frame would advance to frame 2)
        // Frame 2: Stop + bg stays bad (fail sentinel)
        const uint8_t f2[] = {0x07, 0x00};
        bool ok = fwrite(magic, 1, sizeof(magic), file) == sizeof(magic) &&
                  write_u16(file, 4) && write_u16(file, 640) && write_u16(file, 480) &&
                  write_u16(file, 30) && write_u16(file, 3) && write_u32(file, 3) &&
                  // frame 0
                  write_u32(file, 0x111111FF) &&
                  write_u16(file, 0) && write_u16(file, 1) &&
                  fwrite(&exec, 1, 1, file) == 1 && write_u32(file, sizeof(f0)) &&
                  fwrite(f0, 1, sizeof(f0), file) == sizeof(f0) && write_u16(file, 0) &&
                  // frame 1 (expected resting frame)
                  write_u32(file, 0x22AA44FF) &&
                  write_u16(file, 0) && write_u16(file, 0) && write_u16(file, 0) &&
                  // frame 2 (must NOT be reached)
                  write_u32(file, 0xFF0000FF) &&
                  write_u16(file, 0) && write_u16(file, 1) &&
                  fwrite(&exec, 1, 1, file) == 1 && write_u32(file, sizeof(f2)) &&
                  fwrite(f2, 1, sizeof(f2), file) == sizeof(f2) && write_u16(file, 0);
        if (fclose(file) != 0) ok = false;
        if (!ok || f3d_init(&config) != 0 ||
            f3d_load_movie("test-timeline-v4-goto-stop.bin") != 0) return 43;
        f3d_set_hooks(&hooks);
        if (f3d_run() != 0 || g_last_background != 0x22AA44FF) {
            fprintf(stderr, "ActionGotoFrame stop test failed: bg=%08X err=%s\n",
                    g_last_background, f3d_last_error());
            return 44;
        }
    }

    puts("Flash3DS runtime core tests passed.");
    return 0;
}

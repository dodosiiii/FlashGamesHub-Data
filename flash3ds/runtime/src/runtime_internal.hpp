#ifndef FLASH3DS_RUNTIME_INTERNAL_HPP
#define FLASH3DS_RUNTIME_INTERNAL_HPP

#include "flash3ds.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <utility>
#include <vector>

struct AVM1Program;

enum {
    F3D_SOUND_EVENT_STOP = 1,         // StartSound avec SyncStop
    F3D_SOUND_EVENT_NO_MULTIPLE = 2,  // ne pas relancer un son déjà en cours
    F3D_SOUND_LOOP_FOREVER = 65535
};

struct F3DRect {
    uint16_t depth;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    uint32_t color;
    uint16_t context_id;
    uint8_t is_bitmap;
    uint8_t bitmap_format;
    uint16_t bitmap_id;
    float points[8];
    uint8_t is_polygon;
};

struct F3DFrame {
    struct Action {
        uint8_t opcode;
        uint16_t operand;
    };
    struct ActionScript {
        uint8_t flags;
        uint16_t context_id;
        uint16_t context_frame;
        uint32_t event_flags;
        uint8_t key_code;
        std::vector<uint8_t> bytecode;
        const std::vector<uint8_t> *bytecode_ref = nullptr;
    };
    std::vector<F3DRect> rectangles;
    struct SoundEvent {
        uint16_t id;
        uint8_t flags;   // F3D_SOUND_EVENT_*
        uint16_t loops;  // 1 = une fois, 65535 = en boucle
    };
    std::vector<SoundEvent> sounds;
    std::vector<ActionScript> action_scripts;
    std::vector<std::string> labels;
    std::vector<uint16_t> active_contexts;
    struct ActiveClip {
        uint16_t context_id;
        float origin_x;
        float origin_y;
        float local_x;
        float local_y;
        float local_xscale;
        float local_yscale;
        float parent_xscale;
        float parent_yscale;
        uint32_t frame_index;
    };
    std::vector<ActiveClip> active_clips;
    uint32_t background_color;
};

struct F3DClipLabel {
    uint32_t frame;
    std::string name;
};

enum F3DClipEventFlag : uint32_t {
    F3D_CLIP_EVENT_KEY_UP = 0x00000001,
    F3D_CLIP_EVENT_KEY_DOWN = 0x00000002,
    F3D_CLIP_EVENT_MOUSE_UP = 0x00000004,
    F3D_CLIP_EVENT_MOUSE_DOWN = 0x00000008,
    F3D_CLIP_EVENT_MOUSE_MOVE = 0x00000010,
    F3D_CLIP_EVENT_UNLOAD = 0x00000020,
    F3D_CLIP_EVENT_ENTER_FRAME = 0x00000040,
    F3D_CLIP_EVENT_LOAD = 0x00000080,
    F3D_CLIP_EVENT_DRAG_OVER = 0x00000100,
    F3D_CLIP_EVENT_ROLL_OUT = 0x00000200,
    F3D_CLIP_EVENT_ROLL_OVER = 0x00000400,
    F3D_CLIP_EVENT_RELEASE_OUTSIDE = 0x00000800,
    F3D_CLIP_EVENT_RELEASE = 0x00001000,
    F3D_CLIP_EVENT_PRESS = 0x00002000,
    F3D_CLIP_EVENT_DRAG_OUT = 0x00004000,
    F3D_CLIP_EVENT_DATA = 0x00008000,
    F3D_CLIP_EVENT_INITIALIZE = 0x00010000,
    F3D_CLIP_EVENT_KEY_PRESS = 0x00020000,
    F3D_CLIP_EVENT_CONSTRUCT = 0x00040000
};

struct F3DLinkage {
    uint16_t character_id;
    std::string name;
};

struct F3DSymbolAction {
    uint8_t executable;
    std::vector<uint8_t> bytecode;
};

struct F3DSymbolFrame {
    std::vector<F3DRect> rectangles;
    std::vector<F3DSymbolAction> action_scripts;
};

struct F3DSymbol {
    uint16_t character_id;
    std::vector<F3DSymbolAction> init_actions;
    std::vector<F3DSymbolFrame> frames;
};

struct F3DClipContext {
    struct EventScript {
        uint8_t executable;
        uint32_t event_flags;
        uint8_t key_code;
        std::vector<uint8_t> bytecode;
    };
    uint16_t parent_id;
    uint16_t character_id;
    uint16_t depth;
    uint32_t frame_count;
    std::vector<F3DClipLabel> labels;
    std::vector<std::pair<uint32_t, uint32_t>> visual_frames;
    std::string name;
    std::vector<EventScript> event_scripts;
};

struct F3DTextDraw {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
    float font_height;
    float leading;
    uint32_t color;
    uint8_t align;
    uint8_t flags;
    uint8_t focused;
    int32_t scroll_v;
    uint8_t bold;
    uint8_t italic;
    uint8_t underline;
    const char *font_face;
    const char *text;
};

inline float f3d_fit_text_scale(float current_scale, float min_screen_px,
                                float screen_scale, float reference_px,
                                float width_at_unit_scale,
                                float height_at_unit_scale,
                                float available_width, float available_height)
{
    if (!std::isfinite(current_scale) || current_scale <= 0.0f ||
        !std::isfinite(min_screen_px) || min_screen_px <= 0.0f ||
        !std::isfinite(screen_scale) || screen_scale <= 0.0f ||
        !std::isfinite(reference_px) || reference_px <= 0.0f ||
        !std::isfinite(available_width) || available_width <= 0.0f ||
        !std::isfinite(available_height) || available_height <= 0.0f) {
        return current_scale;
    }

    float max_fit_scale = std::numeric_limits<float>::max();
    if (std::isfinite(width_at_unit_scale) && width_at_unit_scale > 0.0f) {
        max_fit_scale = std::min(max_fit_scale,
                                 available_width / width_at_unit_scale);
    }
    if (std::isfinite(height_at_unit_scale) && height_at_unit_scale > 0.0f) {
        max_fit_scale = std::min(max_fit_scale,
                                 available_height / height_at_unit_scale);
    }
    if (max_fit_scale == std::numeric_limits<float>::max()) return current_scale;

    const float minimum_scale = min_screen_px / (screen_scale * reference_px);
    return std::max(0.01f, std::min(std::max(current_scale, minimum_scale),
                                    max_fit_scale));
}

struct F3DMatrix2D {
    float a;
    float b;
    float c;
    float d;
    float tx;
    float ty;
};

struct F3DColorTransform {
    int16_t mr, mg, mb, ma;
    int16_t ar, ag, ab, aa;
};

struct F3DGraphicDef {
    uint16_t character_id;
    int32_t x_min;
    int32_t x_max;
    int32_t y_min;
    int32_t y_max;
    uint32_t solid_color;
    uint8_t is_bitmap;
    uint8_t bitmap_format;
    uint16_t bitmap_id;
};

struct F3DEditTextDef {
    uint16_t character_id;
    int32_t x_min;
    int32_t x_max;
    int32_t y_min;
    int32_t y_max;
    float font_height;
    float leading;
    uint32_t color;
    uint8_t align;
    uint8_t flags;
    std::string variable;
    std::string initial_text;
    std::string font_face = "Arial";
};

struct F3DButtonRecordDef {
    uint8_t state_mask;
    uint16_t character_id;
    uint16_t depth;
    F3DMatrix2D matrix;
    F3DColorTransform cxform;
};

struct F3DButtonDef {
    uint16_t character_id;
    std::vector<F3DButtonRecordDef> records;
    std::vector<F3DClipContext::EventScript> actions;
};

struct F3DPlacementExtras {
    std::string name;
    std::vector<F3DClipContext::EventScript> clip_actions;
};

struct F3DPlacementDef {
    uint16_t depth;
    uint16_t clip_depth;
    uint16_t character_id;
    uint8_t kind;
    uint8_t blend_mode = 0;
    F3DMatrix2D matrix;
    F3DColorTransform cxform;
    std::shared_ptr<F3DPlacementExtras> extras;

    const std::string &name() const
    {
        static const std::string empty;
        return extras ? extras->name : empty;
    }

    const std::vector<F3DClipContext::EventScript> &clip_actions() const
    {
        static const std::vector<F3DClipContext::EventScript> empty;
        return extras ? extras->clip_actions : empty;
    }
};

struct F3DSpriteFrameDef {
    std::vector<F3DFrame::SoundEvent> sounds;
    std::vector<F3DSymbolAction> action_scripts;
    std::vector<F3DPlacementDef> placements;
};

struct F3DSpriteDef {
    uint16_t character_id;
    std::vector<F3DClipLabel> labels;
    std::vector<F3DSymbolAction> init_actions;
    std::vector<F3DSpriteFrameDef> frames;
};

struct F3DPlatformInput {
    bool quit;
    bool pointer_pressed;
    bool pointer_down;
    int pointer_x;
    int pointer_y;
    int16_t wheel_delta;
    uint8_t key_down[256];
    uint8_t key_pressed[256];
    uint8_t key_released[256];
    bool buttons[F3D_BUTTON_COUNT];
};

inline bool f3d_pointer_released(bool was_down, const F3DPlatformInput &input)
{
    return !input.pointer_down && (was_down || input.pointer_pressed);
}

inline int f3d_map_touch_coordinate(int touch_coordinate, int touch_extent,
                                    int target_extent, float view_offset,
                                    float view_scale, int stage_extent)
{
    if (touch_extent <= 0 || target_extent <= 0 || stage_extent <= 0 ||
        !std::isfinite(view_scale) || view_scale <= 0.0f) {
        return 0;
    }
    const float target_coordinate =
        (float)touch_coordinate * (float)target_extent / (float)touch_extent;
    const int stage_coordinate =
        (int)std::floor((target_coordinate - view_offset) / view_scale);
    return std::max(0, std::min(stage_extent - 1, stage_coordinate));
}

FILE *f3d_platform_open(const char *path, const char *mode);
int f3d_platform_save_path(const F3DConfig *config, const char *key, char *out, size_t capacity);
int f3d_platform_replace_file(const char *source, const char *destination);
int f3d_platform_user_ini_path(const F3DConfig *config, char *out, size_t capacity);
int f3d_platform_init(const F3DConfig *config);
void f3d_platform_debug_log(const char *category, const char *message);
void f3d_platform_set_stage_size(int width, int height);
void f3d_platform_shutdown(void);
uint32_t f3d_platform_milliseconds(void);
void f3d_platform_sleep(uint32_t milliseconds);
bool f3d_platform_is_paused(void);
void f3d_platform_set_runtime_timings(
    uint32_t action_ms, uint32_t render_ms, uint32_t instruction_count,
    uint32_t script_call_count, uint32_t max_script_instructions,
    uint32_t max_script_context, uint32_t max_script_frame,
    uint32_t vm_time_ms, uint32_t input_time_ms, uint32_t update_time_ms,
    uint32_t movieclip_count, uint32_t active_clip_count);
void f3d_platform_poll(F3DPlatformInput *input);
void f3d_platform_learn_key(uint8_t code);
int f3d_platform_text_input(const char *initial, char *output, size_t capacity,
                            bool multiline, bool password);
void f3d_platform_set_hand_cursor(bool enabled);
void f3d_platform_set_mouse_visible(bool visible);
void f3d_platform_begin_frame(uint32_t background_color);
bool f3d_platform_begin_zoom_pass(uint32_t background_color);
enum F3DBlendMode : uint8_t {
    F3D_BLEND_NORMAL = 0,
    F3D_BLEND_LAYER = 1,
    F3D_BLEND_MULTIPLY = 2,
    F3D_BLEND_SCREEN = 3,
    F3D_BLEND_LIGHTEN = 4,
    F3D_BLEND_DARKEN = 5,
    F3D_BLEND_DIFFERENCE = 6,
    F3D_BLEND_ADD = 7,
    F3D_BLEND_SUBTRACT = 8,
    F3D_BLEND_INVERT = 9,
    F3D_BLEND_ALPHA = 10,
    F3D_BLEND_ERASE = 11,
    F3D_BLEND_OVERLAY = 12,
    F3D_BLEND_HARDLIGHT = 13,
};

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height);
void f3d_platform_set_blend_mode(uint8_t mode);
// Nested GPU stencil mask helpers (no-op on software/GDI host).
bool f3d_platform_supports_stencil(void);
void f3d_platform_stencil_begin_mask(void);
void f3d_platform_stencil_apply_mask(void);
void f3d_platform_stencil_end_mask(void);
void f3d_platform_stencil_close_mask(void);
// loops : 1 = une lecture, 2..65534 = répétitions, 65535 = en boucle infinie.
// flags : F3D_SOUND_EVENT_NO_MULTIPLE accepté ; volume : 0..100.
// Retourne 0 si le son joue ; un échec (fichier absent, plus de voix libre) n'est pas fatal.
int f3d_platform_play_sound(uint16_t sound_id, uint16_t loops, uint8_t flags,
                            uint8_t volume, uint32_t instance_id,
                            const char *asset_directory, uint16_t asset_file_id);
void f3d_platform_stop_sound(uint16_t sound_id);
void f3d_platform_stop_sound_instance(uint32_t instance_id);
void f3d_platform_stop_sounds(void);
void f3d_platform_set_master_volume(uint8_t volume);
void f3d_platform_set_sound_volume(uint32_t instance_id, uint8_t volume);
void f3d_platform_draw_rect(const F3DRect *rect);
void f3d_platform_preload_bitmap(uint16_t bitmap_id, const char *asset_directory,
                                 uint16_t asset_file_id);
void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t bitmap_format,
                              const F3DRect *rect, const char *asset_directory,
                              uint16_t asset_file_id);
// Dynamic ARGB32 BitmapData rendering (uploads/re-uploads only when version changes).
void f3d_platform_draw_argb_bitmap(uintptr_t cache_id, uint32_t version,
                                   uint32_t width, uint32_t height,
                                   const uint32_t *pixels, const F3DRect *rect);
void f3d_platform_draw_text(const F3DTextDraw *text);
void f3d_platform_end_frame(void);

#endif

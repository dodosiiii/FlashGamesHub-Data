#include "runtime_internal.hpp"
#include "as3_math.hpp"
#include "avm2_vm.hpp"
#include "as3_xml.hpp"

#include <algorithm>
#include <array>
#include <errno.h>
#include <deque>
#include <ctype.h>
#include <functional>
#include <math.h>
#include <limits>
#include <map>
#include <memory>
#include <stdlib.h>
#include <set>
#include <string>
#include <cstring>
#include <string.h>
#include <time.h>
#include <unordered_map>
#include <utility>

static int load_movie_impl(const char *path);
static std::unique_ptr<f3d_avm2::Avm2VM> g_avm2_vm;
static std::string g_pending_nested_movie_path;
static bool g_avm2_prev_pointer_down = false;
static bool g_avm2_has_pointer_position = false;
static double g_avm2_prev_pointer_x = 0.0;
static double g_avm2_prev_pointer_y = 0.0;
static uint8_t g_avm2_prev_key_down[256] = {};
static uint32_t g_avm2_last_step_ms = 0;
static double g_avm2_step_accum_ms = 0.0;

namespace {
void persist_live_compat_report();

const uint32_t kMaxFrames = 100000;
const uint16_t kMaxObjectsPerFrame = 4096;
const uint32_t kMaxTimelineBytes = 64 * 1024 * 1024;
const uint16_t kMaxSoundsPerFrame = 4096;
const uint16_t kMaxActionsPerFrame = 4096;
const uint32_t kMaxActionScriptBytes = 16 * 1024 * 1024;
const size_t kMaxAVM1Stack = 4096;
const size_t kMaxAVM1Variables = 2048;
const size_t kMaxAVM1Functions = 16384;
const size_t kMaxAVM1FunctionBytes = 16 * 1024 * 1024;
const size_t kMaxAVM1ClosureScopeReferences = 16384;
const size_t kMaxAVM1CapturedVariables = 2048;
const size_t kMaxAVM1Objects = 32768;
const size_t kMaxAVM1ObjectProperties = 131072;
const size_t kMaxAVM1ObjectBytes = 32 * 1024 * 1024;
const size_t kMaxAVM1DecodedActionCacheBytes = 128 * 1024;
const uint32_t kMaxAVM1ArrayLength = 8192;
const size_t kMaxAVM1StringBytes = 4096;
const uint32_t kMaxAVM1Instructions = 2000000;
const size_t kMaxAVM1ActionsPerScript = 100000;
const size_t kMaxDynamicClipInstances = 16384;
const size_t kMaxSaveKeyLength = 48;

enum class AVM1ValueType {
    Undefined,
    Null,
    Boolean,
    Number,
    String,
    Object,
    Function,
    MovieClip,
};

struct AVM1Value {
    AVM1ValueType type = AVM1ValueType::Undefined;
    double number = 0.0;
    bool boolean = false;
    std::string string;
    uint32_t object_id = 0;
};

struct AVM1Accessor {
    AVM1Value getter;
    AVM1Value setter;
};

struct AVM1Watch {
    AVM1Value handler;
    AVM1Value user_data;
};

struct AVM1DrawQuad {
    float x[4];
    float y[4];
    uint32_t color;
};

struct AVM1DrawGradient {
    bool active = false;
    bool radial = false;
    std::vector<uint32_t> colors; // RGBA8888
    std::vector<uint8_t> ratios;
    F3DMatrix2D matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    bool has_matrix = false;
    double focal = 0.0;
};

struct AVM1DrawState {
    double pen_x = 0.0;
    double pen_y = 0.0;
    bool has_line = false;
    float line_thickness = 1.0f;
    uint32_t line_color = 0x000000FF;
    AVM1DrawGradient line_grad;
    bool has_fill = false;
    uint32_t fill_color = 0x000000FF;
    AVM1DrawGradient fill_grad;
    bool fill_is_bitmap = false;
    int32_t fill_bitmap_id = -1;
    bool fill_bitmap_repeat = true;
    F3DMatrix2D fill_bitmap_matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    std::vector<std::pair<double, double>> fill_points;
    std::vector<AVM1DrawQuad> quads;
};

struct AVM1TextProps {
    bool is_dynamic = false;
    double width = 100.0;
    double height = 20.0;
    uint32_t color = 0x000000FF;
    float font_height = 12.0f;
    float leading = 0.0f;
    int32_t scroll_v = 1;
    uint8_t align = 0;
    bool border = false;
    uint32_t border_color = 0x000000FF;
    bool background = false;
    uint32_t background_color = 0xFFFFFFFF;
    bool multiline = false;
    bool word_wrap = false;
    bool selectable = true;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool font_is_set = false;
    bool font_height_is_set = false;
    bool leading_is_set = false;
    std::string font = "Arial";
    std::string type = "dynamic";
    std::string auto_size = "none";
    int32_t max_chars = 0;
    std::string variable;
    AVM1Value new_text_format;
};

struct AVM1BitmapData {
    int32_t width = 0;
    int32_t height = 0;
    bool transparent = true;
    bool disposed = false;
    uint16_t backing_bitmap_id = 0;
    uint8_t backing_bitmap_format = 1;
    std::vector<uint32_t> pixels;
};

struct AVM1XMLNode {
    int node_type = 1;
    std::string node_name;
    std::string node_value;
    std::map<std::string, std::string> attributes;
    int32_t parent_id = -1;
    std::vector<int32_t> children;
    bool ignore_white = false;
    int status = 0;
    bool loaded = false;
    std::string xml_decl;
    std::string doc_type_decl;
    uint32_t attributes_obj_id = UINT32_MAX;
};

struct AVM1Object {
    bool allocated = true;
    bool gc_marked = false;
    bool is_array = false;
    bool is_math = false;
    uint32_t array_length = 0;
    uint32_t constructor_id = UINT32_MAX;
    uint32_t prototype_id = UINT32_MAX;
    std::unordered_map<std::string, AVM1Value> properties;
    std::map<std::string, uint8_t> property_flags;
    std::map<std::string, AVM1Accessor> accessors;
    std::map<std::string, AVM1Watch> watchers;
    std::set<std::string> active_watches;
    std::vector<AVM1Value> native_listeners;
    std::vector<AVM1Value> broadcaster_listeners;
    bool is_broadcaster = false;
    // Objets natifs (Key, Mouse, Sound, SharedObject, Date...). Vide pour un objet ordinaire.
    std::string native_class;
    std::string native_name;
    int32_t native_int = -1;
    double native_number = 0.0;
    AVM1Value native_target;
};

struct AVM1Variable {
    std::string name;
    AVM1Value value;
};

struct AVM1ActionRecord {
    uint8_t opcode;
    size_t offset;
    size_t payload_offset;
    uint16_t payload_length;
    size_t next_offset;
};

struct AVM1Program {
    std::vector<uint8_t> bytecode;
    std::vector<AVM1ActionRecord> decoded_actions;
    size_t cache_bytes = 0;
    bool decoded = false;
};

struct AVM1ScriptCacheEntry {
    uint32_t hash = 0;
    std::shared_ptr<AVM1Program> program;
};

struct AVM1Scope {
    std::vector<AVM1Variable> variables;
    bool captured = false;
};

struct AVM1Function {
    uint32_t id = UINT32_MAX;
    std::string name;
    std::vector<std::string> parameters;
    std::shared_ptr<AVM1Program> program;
    std::vector<std::string> constants;
    uint8_t register_count = 0;
    uint16_t flags = 0;
    bool is_function2 = false;
    uint32_t defining_clip_id = 0;
    uint32_t prototype_id = UINT32_MAX;
    std::vector<std::shared_ptr<AVM1Scope>> captured_scopes;
    std::vector<uint8_t> parameter_registers;
    std::vector<uint32_t> implemented_interfaces;
    bool allocated = true;
};

struct AVM1MovieClip {
    double x = 0;
    double y = 0;
    double xscale = 100;
    double yscale = 100;
    double alpha = 100;
    double rotation = 0;
    bool x_override = false;
    bool y_override = false;
    bool xscale_override = false;
    bool yscale_override = false;
    bool alpha_override = false;
    bool rotation_override = false;
    uint32_t parent_id = 0;
    uint16_t character_id = 0;
    uint16_t clip_depth = 0;
    uint8_t blend_mode = 0;
    int32_t depth = 0;
    bool depth_override = false;
    uint32_t current_frame = 0;
    uint32_t total_frames = 1;
    std::vector<F3DClipLabel> labels;
    std::string name;
    std::unordered_map<std::string, AVM1Value> properties;
    std::map<std::string, uint8_t> property_flags;
    std::map<std::string, AVM1Watch> watchers;
    std::set<std::string> active_watches;
    std::vector<AVM1Value> broadcaster_listeners;
    uint32_t prototype_id = UINT32_MAX;
    bool visible = true;
    bool playing = true;
    bool lockroot = false;
    bool is_broadcaster = false;
    bool removed = false;
    bool load_event_fired = false;
    bool initialize_event_fired = false;
    bool was_active = false;
    bool dynamic = false;
    bool standalone_symbol = false;
    uint16_t source_context_id = 0;
    bool frame_action_pending = false;
    int32_t timeline_offset = 0;
    std::vector<F3DClipContext::EventScript> dynamic_events;
    uint8_t kind = 1;
    bool is_v14_node = false;
    uint8_t button_state = 0;
    bool has_text_override = false;
    std::string text_override;
    bool has_html_text_override = false;
    std::string html_text_override;
    F3DMatrix2D placement_matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    F3DColorTransform placement_cxform = {256, 256, 256, 256, 0, 0, 0, 0};
    F3DMatrix2D last_timeline_matrix = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    F3DColorTransform last_timeline_cxform = {256, 256, 256, 256, 0, 0, 0, 0};
    std::string last_timeline_name;
    int32_t last_synced_frame = -1;
    std::map<uint16_t, uint32_t> timeline_children;
    std::vector<uint16_t> loaded_character_ids;
    std::vector<uint16_t> loaded_bitmap_ids;
    std::vector<uint16_t> loaded_sound_ids;
    std::map<std::string, AVM1Accessor> accessors;
    AVM1DrawState draw_state;
    AVM1TextProps text_props;
    AVM1Value attached_bitmap;
    bool matrix_override = false;
    bool cxform_override = false;
    bool name_override = false;
    uint32_t runtime_mask_clip_id = 0;
    bool is_runtime_mask = false;
};

struct AVM1Timer {
    uint32_t id = 0;
    AVM1Value target;
    AVM1Value function;
    std::string method;
    uint32_t interval = 0;
    uint32_t due = 0;
    bool repeat = true;
    std::vector<AVM1Value> arguments;
};

struct RuntimeState {
    F3DConfig config;
    F3DGameHooks hooks;
    std::vector<F3DFrame> frames;
    std::vector<F3DClipContext> clip_contexts;
    std::vector<F3DLinkage> symbol_linkages;
    std::vector<F3DSymbol> symbols;
    std::map<uint16_t, size_t> symbol_index;
    F3DPlatformInput input;
    uint32_t current_frame;
    bool avm1_trace_active = false;
    size_t avm1_trace_offset = 0;
    uint8_t avm1_trace_opcode = 0;
    uint32_t avm1_frame_instruction_count = 0;
    uint32_t avm1_frame_script_call_count = 0;
    uint32_t avm1_frame_vm_time_ms = 0;
    uint32_t avm1_frame_input_time_ms = 0;
    uint32_t avm1_frame_update_time_ms = 0;
    uint32_t avm1_frame_max_script_instructions = 0;
    uint32_t avm1_frame_max_script_context = 0;
    uint32_t avm1_frame_max_script_frame = 0;
    uint32_t last_frame_time;
    float movie_frame_rate;
    uint8_t swf_version = 10;
    std::unordered_map<std::string, AVM1Value> avm1_variables;
    std::deque<AVM1Object> avm1_objects;
    std::vector<uint32_t> avm1_free_object_ids;
    std::vector<uint32_t> avm1_free_function_ids;
    size_t avm1_live_object_count = 0;
    size_t avm1_execution_depth = 0;
    std::deque<AVM1Function> avm1_functions;
    size_t avm1_decoded_action_cache_bytes = 0;
    std::array<AVM1ScriptCacheEntry, 64> avm1_script_cache;
    size_t avm1_script_cache_bytes = 0;
    uint32_t avm1_global_object_id = UINT32_MAX;
    std::vector<std::shared_ptr<AVM1Scope>> avm1_local_scopes;
    size_t avm1_closure_scope_references = 0;
    size_t avm1_captured_variable_count = 0;
    std::vector<uint32_t> avm1_call_stack;
    std::vector<AVM1Value> avm1_with_scopes;
    std::deque<AVM1MovieClip> avm1_movieclips;
    std::deque<uint32_t> free_clip_ids;
    std::map<uint32_t, std::vector<uint32_t>> avm1_dynamic_clip_children;
    size_t avm1_live_dynamic_clip_count = 0;
    uint32_t avm1_math_object_id = UINT32_MAX;
    AVM1Value current_this;
    int32_t drag_clip_id = -1;
    double drag_offset_x;
    double drag_offset_y;
    bool drag_has_bounds;
    double drag_min_x, drag_min_y, drag_max_x, drag_max_y;
    int stage_width;
    int stage_height;
    size_t avm1_function_bytes;
    size_t avm1_object_property_count;
    size_t avm1_clip_property_count;
    size_t avm1_object_bytes;
    bool initialized;
    bool playing;
    bool root_frame_held;
    bool movie_loaded;
    bool frame_actions_pending;
    bool root_frame_actions_pending;
    bool animation_tick_pending;
    bool pointer_was_down;
    std::vector<uint16_t> hovered_clip_contexts;
    std::vector<uint16_t> drag_hovered_clip_contexts;
    int pointer_last_x;
    int pointer_last_y;
    std::vector<uint16_t> pressed_clip_contexts;
    std::map<std::string, uint32_t> compat_gaps;
    std::map<std::string, uint32_t> native_globals;
    std::vector<AVM1Value> key_listeners;
    std::vector<AVM1Value> mouse_listeners;
    std::vector<AVM1Value> stage_listeners;
    std::vector<AVM1Value> selection_listeners;
    std::unordered_map<std::string, AVM1Value> registered_classes;
    AVM1Value selection_focus;
    int32_t selection_begin = -1;
    int32_t selection_end = -1;
    std::map<std::string, uint32_t> local_connections;
    bool keys_down[256];
    uint8_t last_key_code;
    std::vector<AVM1Timer> timers;
    uint32_t next_timer_id;
    std::vector<uint32_t> shared_objects;
    bool has_v14_tree = false;
    std::unordered_map<uint16_t, F3DGraphicDef> v14_graphics;
    std::unordered_map<uint16_t, F3DEditTextDef> v14_edit_texts;
    std::unordered_map<uint16_t, F3DButtonDef> v14_buttons;
    std::unordered_map<uint16_t, F3DSpriteDef> v14_sprites;
    std::unordered_map<uint16_t, bool> v14_init_done;
    std::unordered_map<uint16_t, std::string> bitmap_asset_roots;
    std::unordered_map<uint16_t, std::string> sound_asset_roots;
    std::unordered_map<uint16_t, uint16_t> bitmap_asset_file_ids;
    std::unordered_map<uint16_t, uint16_t> sound_asset_file_ids;
    std::vector<uint32_t> hovered_v14_buttons;
    std::vector<uint32_t> pressed_v14_buttons;
    std::vector<uint32_t> hovered_v14_clips;
    std::vector<uint32_t> drag_hovered_v14_clips;
    std::vector<uint32_t> pressed_v14_clips;
    uint32_t v14_button_anim_tick = 0;
    uint32_t active_defining_clip_id = 0;
    std::map<int, uint32_t> avm1_levels;
    std::map<std::string, uint32_t> native_prototypes;
    std::deque<AVM1BitmapData> bitmap_datas;
    std::deque<AVM1XMLNode> xml_nodes;
    uint32_t try_depth = 0;
    bool exception_pending = false;
    AVM1Value pending_exception;
    std::string movie_directory;
};

RuntimeState g_state = {};
char g_last_error[256] = {};
uint32_t g_next_dynamic_character_id = 0xFFFF;
uint32_t g_next_dynamic_sound_id = 0xFFFF;
std::vector<std::vector<uint32_t>> g_render_dynamic_children;

void rebuild_symbol_index()
{
    g_state.symbol_index.clear();
    for (size_t i = 0; i < g_state.symbols.size(); ++i) {
        g_state.symbol_index.emplace(g_state.symbols[i].character_id, i);
    }
}

const F3DSymbol *find_symbol(uint16_t character_id)
{
    const auto found = g_state.symbol_index.find(character_id);
    return found == g_state.symbol_index.end()
        ? NULL : &g_state.symbols[found->second];
}

void set_error(const char *message)
{
    snprintf(g_last_error, sizeof(g_last_error), "%s", message ? message : "Erreur inconnue");
}

char *trim(char *text)
{
    while (*text && isspace((unsigned char)*text)) {
        ++text;
    }
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        --end;
    }
    *end = '\0';
    return text;
}

bool parse_integer(const char *text, int minimum, int maximum, int *out)
{
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *trim(end) != '\0' || value < minimum || value > maximum) {
        return false;
    }
    *out = (int)value;
    return true;
}

bool text_equals_case_insensitive(const char *left, const char *right)
{
    while (*left && *right) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == '\0' && *right == '\0';
}

int parse_key_map_control(const char *name)
{
    static const char *const names[F3D_KEYMAP_COUNT] = {
        "A", "B", "X", "Y", "L", "R", "START", "SELECT",
        "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT", "DPAD_RIGHT",
        "CIRCLE_UP", "CIRCLE_DOWN", "CIRCLE_LEFT", "CIRCLE_RIGHT",
        "ZL", "ZR", "CSTICK_UP", "CSTICK_DOWN", "CSTICK_LEFT", "CSTICK_RIGHT"
    };
    for (int i = 0; i < F3D_KEYMAP_COUNT; ++i) {
        if (text_equals_case_insensitive(name, names[i])) {
            return i;
        }
    }
    return -1;
}

bool parse_flash_key_code(const char *name, uint8_t *key_code)
{
    if (text_equals_case_insensitive(name, "NONE")) {
        *key_code = 0;
        return true;
    }
    static const char keycode_prefix[] = "KEYCODE-";
    bool keycode_name = true;
    for (size_t i = 0; i < sizeof(keycode_prefix) - 1; ++i) {
        if (!name[i] || toupper((unsigned char)name[i]) != keycode_prefix[i]) {
            keycode_name = false;
            break;
        }
    }
    if (keycode_name) {
        char *end = NULL;
        const unsigned long code = strtoul(name + sizeof(keycode_prefix) - 1, &end, 10);
        if (end != name + sizeof(keycode_prefix) - 1 && *end == '\0' &&
            code > 0 && code <= UINT8_MAX) {
            *key_code = (uint8_t)code;
            return true;
        }
        return false;
    }
    if (strlen(name) == 1) {
        unsigned char character = (unsigned char)name[0];
        if ((character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9')) {
            *key_code = (uint8_t)toupper(character);
            return true;
        }
    }
    static const struct {
        const char *name;
        uint8_t code;
    } keys[] = {
        {"SPACE", 32}, {"ENTER", 13}, {"RETURN", 13}, {"ESCAPE", 27},
        {"ESC", 27}, {"BACKSPACE", 8}, {"TAB", 9}, {"SHIFT", 16},
        {"CONTROL", 17}, {"CTRL", 17}, {"UP", 38}, {"DOWN", 40},
        {"LEFT", 37}, {"RIGHT", 39}
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (text_equals_case_insensitive(name, keys[i].name)) {
            *key_code = keys[i].code;
            return true;
        }
    }
    return false;
}

FILE *open_required(const char *path, const char *mode)
{
    FILE *file = f3d_platform_open(path, mode);
    if (!file) {
        char message[256];
        snprintf(message, sizeof(message), "Impossible d'ouvrir le fichier : %.210s", path);
        set_error(message);
    }
    return file;
}

bool read_exact(FILE *file, void *data, size_t size)
{
    return size == 0 || fread(data, 1, size, file) == size;
}

bool read_u16(FILE *file, uint16_t *value)
{
    uint8_t bytes[2];
    if (!read_exact(file, bytes, sizeof(bytes))) {
        return false;
    }
    *value = (uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
    return true;
}

bool read_u32(FILE *file, uint32_t *value)
{
    uint8_t bytes[4];
    if (!read_exact(file, bytes, sizeof(bytes))) {
        return false;
    }
    *value = (uint32_t)bytes[0] |
             ((uint32_t)bytes[1] << 8) |
             ((uint32_t)bytes[2] << 16) |
             ((uint32_t)bytes[3] << 24);
    return true;
}

bool read_i32(FILE *file, int32_t *value)
{
    uint32_t raw;
    if (!read_u32(file, &raw)) {
        return false;
    }
    *value = (int32_t)raw;
    return true;
}

bool valid_save_key(const char *key)
{
    if (!key || !*key || strlen(key) > kMaxSaveKeyLength) {
        return false;
    }
    for (const char *character = key; *character; ++character) {
        if (!(isalnum((unsigned char)*character) || *character == '_' ||
              *character == '-' || *character == '.')) {
            return false;
        }
    }
    return true;
}

bool valid_game_id(const char *game_id)
{
    if (!game_id || !*game_id || strlen(game_id) >= sizeof(F3DConfig::game_id)) {
        return false;
    }
    for (const char *character = game_id; *character; ++character) {
        if (!(isalnum((unsigned char)*character) || *character == '_' || *character == '-')) {
            return false;
        }
    }
    return true;
}

void note_sound_failure(uint16_t sound_id)
{
    char key[96];
    snprintf(key, sizeof(key), "son %u non lu (fichier absent ou plus de voix libre)", (unsigned)sound_id);
    auto found = g_state.compat_gaps.find(key);
    if (found != g_state.compat_gaps.end()) ++found->second;
    else if (g_state.compat_gaps.size() < 512) g_state.compat_gaps.emplace(key, 1);
}

const char *sound_asset_root(uint16_t sound_id)
{
    const auto found = g_state.sound_asset_roots.find(sound_id);
    return found == g_state.sound_asset_roots.end() ? NULL : found->second.c_str();
}

uint16_t sound_asset_file_id(uint16_t sound_id)
{
    const auto found = g_state.sound_asset_file_ids.find(sound_id);
    return found == g_state.sound_asset_file_ids.end() ? sound_id : found->second;
}

const char *bitmap_asset_root(uint16_t bitmap_id)
{
    const auto found = g_state.bitmap_asset_roots.find(bitmap_id);
    return found == g_state.bitmap_asset_roots.end() ? NULL : found->second.c_str();
}

uint16_t bitmap_asset_file_id(uint16_t bitmap_id)
{
    const auto found = g_state.bitmap_asset_file_ids.find(bitmap_id);
    return found == g_state.bitmap_asset_file_ids.end() ? bitmap_id : found->second;
}

int play_frame_sounds(const F3DFrame &frame)
{
    // Un son qui ne peut pas jouer (fichier absent, plus de voix libre) ne doit jamais
    // arrêter le jeu : on le consigne dans le rapport de compatibilité et on continue.
    for (const F3DFrame::SoundEvent &event : frame.sounds) {
        if (event.flags & F3D_SOUND_EVENT_STOP) {
            f3d_platform_stop_sound(event.id);
        } else if (f3d_platform_play_sound(event.id, event.loops ? event.loops : 1,
                                           event.flags, 100, 0,
                                           sound_asset_root(event.id),
                                           sound_asset_file_id(event.id)) != 0) {
            note_sound_failure(event.id);
        }
    }
    return 0;
}

bool is_supported_avm1_action(uint8_t opcode)
{
    switch (opcode) {
    case 0x08: case 0x0F: case 0x45: case 0x89:
    case 0x04: case 0x05: case 0x06: case 0x07:
    case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E:
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x17:
    case 0x18: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37: case 0x3A: case 0x3B: case 0x3F: case 0x40: case 0x42: case 0x43: case 0x44:
    case 0x1C: case 0x1D: case 0x3C: case 0x3D: case 0x3E: case 0x41:
    case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: case 0x50: case 0x51:
    case 0x52: case 0x53: case 0x54: case 0x55: case 0x60: case 0x61: case 0x62:
    case 0x63: case 0x64: case 0x65: case 0x66: case 0x67: case 0x68: case 0x69:
    case 0x20: case 0x81: case 0x83: case 0x87: case 0x88: case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8E: case 0x8F: case 0x96: case 0x99: case 0x9A:
    case 0x94: case 0x9B: case 0x9D: case 0x9E: case 0x9F:
        return true;
    default:
        return false;
    }
}

bool validate_avm1_push(const std::vector<uint8_t> &bytecode, size_t offset, size_t length)
{
    const size_t end = offset + length;
    while (offset < end) {
        uint8_t value_type = bytecode[offset++];
        size_t value_length = 0;
        switch (value_type) {
        case 0: {
            size_t string_end = offset;
            while (string_end < end && bytecode[string_end] != 0) {
                ++string_end;
            }
            if (string_end == end || string_end - offset > kMaxAVM1StringBytes) {
                return false;
            }
            offset = string_end + 1;
            continue;
        }
        case 1:
        case 7:
            value_length = 4;
            break;
        case 2:
        case 3:
            continue;
        case 4:
        case 5:
        case 8:
            value_length = 1;
            break;
        case 6:
            value_length = 8;
            break;
        case 9:
            value_length = 2;
            break;
        default:
            return false;
        }
        if (value_length > end - offset) {
            return false;
        }
        offset += value_length;
    }
    return true;
}

bool validate_avm1_constant_pool(
    const std::vector<uint8_t> &bytecode, size_t offset, size_t length)
{
    if (length < 2) {
        return false;
    }
    const size_t end = offset + length;
    uint16_t count = (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
    if (count > kMaxAVM1Stack) {
        return false;
    }
    offset += 2;
    for (uint16_t index = 0; index < count; ++index) {
        size_t string_end = offset;
        while (string_end < end && bytecode[string_end] != 0) {
            ++string_end;
        }
        if (string_end == end || string_end - offset > kMaxAVM1StringBytes) {
            return false;
        }
        offset = string_end + 1;
    }
    return offset == end;
}

bool decode_avm1_action_script(
    const std::vector<uint8_t> &bytecode,
    std::vector<AVM1ActionRecord> *actions,
    bool require_action_end = true,
    size_t *failure_offset = NULL,
    uint8_t *failure_opcode = NULL)
{
    actions->clear();
    size_t offset = 0;
    bool terminated = false;
    while (offset < bytecode.size()) {
        const size_t action_offset = offset;
        uint8_t opcode = bytecode[offset++];
        if (failure_offset) *failure_offset = action_offset;
        if (failure_opcode) *failure_opcode = opcode;
        if (opcode == 0) {
            actions->push_back({opcode, action_offset, offset, 0, offset});
            bool has_following_actions = false;
            for (size_t tail = offset; tail < bytecode.size(); ++tail) {
                if (bytecode[tail] != 0) {
                    has_following_actions = true;
                    break;
                }
            }
            if (has_following_actions) continue;
            terminated = true;
            break;
        }
        if (!is_supported_avm1_action(opcode)) {
            return false;
        }

        uint16_t action_length = 0;
        size_t payload_offset = offset;
        if (opcode >= 0x80) {
            if (offset + 2 > bytecode.size()) {
                return false;
            }
            action_length =
                (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
            offset += 2;
            payload_offset = offset;
            if (action_length > bytecode.size() - offset) {
                return false;
            }
        }
        bool valid_get_url = true;
        if (opcode == 0x83) {
            const uint8_t *begin = bytecode.data() + payload_offset;
            const uint8_t *end = begin + action_length;
            const uint8_t *first_end = (const uint8_t *)memchr(begin, 0, action_length);
            const uint8_t *second_end = first_end && first_end + 1 < end
                ? (const uint8_t *)memchr(first_end + 1, 0, (size_t)(end - first_end - 1))
                : NULL;
            valid_get_url = action_length >= 2 && second_end == end - 1;
        }
        if (((opcode == 0x81 || opcode == 0x99 || opcode == 0x9D) &&
             action_length != 2) ||
            ((opcode == 0x87 || opcode == 0x89) && action_length != 1) ||
            ((opcode == 0x8B || opcode == 0x8C) && (action_length < 1 || bytecode[payload_offset + action_length - 1] != 0 ||
                                memchr(bytecode.data() + payload_offset, 0, action_length) != bytecode.data() + payload_offset + action_length - 1)) ||
            (opcode == 0x83 && !valid_get_url) ||
            (opcode == 0x9A && (action_length != 1 || (bytecode[payload_offset] & 0x3C) != 0)) ||
            (opcode == 0x9F && (action_length < 1 || action_length > 3 ||
                                (bytecode[payload_offset] & ~0x03) != 0 ||
                                ((bytecode[payload_offset] & 0x02) != 0) != (action_length == 3))) ||
            (opcode == 0x94 && action_length != 2) ||
            (opcode == 0x8A && action_length != 3) ||
            (opcode == 0x8D && action_length != 1) ||
            (opcode == 0x8F && action_length < 8) ||
            ((opcode == 0x8E || opcode == 0x9B) && action_length < 5) ||
            ((opcode == 0x88 && !validate_avm1_constant_pool(
                bytecode, payload_offset, action_length))) ||
            ((opcode == 0x96 && !validate_avm1_push(
                bytecode, payload_offset, action_length))) ||
            ((opcode != 0x81 && opcode != 0x87 && opcode != 0x88 && opcode != 0x8A &&
              opcode != 0x83 && opcode != 0x89 && opcode != 0x8B && opcode != 0x8C && opcode != 0x8D && opcode != 0x8E && opcode != 0x8F && opcode != 0x94 && opcode != 0x9A && opcode != 0x9B && opcode != 0x96 && opcode != 0x9F &&
              opcode != 0x99 && opcode != 0x9D) && action_length != 0)) {
            return false;
        }
        offset += action_length;
        if (opcode == 0x94) {
            const uint16_t with_size = (uint16_t)(bytecode[payload_offset] |
                ((uint16_t)bytecode[payload_offset + 1] << 8));
            if (with_size > bytecode.size() - offset) return false;
            offset += with_size;
        }
        if (opcode == 0x8F) {
            const uint8_t try_flags = bytecode[payload_offset];
            if (try_flags & ~0x07) return false;
            const uint16_t try_size = (uint16_t)(bytecode[payload_offset + 1] | ((uint16_t)bytecode[payload_offset + 2] << 8));
            const uint16_t catch_size = (uint16_t)(bytecode[payload_offset + 3] | ((uint16_t)bytecode[payload_offset + 4] << 8));
            const uint16_t finally_size = (uint16_t)(bytecode[payload_offset + 5] | ((uint16_t)bytecode[payload_offset + 6] << 8));
            if (try_flags & 0x04) {
                if (action_length != 8) return false;
            } else {
                const size_t name_off = payload_offset + 7;
                const size_t name_len = action_length - 7;
                if (memchr(bytecode.data() + name_off, 0, name_len) != bytecode.data() + name_off + name_len - 1) {
                    return false;
                }
            }
            const size_t blocks_total = (size_t)try_size + (size_t)catch_size + (size_t)finally_size;
            if (blocks_total > bytecode.size() - offset) return false;
            offset += blocks_total;
        }
        if (opcode == 0x8E || opcode == 0x9B) {
            const size_t header_end = offset;
            size_t cursor = payload_offset;
            while (cursor < header_end && bytecode[cursor] != 0) ++cursor;
            if (cursor == header_end || cursor + 3 > header_end) return false;
            ++cursor;
            uint16_t parameter_count =
                (uint16_t)(bytecode[cursor] | ((uint16_t)bytecode[cursor + 1] << 8));
            cursor += 2;
            if (parameter_count > 256) return false;
            if (opcode == 0x8E) {
                if (cursor + 3 > header_end) return false;
                cursor += 3;
            }
            for (uint16_t i = 0; i < parameter_count; ++i) {
                if (opcode == 0x8E) {
                    if (cursor >= header_end) return false;
                    ++cursor;
                }
                while (cursor < header_end && bytecode[cursor] != 0) ++cursor;
                if (cursor == header_end) return false;
                ++cursor;
            }
            if (cursor + 2 != header_end) return false;
            uint16_t function_size =
                (uint16_t)(bytecode[cursor] | ((uint16_t)bytecode[cursor + 1] << 8));
            if (function_size > bytecode.size() - header_end) return false;
            offset += function_size;
        }
        actions->push_back({opcode, action_offset, payload_offset, action_length, offset});
        if (actions->size() > kMaxAVM1ActionsPerScript) {
            return false;
        }
    }
    if (!bytecode.empty() && !terminated && require_action_end) {
        return false;
    }
    if (terminated) {
        for (; offset < bytecode.size(); ++offset) {
            if (bytecode[offset] != 0) {
                return false;
            }
        }
    }
    return true;
}

AVM1Value avm1_undefined()
{
    return {};
}

AVM1Value avm1_null()
{
    AVM1Value value;
    value.type = AVM1ValueType::Null;
    return value;
}

AVM1Value avm1_boolean(bool boolean)
{
    AVM1Value value;
    value.type = AVM1ValueType::Boolean;
    value.boolean = boolean;
    return value;
}

AVM1Value avm1_number(double number)
{
    AVM1Value value;
    value.type = AVM1ValueType::Number;
    value.number = number;
    return value;
}

AVM1Value avm1_string(const std::string &string)
{
    AVM1Value value;
    value.type = AVM1ValueType::String;
    value.string = string;
    return value;
}

std::string avm1_decode_swf_string(const uint8_t *bytes, size_t length)
{
    if (g_state.swf_version >= 6) {
        return std::string(reinterpret_cast<const char *>(bytes), length);
    }
    static const uint16_t windows_1252_extensions[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    std::string decoded;
    decoded.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        uint32_t codepoint = bytes[i];
        if (codepoint >= 0x80 && codepoint <= 0x9F)
            codepoint = windows_1252_extensions[codepoint - 0x80];
        if (codepoint < 0x80) {
            decoded.push_back((char)codepoint);
        } else if (codepoint < 0x800) {
            decoded.push_back((char)(0xC0 | (codepoint >> 6)));
            decoded.push_back((char)(0x80 | (codepoint & 0x3F)));
        } else {
            decoded.push_back((char)(0xE0 | (codepoint >> 12)));
            decoded.push_back((char)(0x80 | ((codepoint >> 6) & 0x3F)));
            decoded.push_back((char)(0x80 | (codepoint & 0x3F)));
        }
    }
    return decoded;
}

bool avm1_to_string(const AVM1Value &value, std::string *out)
{
    switch (value.type) {
    case AVM1ValueType::Undefined:
        *out = "undefined";
        break;
    case AVM1ValueType::Null:
        *out = "null";
        break;
    case AVM1ValueType::Boolean:
        *out = value.boolean ? "true" : "false";
        break;
    case AVM1ValueType::Number: {
        char buffer[64];
        f3d_as3::avm1_format_number(value.number, buffer, sizeof(buffer));
        *out = buffer;
        break;
    }
    case AVM1ValueType::String:
        *out = value.string;
        break;
    case AVM1ValueType::Object:
        if (value.object_id < g_state.avm1_objects.size() &&
            g_state.avm1_objects[value.object_id].is_array) {
            const AVM1Object &array = g_state.avm1_objects[value.object_id];
            out->clear();
            for (uint32_t i = 0; i < array.array_length; ++i) {
                if (i) out->push_back(',');
                auto item = array.properties.find(std::to_string(i));
                if (item != array.properties.end() &&
                    item->second.type != AVM1ValueType::Undefined &&
                    item->second.type != AVM1ValueType::Null) {
                    std::string part;
                    if (item->second.type == AVM1ValueType::Object &&
                        item->second.object_id < g_state.avm1_objects.size() &&
                        g_state.avm1_objects[item->second.object_id].is_array) {
                        part = "";
                    } else if (!avm1_to_string(item->second, &part)) {
                        return false;
                    }
                    if (part.size() > kMaxAVM1StringBytes - out->size()) return false;
                    out->append(part);
                }
                if (out->size() > kMaxAVM1StringBytes) return false;
            }
        } else {
            *out = "[object Object]";
        }
        break;
    case AVM1ValueType::Function:
        *out = "[function]";
        break;
    case AVM1ValueType::MovieClip:
        *out = "_level0";
        break;
    }
    return out->size() <= kMaxAVM1StringBytes;
}

double avm1_to_number(const AVM1Value &value)
{
    switch (value.type) {
    case AVM1ValueType::Undefined:
        return g_state.swf_version <= 6 ? 0.0 : std::numeric_limits<double>::quiet_NaN();
    case AVM1ValueType::Null:
        return 0.0;
    case AVM1ValueType::Boolean:
        return value.boolean ? 1.0 : 0.0;
    case AVM1ValueType::Number:
        return value.number;
    case AVM1ValueType::String: {
        const char *start = value.string.c_str();
        while (*start && isspace((unsigned char)*start)) {
            ++start;
        }
        if (!*start) {
            return 0.0;
        }
        char *end = NULL;
        double result = strtod(start, &end);
        while (*end && isspace((unsigned char)*end)) {
            ++end;
        }
        if (end == start || *end) {
            return g_state.swf_version <= 5 ? 0.0 : std::numeric_limits<double>::quiet_NaN();
        }
        return result;
    }
    case AVM1ValueType::Object:
    case AVM1ValueType::Function:
    case AVM1ValueType::MovieClip:
        return std::numeric_limits<double>::quiet_NaN();
    }
    return std::numeric_limits<double>::quiet_NaN();
}

bool avm1_to_boolean(const AVM1Value &value)
{
    switch (value.type) {
    case AVM1ValueType::Undefined:
    case AVM1ValueType::Null:
        return false;
    case AVM1ValueType::Boolean:
        return value.boolean;
    case AVM1ValueType::Number:
        return value.number != 0.0 && !isnan(value.number);
    case AVM1ValueType::String:
        if (g_state.swf_version <= 6) {
            const double num = avm1_to_number(value);
            return num != 0.0 && !isnan(num);
        }
        return !value.string.empty();
    case AVM1ValueType::Object:
    case AVM1ValueType::Function:
    case AVM1ValueType::MovieClip:
        return true;
    }
    return false;
}

static int avm1_ascii_ci_compare(const std::string &a, const std::string &b)
{
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const unsigned char ca = static_cast<unsigned char>(tolower(static_cast<unsigned char>(a[i])));
        const unsigned char cb = static_cast<unsigned char>(tolower(static_cast<unsigned char>(b[i])));
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return 0;
}

bool avm1_abstract_less(const AVM1Value &left, const AVM1Value &right)
{
    if (left.type == AVM1ValueType::String && right.type == AVM1ValueType::String) {
        if (g_state.swf_version <= 6) {
            return avm1_ascii_ci_compare(left.string, right.string) < 0;
        }
        return left.string < right.string;
    }
    double left_number = avm1_to_number(left);
    double right_number = avm1_to_number(right);
    return !isnan(left_number) && !isnan(right_number) &&
           left_number < right_number;
}

uint32_t avm1_to_uint32(const AVM1Value &value)
{
    return f3d_as3::as3_to_uint32(avm1_to_number(value));
}

int32_t avm1_to_int32(const AVM1Value &value)
{
    return f3d_as3::as3_to_int32(avm1_to_number(value));
}

bool avm1_abstract_equal(const AVM1Value &left, const AVM1Value &right)
{
    if (left.type == right.type) {
        switch (left.type) {
        case AVM1ValueType::Undefined:
        case AVM1ValueType::Null:
            return true;
        case AVM1ValueType::Boolean:
            return left.boolean == right.boolean;
        case AVM1ValueType::Number:
            return left.number == right.number;
        case AVM1ValueType::String:
            if (g_state.swf_version <= 6) {
                return avm1_ascii_ci_compare(left.string, right.string) == 0;
            }
            return left.string == right.string;
        case AVM1ValueType::Object:
        case AVM1ValueType::Function:
        case AVM1ValueType::MovieClip:
            return left.object_id == right.object_id;
        }
    }
    if ((left.type == AVM1ValueType::Null && right.type == AVM1ValueType::Undefined) ||
        (left.type == AVM1ValueType::Undefined && right.type == AVM1ValueType::Null)) {
        return true;
    }
    // Ruffle / Flash Player: null and undefined are never equal to false, 0, or "".
    if (left.type == AVM1ValueType::Null || left.type == AVM1ValueType::Undefined ||
        right.type == AVM1ValueType::Null || right.type == AVM1ValueType::Undefined) {
        return false;
    }
    if (left.type == AVM1ValueType::Boolean || right.type == AVM1ValueType::Boolean ||
        (left.type == AVM1ValueType::Number && right.type == AVM1ValueType::String) ||
        (left.type == AVM1ValueType::String && right.type == AVM1ValueType::Number)) {
        double left_number = avm1_to_number(left);
        double right_number = avm1_to_number(right);
        return !isnan(left_number) && !isnan(right_number) &&
               left_number == right_number;
    }
    return false;
}

bool avm1_pop(std::vector<AVM1Value> *stack, AVM1Value *value)
{
    if (stack->empty()) {
        if (g_state.avm1_trace_active) {
            char error[192];
            snprintf(error, sizeof(error),
                "Sous-dépassement de pile AVM1 (image %lu, opcode 0x%02X à l'offset %lu)",
                (unsigned long)(g_state.current_frame + 1),
                (unsigned)g_state.avm1_trace_opcode,
                (unsigned long)g_state.avm1_trace_offset);
            set_error(error);
            return false;
        }
        set_error("Sous-dépassement de pile AVM1");
        return false;
    }
    *value = stack->back();
    stack->pop_back();
    return true;
}

bool avm1_push(std::vector<AVM1Value> *stack, const AVM1Value &value)
{
    if (stack->size() >= kMaxAVM1Stack ||
        (value.type == AVM1ValueType::String &&
         value.string.size() > kMaxAVM1StringBytes)) {
        set_error("Limite de pile ou de chaîne AVM1 dépassée");
        return false;
    }
    stack->push_back(value);
    return true;
}

static bool avm1_iequals(const std::string &a, const std::string &b);

AVM1Value avm1_find_child_clip(uint32_t parent_id, const std::string &name)
{
    const bool case_insensitive = g_state.swf_version <= 6;
    auto names_match = [&](const std::string &candidate) {
        return candidate == name || (case_insensitive && avm1_iequals(candidate, name));
    };
    auto dynamic_children = g_state.avm1_dynamic_clip_children.find(parent_id);
    if (dynamic_children != g_state.avm1_dynamic_clip_children.end()) {
        for (auto it = dynamic_children->second.rbegin();
             it != dynamic_children->second.rend(); ++it) {
            if (*it >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &child = g_state.avm1_movieclips[*it];
            if (!child.dynamic || child.removed || child.parent_id != parent_id ||
                !names_match(child.name)) continue;
            AVM1Value value;
            value.type = AVM1ValueType::MovieClip;
            value.object_id = *it;
            return value;
        }
    }
    if (!g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
        const F3DFrame &frame = g_state.frames[g_state.current_frame];
        for (uint16_t context_id : frame.active_contexts) {
            if (context_id < g_state.avm1_movieclips.size()) {
                const AVM1MovieClip &child = g_state.avm1_movieclips[context_id];
                if (!child.removed && child.parent_id == parent_id && names_match(child.name)) {
                    AVM1Value value;
                    value.type = AVM1ValueType::MovieClip;
                    value.object_id = context_id;
                    return value;
                }
            }
        }
    }
    return avm1_undefined();
}

void avm1_index_dynamic_clip(uint32_t clip_id)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (!clip.dynamic || clip.removed) return;
    std::vector<uint32_t> &children =
        g_state.avm1_dynamic_clip_children[clip.parent_id];
    auto position = std::lower_bound(children.begin(), children.end(), clip_id);
    if (position != children.end() && *position == clip_id) return;
    children.insert(position, clip_id);
    if (clip_id >= g_state.clip_contexts.size())
        ++g_state.avm1_live_dynamic_clip_count;
}

void avm1_unindex_dynamic_clip(uint32_t clip_id)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    auto parent = g_state.avm1_dynamic_clip_children.find(clip.parent_id);
    if (parent == g_state.avm1_dynamic_clip_children.end()) return;
    std::vector<uint32_t> &children = parent->second;
    auto child = std::lower_bound(children.begin(), children.end(), clip_id);
    if (child == children.end() || *child != clip_id) return;
    children.erase(child);
    if (clip.dynamic && !clip.removed &&
        clip_id >= g_state.clip_contexts.size() &&
        g_state.avm1_live_dynamic_clip_count) {
        --g_state.avm1_live_dynamic_clip_count;
    }
    if (children.empty()) g_state.avm1_dynamic_clip_children.erase(parent);
}

std::vector<uint32_t> avm1_dynamic_child_ids(uint32_t parent_id)
{
    auto children = g_state.avm1_dynamic_clip_children.find(parent_id);
    return children == g_state.avm1_dynamic_clip_children.end()
        ? std::vector<uint32_t>() : children->second;
}

AVM1Value avm1_native_global(const std::string &name);
AVM1Value avm1_movieclip_root_value(uint32_t context_id);
void avm1_note_gap(const std::string &what);
AVM1Value avm1_resolve_movieclip(const std::string &path);
AVM1Value avm1_root_clip_value();
bool avm1_load_movie_into(const std::string &url, const AVM1Value &target);
void avm1_unload_movie(const AVM1Value &target);
bool avm1_get_member(const AVM1Value &object_value, const std::string &name, AVM1Value *value);
bool avm1_has_member(const AVM1Value &object_value, const std::string &name);
bool avm1_set_member(const AVM1Value &object_value, const std::string &name, const AVM1Value &value);
bool avm1_call_native_method(
    const AVM1Value &object, const std::string &method,
    const std::vector<AVM1Value> &args, AVM1Value *result, bool *handled);
int avm1_movieclip_property_index(const std::string &name);
bool avm1_get_movieclip_property(const AVM1Value &clip_value, int property, AVM1Value *value);
bool avm1_set_movieclip_property(const AVM1Value &clip_value, int property, const AVM1Value &value);
bool avm1_movieclip_bounds(uint32_t context_id, double *left, double *top, double *right, double *bottom);
bool v14_focusable_clip(uint32_t clip_id);
bool avm1_parse_level_name(const std::string &name, int *level_out);
AVM1Value avm1_find_level(int level);
AVM1Value avm1_get_or_create_level(int level);

AVM1Value avm1_get_variable(const std::string &name);
AVM1Value avm1_object_ref(uint32_t id);
std::vector<uint16_t> avm1_utf16_units(const std::string &text);
std::string avm1_utf16_extract(
    const std::vector<uint16_t> &units, size_t start, size_t count);
std::string avm1_utf8_from_cp(uint32_t cp);

size_t v14_active_dynamic_count()
{
    return g_state.avm1_live_dynamic_clip_count;
}

const F3DSpriteDef *v14_find_sprite(uint16_t cid)
{
    auto it = g_state.v14_sprites.find(cid);
    return it == g_state.v14_sprites.end() ? NULL : &it->second;
}

const F3DButtonDef *v14_find_button(uint16_t cid)
{
    auto it = g_state.v14_buttons.find(cid);
    return it == g_state.v14_buttons.end() ? NULL : &it->second;
}

const F3DEditTextDef *v14_find_edit_text(uint16_t cid)
{
    auto it = g_state.v14_edit_texts.find(cid);
    return it == g_state.v14_edit_texts.end() ? NULL : &it->second;
}

const F3DGraphicDef *v14_find_graphic(uint16_t cid)
{
    auto it = g_state.v14_graphics.find(cid);
    return it == g_state.v14_graphics.end() ? NULL : &it->second;
}

F3DMatrix2D v14_compose_matrix(const F3DMatrix2D &p, const F3DMatrix2D &l)
{
    return {
        p.a * l.a + p.c * l.b,
        p.b * l.a + p.d * l.b,
        p.a * l.c + p.c * l.d,
        p.b * l.c + p.d * l.d,
        p.a * l.tx + p.c * l.ty + p.tx,
        p.b * l.tx + p.d * l.ty + p.ty,
    };
}

F3DMatrix2D v14_invert_matrix(const F3DMatrix2D &m)
{
    const double det = (double)m.a * m.d - (double)m.b * m.c;
    if (fabs(det) < 1e-9) return {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    const double inv = 1.0 / det;
    return {
        (float)(m.d * inv),
        (float)(-m.b * inv),
        (float)(-m.c * inv),
        (float)(m.a * inv),
        (float)(((double)m.c * m.ty - (double)m.d * m.tx) * inv),
        (float)(((double)m.b * m.tx - (double)m.a * m.ty) * inv),
    };
}

F3DColorTransform v14_compose_cxform(const F3DColorTransform &p, const F3DColorTransform &l)
{
    auto div256 = [](int v) -> int16_t {
        return (int16_t)(v >= 0 ? v / 256 : -((-v) / 256));
    };
    return {
        div256((int)p.mr * l.mr), div256((int)p.mg * l.mg),
        div256((int)p.mb * l.mb), div256((int)p.ma * l.ma),
        (int16_t)(div256((int)p.ar * l.mr) + l.ar),
        (int16_t)(div256((int)p.ag * l.mg) + l.ag),
        (int16_t)(div256((int)p.ab * l.mb) + l.ab),
        (int16_t)(div256((int)p.aa * l.ma) + l.aa),
    };
}

uint32_t v14_apply_cxform(uint32_t color, const F3DColorTransform &cx)
{
    auto ch = [&](int c, int16_t m, int16_t a) -> uint32_t {
        int scaled = (c * m) >= 0 ? (c * m) / 256 : -((-(c * m)) / 256);
        int res = std::max(0, std::min(255, scaled + a));
        return (uint32_t)res;
    };
    return (ch((color >> 24) & 0xFF, cx.ma ? cx.mr : cx.mr, cx.ar) << 24) |
           (ch((color >> 16) & 0xFF, cx.mg, cx.ag) << 16) |
           (ch((color >> 8) & 0xFF, cx.mb, cx.ab) << 8) |
           ch(color & 0xFF, cx.ma, cx.aa);
}

bool v14_matrix_equals(const F3DMatrix2D &a, const F3DMatrix2D &b)
{
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d && a.tx == b.tx && a.ty == b.ty;
}

bool v14_cxform_equals(const F3DColorTransform &a, const F3DColorTransform &b)
{
    return a.mr == b.mr && a.mg == b.mg && a.mb == b.mb && a.ma == b.ma &&
           a.ar == b.ar && a.ag == b.ag && a.ab == b.ab && a.aa == b.aa;
}

void v14_init_clip_transform_from_matrix(AVM1MovieClip &clip, const F3DMatrix2D &m)
{
    if (!clip.matrix_override) clip.placement_matrix = m;
    if (!clip.x_override) clip.x = m.tx;
    if (!clip.y_override) clip.y = m.ty;
    const double det = (double)m.a * (double)m.d - (double)m.b * (double)m.c;
    double sx = hypot((double)m.a, (double)m.b) * 100.0;
    double sy = hypot((double)m.c, (double)m.d) * 100.0;
    double rot = atan2((double)m.b, (double)m.a) * 180.0 / 3.14159265358979323846;
    if (det < 0.0) {
        if (m.a >= 0.0f && m.d < 0.0f && fabs((double)m.b) < 1e-6) {
            sy = -sy;
            rot = 0.0;
        } else {
            sx = -sx;
            rot = atan2(-(double)m.b, -(double)m.a) * 180.0 / 3.14159265358979323846;
        }
    }
    if (!clip.xscale_override) clip.xscale = sx;
    if (!clip.yscale_override) clip.yscale = sy;
    if (!clip.rotation_override) clip.rotation = rot;
}

F3DMatrix2D v14_clip_local_matrix(const AVM1MovieClip &clip)
{
    if (clip.matrix_override) {
        return clip.placement_matrix;
    }
    if (!clip.xscale_override && !clip.yscale_override && !clip.rotation_override) {
        F3DMatrix2D m = clip.placement_matrix;
        m.tx = (float)(clip.x_override ? clip.x : m.tx);
        m.ty = (float)(clip.y_override ? clip.y : m.ty);
        return m;
    }
    const double rad = clip.rotation * 3.14159265358979323846 / 180.0;
    const double cos_r = cos(rad);
    const double sin_r = sin(rad);
    const double sx = clip.xscale / 100.0;
    const double sy = clip.yscale / 100.0;
    return {
        (float)(cos_r * sx),
        (float)(sin_r * sx),
        (float)(-sin_r * sy),
        (float)(cos_r * sy),
        (float)clip.x,
        (float)clip.y,
    };
}

F3DMatrix2D v14_clip_world_matrix(uint32_t clip_id)
{
    F3DMatrix2D m = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    uint32_t chain[64];
    size_t count = 0;
    uint32_t cur = clip_id;
    while (cur != 0 && cur < g_state.avm1_movieclips.size() && count < 64) {
        chain[count++] = cur;
        cur = g_state.avm1_movieclips[cur].parent_id;
    }
    for (size_t i = count; i > 0; --i) {
        m = v14_compose_matrix(m, v14_clip_local_matrix(g_state.avm1_movieclips[chain[i - 1]]));
    }
    return m;
}

uint32_t v14_alloc_clip(AVM1MovieClip &&clip)
{
    if (!g_state.free_clip_ids.empty() &&
        (g_state.avm1_movieclips.size() >= 65535 || g_state.free_clip_ids.size() > 512)) {
        uint32_t id = g_state.free_clip_ids.front();
        g_state.free_clip_ids.pop_front();
        if (id > 0 && id < g_state.avm1_movieclips.size() && g_state.avm1_movieclips[id].removed) {
            avm1_unindex_dynamic_clip(id);
            g_state.avm1_movieclips[id] = std::move(clip);
            avm1_index_dynamic_clip(id);
            return id;
        }
    }
    if (g_state.avm1_movieclips.size() >= 65535) return UINT32_MAX;
    g_state.avm1_movieclips.push_back(std::move(clip));
    const uint32_t id = (uint32_t)(g_state.avm1_movieclips.size() - 1);
    avm1_index_dynamic_clip(id);
    return id;
}

void v14_remove_clip_recursive(uint32_t clip_id)
{
    if (clip_id == 0 || clip_id >= g_state.avm1_movieclips.size()) return;
    if (g_state.avm1_movieclips[clip_id].removed) return;
    std::vector<uint32_t> work;
    work.push_back(clip_id);
    auto mark_removed = [&](uint32_t id) {
        AVM1MovieClip &c = g_state.avm1_movieclips[id];
        if (c.removed) return false;
        avm1_unindex_dynamic_clip(id);
        c.removed = true;
        c.visible = false;
        if (id >= g_state.clip_contexts.size()) {
            g_state.free_clip_ids.push_back(id);
        }
        return true;
    };
    mark_removed(clip_id);
    for (size_t idx = 0; idx < work.size(); ++idx) {
        const uint32_t cur = work[idx];
        auto indexed_children = g_state.avm1_dynamic_clip_children.find(cur);
        if (indexed_children != g_state.avm1_dynamic_clip_children.end()) {
            const std::vector<uint32_t> children = indexed_children->second;
            for (uint32_t cid : children) {
                if (cid > 0 && cid < g_state.avm1_movieclips.size() &&
                    mark_removed(cid)) {
                    work.push_back(cid);
                }
            }
        }
        for (const auto &kv : g_state.avm1_movieclips[cur].timeline_children) {
            uint32_t cid = kv.second;
            if (cid > 0 && cid < g_state.avm1_movieclips.size() && mark_removed(cid)) {
                work.push_back(cid);
            }
        }
        g_state.avm1_movieclips[cur].timeline_children.clear();
    }
}

void v14_sync_clip_frame(uint32_t clip_id, uint32_t frame_index, bool queue_actions)
{
    if (!g_state.has_v14_tree || clip_id >= g_state.avm1_movieclips.size()) return;
    const uint16_t sprite_cid = clip_id == 0 ? 0 : g_state.avm1_movieclips[clip_id].character_id;
    const F3DSpriteDef *sdef = v14_find_sprite(sprite_cid);
    if (!sdef || sdef->frames.empty()) return;
    frame_index %= (uint32_t)sdef->frames.size();
    if (g_state.avm1_movieclips[clip_id].last_synced_frame == (int32_t)frame_index) return;
    g_state.avm1_movieclips[clip_id].last_synced_frame = (int32_t)frame_index;
    if (queue_actions) g_state.avm1_movieclips[clip_id].frame_action_pending = true;

    const F3DSpriteFrameDef &sframe = sdef->frames[frame_index];
    std::map<uint16_t, const F3DPlacementDef *> target_by_depth;
    for (const F3DPlacementDef &pl : sframe.placements) {
        if (pl.kind == 1 || pl.kind == 2 || pl.kind == 3 || pl.kind == 4) {
            target_by_depth[pl.depth] = &pl;
        }
    }
    std::vector<uint16_t> to_remove;
    for (const auto &kv : g_state.avm1_movieclips[clip_id].timeline_children) {
        auto found = target_by_depth.find(kv.first);
        if (found == target_by_depth.end() ||
            kv.second >= g_state.avm1_movieclips.size() ||
            g_state.avm1_movieclips[kv.second].removed ||
            (g_state.avm1_movieclips[kv.second].character_id != found->second->character_id &&
             !(g_state.avm1_movieclips[kv.second].kind == 3 && found->second->kind == 3))) {
            to_remove.push_back(kv.first);
        }
    }
    for (uint16_t d : to_remove) {
        uint32_t old_id = g_state.avm1_movieclips[clip_id].timeline_children[d];
        g_state.avm1_movieclips[clip_id].timeline_children.erase(d);
        v14_remove_clip_recursive(old_id);
    }
    for (const auto &kv : target_by_depth) {
        const F3DPlacementDef &pl = *kv.second;
        auto existing = g_state.avm1_movieclips[clip_id].timeline_children.find(pl.depth);
        if (existing != g_state.avm1_movieclips[clip_id].timeline_children.end()) {
            uint32_t child_id = existing->second;
            if (child_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &child = g_state.avm1_movieclips[child_id];
                child.character_id = pl.character_id;
                child.clip_depth = pl.clip_depth;
                child.blend_mode = pl.blend_mode;
                if (!v14_matrix_equals(child.last_timeline_matrix, pl.matrix)) {
                    child.last_timeline_matrix = pl.matrix;
                    if (!child.matrix_override) {
                        v14_init_clip_transform_from_matrix(child, pl.matrix);
                    }
                }
                if (!v14_cxform_equals(child.last_timeline_cxform, pl.cxform)) {
                    child.last_timeline_cxform = pl.cxform;
                    if (!child.cxform_override) {
                        child.placement_cxform = pl.cxform;
                    }
                }
                if (!pl.name().empty() && pl.name() != child.last_timeline_name) {
                    child.last_timeline_name = pl.name();
                    if (!child.name_override && child.name != pl.name()) {
                        avm1_unindex_dynamic_clip(child_id);
                        child.name = pl.name();
                        avm1_index_dynamic_clip(child_id);
                    }
                }
            }
            continue;
        }
        if (g_state.avm1_movieclips.size() >= 65535) continue;
        AVM1MovieClip child;
        child.parent_id = clip_id;
        child.character_id = pl.character_id;
        child.clip_depth = pl.clip_depth;
        child.blend_mode = pl.blend_mode;
        child.depth = pl.depth;
        child.name = pl.name();
        child.last_timeline_name = pl.name();
        child.kind = pl.kind;
        child.is_v14_node = true;
        child.dynamic = true;
        child.visible = true;
        child.placement_cxform = pl.cxform;
        child.last_timeline_cxform = pl.cxform;
        child.last_timeline_matrix = pl.matrix;
        v14_init_clip_transform_from_matrix(child, pl.matrix);
        if (pl.kind == 1) {
            const F3DSpriteDef *cdef = v14_find_sprite(pl.character_id);
            child.total_frames = cdef && !cdef->frames.empty() ? (uint32_t)cdef->frames.size() : 1;
            if (cdef) child.labels = cdef->labels;
            child.dynamic_events = pl.clip_actions();
            child.frame_action_pending = true;
        } else if (pl.kind == 2) {
            const F3DButtonDef *bdef = v14_find_button(pl.character_id);
            child.playing = false;
            if (bdef) child.dynamic_events = bdef->actions;
        } else {
            child.playing = false;
        }
        uint32_t child_id = v14_alloc_clip(std::move(child));
        if (child_id == UINT32_MAX) continue;
        g_state.avm1_movieclips[clip_id].timeline_children[pl.depth] = child_id;
        if (pl.kind == 1) {
            v14_sync_clip_frame(child_id, 0, true);
        }
    }
}

std::string v14_evaluate_edittext(const AVM1MovieClip &clip)
{
    if (clip.has_text_override) return clip.text_override;
    const F3DEditTextDef *def = v14_find_edit_text(clip.character_id);
    if (!def) return "";
    if (!def->variable.empty()) {
        auto lookup_var = [&](uint32_t scope_id, const std::string &var_name, AVM1Value *out) -> bool {
            if (scope_id < g_state.avm1_movieclips.size()) {
                const auto &props = g_state.avm1_movieclips[scope_id].properties;
                auto it = props.find(var_name);
                if (it != props.end()) {
                    *out = it->second;
                    return true;
                }
            }
            return false;
        };
        AVM1Value v = avm1_undefined();
        bool found = false;
        const size_t sep = def->variable.find_last_of("./");
        if (sep != std::string::npos && sep + 1 < def->variable.size()) {
            AVM1Value prev_this = g_state.current_this;
            AVM1Value parent_val = {};
            parent_val.type = AVM1ValueType::MovieClip;
            parent_val.object_id = clip.parent_id;
            g_state.current_this = parent_val;
            AVM1Value target = avm1_resolve_movieclip(def->variable.substr(0, sep));
            g_state.current_this = prev_this;
            if (target.type == AVM1ValueType::MovieClip) {
                found = lookup_var(target.object_id, def->variable.substr(sep + 1), &v);
            }
        } else {
            found = lookup_var(clip.parent_id, def->variable, &v);
            if (!found && clip.parent_id != 0) found = lookup_var(0, def->variable, &v);
        }
        if (!found) {
            AVM1Value prev_this = g_state.current_this;
            AVM1Value parent_val = {};
            parent_val.type = AVM1ValueType::MovieClip;
            parent_val.object_id = clip.parent_id;
            g_state.current_this = parent_val;
            v = avm1_get_variable(def->variable);
            g_state.current_this = prev_this;
            if (v.type == AVM1ValueType::MovieClip &&
                v.object_id < g_state.avm1_movieclips.size() &&
                g_state.avm1_movieclips[v.object_id].kind == 4) {
                v = avm1_undefined();
            }
        }
        if (v.type != AVM1ValueType::Undefined && v.type != AVM1ValueType::Null) {
            std::string s;
            if (avm1_to_string(v, &s)) return s;
        }
    }
    return def->initial_text;
}

void v14_accumulate_bounds(
    uint32_t clip_id,
    const F3DMatrix2D &mat,
    bool ignore_clip_visibility,
    double *left, double *top, double *right, double *bottom,
    bool *found)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (clip.removed || (!ignore_clip_visibility && !clip.visible)) return;

    auto expand_rect = [&](const F3DMatrix2D &m, float x0, float y0, float x1, float y1) {
        const float xs[4] = {x0, x1, x0, x1};
        const float ys[4] = {y0, y0, y1, y1};
        for (int i = 0; i < 4; ++i) {
            double wx = (double)m.a * xs[i] + (double)m.c * ys[i] + (double)m.tx;
            double wy = (double)m.b * xs[i] + (double)m.d * ys[i] + (double)m.ty;
            *left = std::min(*left, wx);
            *right = std::max(*right, wx);
            *top = std::min(*top, wy);
            *bottom = std::max(*bottom, wy);
            *found = true;
        }
    };

    if (clip.kind == 2) {
        const F3DButtonDef *bdef = v14_find_button(clip.character_id);
        if (!bdef) return;
        uint8_t mask = 0x08;
        bool has_hit = std::any_of(bdef->records.begin(), bdef->records.end(),
            [](const F3DButtonRecordDef &r) { return (r.state_mask & 0x08) != 0; });
        if (!has_hit) mask = 0x07;
        for (const F3DButtonRecordDef &rec : bdef->records) {
            if (!(rec.state_mask & mask)) continue;
            F3DMatrix2D rm = v14_compose_matrix(mat, rec.matrix);
            if (const F3DGraphicDef *g = v14_find_graphic(rec.character_id)) {
                expand_rect(rm, g->x_min / 20.0f, g->y_min / 20.0f, g->x_max / 20.0f, g->y_max / 20.0f);
            } else if (const F3DSpriteDef *sd = v14_find_sprite(rec.character_id)) {
                if (!sd->frames.empty()) {
                    for (const F3DPlacementDef &pl : sd->frames[0].placements) {
                        if (pl.clip_depth > pl.depth) continue;
                        if (const F3DGraphicDef *sg = v14_find_graphic(pl.character_id)) {
                            F3DMatrix2D sm = v14_compose_matrix(rm, pl.matrix);
                            expand_rect(sm, sg->x_min / 20.0f, sg->y_min / 20.0f, sg->x_max / 20.0f, sg->y_max / 20.0f);
                        }
                    }
                }
            }
        }
        return;
    }
    if (clip.kind == 3) {
        if (const F3DGraphicDef *g = v14_find_graphic(clip.character_id)) {
            expand_rect(mat, g->x_min / 20.0f, g->y_min / 20.0f, g->x_max / 20.0f, g->y_max / 20.0f);
        }
        return;
    }
    if (clip.kind == 4) {
        if (clip.text_props.is_dynamic) {
            expand_rect(mat, 0.0f, 0.0f, (float)clip.text_props.width, (float)clip.text_props.height);
        } else if (const F3DEditTextDef *et = v14_find_edit_text(clip.character_id)) {
            expand_rect(mat, et->x_min / 20.0f, et->y_min / 20.0f, et->x_max / 20.0f, et->y_max / 20.0f);
        }
        return;
    }
    for (const AVM1DrawQuad &q : clip.draw_state.quads) {
        for (int i = 0; i < 4; ++i) {
            double wx = (double)mat.a * q.x[i] + (double)mat.c * q.y[i] + (double)mat.tx;
            double wy = (double)mat.b * q.x[i] + (double)mat.d * q.y[i] + (double)mat.ty;
            *left = std::min(*left, wx);
            *right = std::max(*right, wx);
            *top = std::min(*top, wy);
            *bottom = std::max(*bottom, wy);
            *found = true;
        }
    }

    const uint16_t sprite_cid = clip_id == 0 ? 0 : clip.character_id;
    if (const F3DSpriteDef *sdef = v14_find_sprite(sprite_cid)) {
        if (!sdef->frames.empty()) {
            const F3DSpriteFrameDef &sfr = sdef->frames[clip.current_frame % sdef->frames.size()];
            for (const F3DPlacementDef &pl : sfr.placements) {
                if (pl.kind == 0) {
                    if (const F3DGraphicDef *g = v14_find_graphic(pl.character_id)) {
                        F3DMatrix2D gm = v14_compose_matrix(mat, pl.matrix);
                        expand_rect(gm, g->x_min / 20.0f, g->y_min / 20.0f, g->x_max / 20.0f, g->y_max / 20.0f);
                    }
                }
            }
        }
    }
    auto children_it = g_state.avm1_dynamic_clip_children.find(clip_id);
    if (children_it != g_state.avm1_dynamic_clip_children.end()) {
        for (uint32_t child_id : children_it->second) {
            if (child_id >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &child = g_state.avm1_movieclips[child_id];
            if (child.removed || !child.visible || child.is_runtime_mask) continue;
            if (child.clip_depth > (uint16_t)std::max<int32_t>(0, child.depth)) continue;
            F3DMatrix2D cm = v14_compose_matrix(mat, v14_clip_local_matrix(child));
            v14_accumulate_bounds(child_id, cm, false, left, top, right, bottom, found);
        }
    }
}

bool v14_compute_clip_bounds(
    uint32_t clip_id, bool world_space, bool ignore_self_visibility,
    double *left, double *top, double *right, double *bottom)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return false;
    if (g_state.avm1_movieclips[clip_id].removed) return false;
    if (!ignore_self_visibility && !g_state.avm1_movieclips[clip_id].visible) return false;
    *left = *top = std::numeric_limits<double>::infinity();
    *right = *bottom = -std::numeric_limits<double>::infinity();
    bool found = false;
    F3DMatrix2D start_mat = world_space
        ? v14_clip_world_matrix(clip_id)
        : v14_clip_local_matrix(g_state.avm1_movieclips[clip_id]);
    if (!world_space) {
        start_mat = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        const AVM1MovieClip &c = g_state.avm1_movieclips[clip_id];
        const double sx = c.xscale / 100.0;
        const double sy = c.yscale / 100.0;
        start_mat.a = (float)sx;
        start_mat.d = (float)sy;
    }
    v14_accumulate_bounds(clip_id, start_mat, ignore_self_visibility, left, top, right, bottom, &found);
    return found && *left <= *right && *top <= *bottom;
}

static bool v14_point_in_transformed_rect(
    const F3DMatrix2D &m,
    double x0, double y0, double x1, double y1,
    double px, double py)
{
    const double det = (double)m.a * (double)m.d - (double)m.b * (double)m.c;
    if (fabs(det) < 1e-9) return false;
    const double dx = px - (double)m.tx;
    const double dy = py - (double)m.ty;
    const double lx = ((double)m.d * dx - (double)m.c * dy) / det;
    const double ly = (-(double)m.b * dx + (double)m.a * dy) / det;
    return lx >= std::min(x0, x1) && lx <= std::max(x0, x1) &&
           ly >= std::min(y0, y1) && ly <= std::max(y0, y1);
}

static bool v14_point_in_triangle(
    double px, double py,
    double ax, double ay, double bx, double by, double cx, double cy)
{
    const double d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
    const double d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
    const double d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
    const bool has_neg = (d1 < 0.0) || (d2 < 0.0) || (d3 < 0.0);
    const bool has_pos = (d1 > 0.0) || (d2 > 0.0) || (d3 > 0.0);
    return !(has_neg && has_pos);
}

bool v14_hit_test_point_recursive(
    uint32_t clip_id, const F3DMatrix2D &mat,
    double px, double py, int depth, bool is_mask_query = false)
{
    if (depth > 64 || clip_id >= g_state.avm1_movieclips.size()) return false;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (clip.removed || (!is_mask_query && (!clip.visible || clip.is_runtime_mask))) return false;
    if (!is_mask_query && clip.runtime_mask_clip_id > 0 &&
        clip.runtime_mask_clip_id < g_state.avm1_movieclips.size() &&
        !g_state.avm1_movieclips[clip.runtime_mask_clip_id].removed) {
        const uint32_t mask_id = clip.runtime_mask_clip_id;
        if (!v14_hit_test_point_recursive(
                mask_id, v14_clip_world_matrix(mask_id), px, py, depth + 1, true)) {
            return false;
        }
    }

    if (clip.kind == 2) {
        const F3DButtonDef *bdef = v14_find_button(clip.character_id);
        if (!bdef) return false;
        uint8_t mask = 0x08;
        bool has_hit = std::any_of(bdef->records.begin(), bdef->records.end(),
            [](const F3DButtonRecordDef &r) { return (r.state_mask & 0x08) != 0; });
        if (!has_hit) {
        bool has_up = false;
        for (const F3DButtonRecordDef &rec : bdef->records) {
            if (rec.state_mask & 0x01) {
                has_up = true;
                break;
            }
        }
        mask = has_up ? 0x01 : 0x07;
    }
        for (const F3DButtonRecordDef &rec : bdef->records) {
            if (!(rec.state_mask & mask)) continue;
            const F3DMatrix2D rm = v14_compose_matrix(mat, rec.matrix);
            if (const F3DGraphicDef *g = v14_find_graphic(rec.character_id)) {
                if (v14_point_in_transformed_rect(
                        rm, g->x_min / 20.0, g->y_min / 20.0,
                        g->x_max / 20.0, g->y_max / 20.0, px, py)) {
                    return true;
                }
            } else if (const F3DSpriteDef *sd = v14_find_sprite(rec.character_id)) {
                if (!sd->frames.empty()) {
                    for (const F3DPlacementDef &pl : sd->frames[0].placements) {
                        if (pl.clip_depth > pl.depth) continue;
                        if (const F3DGraphicDef *sg = v14_find_graphic(pl.character_id)) {
                            const F3DMatrix2D sm = v14_compose_matrix(rm, pl.matrix);
                            if (v14_point_in_transformed_rect(
                                    sm, sg->x_min / 20.0, sg->y_min / 20.0,
                                    sg->x_max / 20.0, sg->y_max / 20.0, px, py)) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
        return false;
    }
    if (clip.kind == 3) {
        if (const F3DGraphicDef *g = v14_find_graphic(clip.character_id)) {
            return v14_point_in_transformed_rect(
                mat, g->x_min / 20.0, g->y_min / 20.0,
                g->x_max / 20.0, g->y_max / 20.0, px, py);
        }
        return false;
    }
    if (clip.kind == 4) {
        if (clip.text_props.is_dynamic) {
            return v14_point_in_transformed_rect(
                mat, 0.0, 0.0,
                (double)clip.text_props.width, (double)clip.text_props.height,
                px, py);
        } else if (const F3DEditTextDef *et = v14_find_edit_text(clip.character_id)) {
            return v14_point_in_transformed_rect(
                mat, et->x_min / 20.0, et->y_min / 20.0,
                et->x_max / 20.0, et->y_max / 20.0, px, py);
        }
        return false;
    }
    for (const AVM1DrawQuad &q : clip.draw_state.quads) {
        if ((q.color & 0xFFu) == 0) continue;
        double wx[4], wy[4];
        for (int i = 0; i < 4; ++i) {
            wx[i] = (double)mat.a * q.x[i] + (double)mat.c * q.y[i] + (double)mat.tx;
            wy[i] = (double)mat.b * q.x[i] + (double)mat.d * q.y[i] + (double)mat.ty;
        }
        if (v14_point_in_triangle(px, py, wx[0], wy[0], wx[1], wy[1], wx[2], wy[2]) ||
            v14_point_in_triangle(px, py, wx[0], wy[0], wx[2], wy[2], wx[3], wy[3])) {
            return true;
        }
    }
    if (clip.timeline_children.empty()) {
        const uint16_t sprite_cid = clip_id == 0 ? 0 : clip.character_id;
        if (const F3DSpriteDef *sdef = v14_find_sprite(sprite_cid)) {
            if (!sdef->frames.empty()) {
                const F3DSpriteFrameDef &sfr = sdef->frames[clip.current_frame % sdef->frames.size()];
                for (const F3DPlacementDef &pl : sfr.placements) {
                    if (pl.kind == 3 && pl.clip_depth <= pl.depth) {
                        if (const F3DGraphicDef *g = v14_find_graphic(pl.character_id)) {
                            const F3DMatrix2D gm = v14_compose_matrix(mat, pl.matrix);
                            if (v14_point_in_transformed_rect(
                                    gm, g->x_min / 20.0, g->y_min / 20.0,
                                    g->x_max / 20.0, g->y_max / 20.0, px, py)) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    auto children_it = g_state.avm1_dynamic_clip_children.find(clip_id);
    if (children_it != g_state.avm1_dynamic_clip_children.end()) {
        struct HitMaskBounds {
            uint32_t clip_id;
            int32_t depth;
            uint16_t clip_depth;
            bool bounds_computed;
            bool bounds_valid;
            double left;
            double top;
            double right;
            double bottom;
        };
        std::vector<HitMaskBounds> masks;
        for (uint32_t sibling_id : children_it->second) {
            if (sibling_id >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &sibling = g_state.avm1_movieclips[sibling_id];
            if (!sibling.removed &&
                sibling.clip_depth > (uint16_t)std::max<int32_t>(0, sibling.depth)) {
                masks.push_back({sibling_id, sibling.depth, sibling.clip_depth,
                                 false, false, 0.0, 0.0, 0.0, 0.0});
            }
        }
        for (uint32_t child_id : children_it->second) {
            if (child_id >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &child = g_state.avm1_movieclips[child_id];
            if (!child.removed && child.visible && !child.is_runtime_mask &&
                child.clip_depth <= (uint16_t)std::max<int32_t>(0, child.depth)) {
                bool masked_out = false;
                for (HitMaskBounds &mask : masks) {
                    if (mask.depth >= child.depth || child.depth > mask.clip_depth) continue;
                    if (!mask.bounds_computed) {
                        mask.bounds_computed = true;
                        mask.bounds_valid = v14_compute_clip_bounds(
                            mask.clip_id, true, true,
                            &mask.left, &mask.top, &mask.right, &mask.bottom);
                    }
                    if (!mask.bounds_valid ||
                        px < mask.left || px > mask.right ||
                        py < mask.top || py > mask.bottom) {
                        masked_out = true;
                        break;
                    }
                }
                if (masked_out) continue;
                const F3DMatrix2D cm = v14_compose_matrix(mat, v14_clip_local_matrix(child));
                if (v14_hit_test_point_recursive(child_id, cm, px, py, depth + 1, is_mask_query)) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool v14_hit_test_point(uint32_t clip_id, double px, double py)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return false;
    uint32_t cur = clip_id;
    for (int guard = 0; guard < 64 && cur < g_state.avm1_movieclips.size(); ++guard) {
        const AVM1MovieClip &anc = g_state.avm1_movieclips[cur];
        if (anc.removed || !anc.visible || anc.is_runtime_mask) return false;
        if (anc.runtime_mask_clip_id > 0 &&
            anc.runtime_mask_clip_id < g_state.avm1_movieclips.size() &&
            !g_state.avm1_movieclips[anc.runtime_mask_clip_id].removed) {
            const uint32_t mask_id = anc.runtime_mask_clip_id;
            if (!v14_hit_test_point_recursive(
                    mask_id, v14_clip_world_matrix(mask_id), px, py, 1, true)) {
                return false;
            }
        }
        if (cur == 0) break;
        cur = anc.parent_id;
    }
    return v14_hit_test_point_recursive(
        clip_id, v14_clip_world_matrix(clip_id), px, py, 0);
}

bool avm1_parse_level_name(const std::string &name, int *level_out)
{
    if (name.size() < 7 || name.compare(0, 6, "_level") != 0) return false;
    for (size_t i = 6; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return false;
    }
    int parsed = atoi(name.c_str() + 6);
    if (parsed < 0) return false;
    if (level_out) *level_out = parsed;
    return true;
}

AVM1Value avm1_find_level(int level)
{
    if (level == 0) return avm1_root_clip_value();
    auto it = g_state.avm1_levels.find(level);
    if (it == g_state.avm1_levels.end()) return avm1_undefined();
    if (it->second >= g_state.avm1_movieclips.size() ||
        g_state.avm1_movieclips[it->second].removed) {
        g_state.avm1_levels.erase(it);
        return avm1_undefined();
    }
    AVM1Value v = {};
    v.type = AVM1ValueType::MovieClip;
    v.object_id = it->second;
    return v;
}

AVM1Value avm1_get_or_create_level(int level)
{
    if (level <= 0) return avm1_root_clip_value();
    AVM1Value existing = avm1_find_level(level);
    if (existing.type == AVM1ValueType::MovieClip) return existing;
    if (g_state.avm1_movieclips.size() >= 65535) return avm1_undefined();
    AVM1MovieClip created;
    created.parent_id = 0;
    created.name = "_level" + std::to_string(level);
    created.depth = 1000000 + level;
    created.depth_override = true;
    created.visible = true;
    created.dynamic = true;
    created.is_v14_node = g_state.has_v14_tree;
    g_state.avm1_movieclips.push_back(std::move(created));
    const uint32_t id = (uint32_t)g_state.avm1_movieclips.size() - 1;
    avm1_index_dynamic_clip(id);
    g_state.avm1_levels[level] = id;
    AVM1Value v = {};
    v.type = AVM1ValueType::MovieClip;
    v.object_id = id;
    return v;
}

static bool avm1_iequals(const std::string &a, const std::string &b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return false;
    }
    return true;
}

template <typename MapType>
static typename MapType::const_iterator avm1_find_key_swf_aware(
    const MapType &map, const std::string &name)
{
    auto it = map.find(name);
    if (it != map.end() || g_state.swf_version > 6) return it;
    for (auto scan = map.begin(); scan != map.end(); ++scan) {
        if (avm1_iequals(scan->first, name)) return scan;
    }
    return map.end();
}

template <typename MapType>
static typename MapType::iterator avm1_find_key_swf_aware_mut(
    MapType &map, const std::string &name)
{
    auto it = map.find(name);
    if (it != map.end() || g_state.swf_version > 6) return it;
    for (auto scan = map.begin(); scan != map.end(); ++scan) {
        if (avm1_iequals(scan->first, name)) return scan;
    }
    return map.end();
}

AVM1Value avm1_get_variable(const std::string &name)
{
    for (auto scope = g_state.avm1_local_scopes.rbegin();
         scope != g_state.avm1_local_scopes.rend(); ++scope) {
        for (const AVM1Variable &variable : (*scope)->variables) {
            if (variable.name == name) return variable.value;
        }
    }
    for (auto scope = g_state.avm1_with_scopes.rbegin();
         scope != g_state.avm1_with_scopes.rend(); ++scope) {
        AVM1Value scoped_value;
        if (!avm1_get_member(*scope, name, &scoped_value)) return avm1_undefined();
        if (scoped_value.type != AVM1ValueType::Undefined ||
            avm1_has_member(*scope, name)) return scoped_value;
    }
    if (name == "_global" &&
        g_state.avm1_global_object_id < g_state.avm1_objects.size())
        return avm1_object_ref(g_state.avm1_global_object_id);
    if (name == "_root") {
        return g_state.current_this.type == AVM1ValueType::MovieClip
            ? avm1_movieclip_root_value(g_state.current_this.object_id)
            : avm1_root_clip_value();
    }
    if (name == "_level0") return avm1_root_clip_value();
    {
        int level_num = -1;
        if (avm1_parse_level_name(name, &level_num)) {
            AVM1Value lvl = avm1_find_level(level_num);
            if (lvl.type == AVM1ValueType::MovieClip) return lvl;
        }
    }
    if (name == "this") return g_state.current_this;
    if (name == "_parent" && g_state.current_this.type == AVM1ValueType::MovieClip &&
        g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
        AVM1Value parent = {};
        parent.type = AVM1ValueType::MovieClip;
        parent.object_id = g_state.avm1_movieclips[g_state.current_this.object_id].parent_id;
        return parent;
    }
    size_t separator = name.find_last_of("./");
    if (separator != std::string::npos && separator + 1 < name.size()) {
        AVM1Value target = avm1_resolve_movieclip(name.substr(0, separator));
        if (target.type == AVM1ValueType::MovieClip) {
            AVM1Value value;
            if (avm1_get_member(target, name.substr(separator + 1), &value)) return value;
        }
    }
    if (g_state.current_this.type == AVM1ValueType::MovieClip) {
        int prop_idx = avm1_movieclip_property_index(name);
        if (prop_idx >= 0) {
            AVM1Value prop_val;
            if (avm1_get_movieclip_property(g_state.current_this, prop_idx, &prop_val))
                return prop_val;
        }
        AVM1Value child = avm1_find_child_clip(g_state.current_this.object_id, name);
        if (child.type != AVM1ValueType::Undefined) return child;
        if (g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
            const auto &properties = g_state.avm1_movieclips[g_state.current_this.object_id].properties;
            auto property = avm1_find_key_swf_aware(properties, name);
            if (property != properties.end()) return property->second;
        }
    }
    if (g_state.active_defining_clip_id < g_state.avm1_movieclips.size() &&
        (g_state.current_this.type != AVM1ValueType::MovieClip ||
         g_state.current_this.object_id != g_state.active_defining_clip_id)) {
        AVM1Value child = avm1_find_child_clip(g_state.active_defining_clip_id, name);
        if (child.type != AVM1ValueType::Undefined) return child;
        const auto &properties = g_state.avm1_movieclips[g_state.active_defining_clip_id].properties;
        auto property = avm1_find_key_swf_aware(properties, name);
        if (property != properties.end()) return property->second;
    }
    if (!g_state.avm1_movieclips.empty() &&
        (g_state.current_this.type != AVM1ValueType::MovieClip ||
         g_state.current_this.object_id != 0)) {
        const auto &root_props = g_state.avm1_movieclips[0].properties;
        auto property = avm1_find_key_swf_aware(root_props, name);
        if (property != root_props.end()) return property->second;
    }
    if (g_state.avm1_global_object_id < g_state.avm1_objects.size()) {
        AVM1Value global_value;
        if (avm1_get_member(avm1_object_ref(g_state.avm1_global_object_id),
                            name, &global_value) &&
            global_value.type != AVM1ValueType::Undefined) return global_value;
    }
    auto var_it = avm1_find_key_swf_aware(g_state.avm1_variables, name);
    if (var_it != g_state.avm1_variables.end()) {
        return var_it->second;
    }
    if (name == "Math" && g_state.avm1_math_object_id < g_state.avm1_objects.size()) {
        AVM1Value math;
        math.type = AVM1ValueType::Object;
        math.object_id = g_state.avm1_math_object_id;
        return math;
    }
    AVM1Value native = avm1_native_global(name);
    if (native.type != AVM1ValueType::Undefined) return native;
    return avm1_undefined();
}

bool avm1_set_variable(const std::string &name, const AVM1Value &value)
{
    if (name.size() > kMaxAVM1StringBytes) {
        set_error("Nom de variable AVM1 trop long");
        return false;
    }
    for (auto scope = g_state.avm1_local_scopes.rbegin();
         scope != g_state.avm1_local_scopes.rend(); ++scope) {
        for (AVM1Variable &variable : (*scope)->variables) {
            if (variable.name == name) {
                variable.value = value;
                return true;
            }
        }
    }
    for (auto scope = g_state.avm1_with_scopes.rbegin();
         scope != g_state.avm1_with_scopes.rend(); ++scope) {
        AVM1Value scoped_value;
        if (!avm1_get_member(*scope, name, &scoped_value)) return false;
        if (scoped_value.type != AVM1ValueType::Undefined ||
            avm1_has_member(*scope, name))
            return avm1_set_member(*scope, name, value);
    }
    size_t separator = name.find_last_of("./");
    if (separator != std::string::npos && separator + 1 < name.size()) {
        AVM1Value target = avm1_resolve_movieclip(name.substr(0, separator));
        if (target.type == AVM1ValueType::MovieClip) {
            return avm1_set_member(target, name.substr(separator + 1), value);
        }
    }
    if (g_state.current_this.type == AVM1ValueType::MovieClip &&
        g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
        int prop_idx = avm1_movieclip_property_index(name);
        if (prop_idx >= 0) {
            return avm1_set_movieclip_property(g_state.current_this, prop_idx, value);
        }
        AVM1MovieClip &clip = g_state.avm1_movieclips[g_state.current_this.object_id];
        auto found = avm1_find_key_swf_aware_mut(clip.properties, name);
        if (found == clip.properties.end()) {
            if (g_state.avm1_clip_property_count >= kMaxAVM1ObjectProperties) {
                set_error("Trop de variables MovieClip AVM1");
                return false;
            }
            clip.properties.emplace(name, value);
            ++g_state.avm1_clip_property_count;
        } else {
            found->second = value;
        }
        return true;
    }
    auto var_it = g_state.avm1_variables.find(name);
    if (var_it != g_state.avm1_variables.end()) {
        if (g_state.avm1_global_object_id < g_state.avm1_objects.size() &&
            !avm1_set_member(avm1_object_ref(g_state.avm1_global_object_id),
                             name, value)) return false;
        var_it->second = value;
        return true;
    }
    if (g_state.avm1_variables.size() >= kMaxAVM1Variables) {
        set_error("Trop de variables AVM1 dans le film");
        return false;
    }
    if (g_state.avm1_global_object_id < g_state.avm1_objects.size() &&
        !avm1_set_member(avm1_object_ref(g_state.avm1_global_object_id),
                         name, value)) return false;
    g_state.avm1_variables.emplace(name, value);
    return true;
}

bool avm1_define_local(const std::string &name, const AVM1Value &value)
{
    if (name.size() > kMaxAVM1StringBytes) {
        set_error("Nom DefineLocal AVM1 invalide");
        return false;
    }
    // `var x = ...` sur une timeline : Flash definit alors une variable de la timeline.
    if (g_state.avm1_local_scopes.empty()) return avm1_set_variable(name, value);
    AVM1Scope &scope = *g_state.avm1_local_scopes.back();
    for (AVM1Variable &variable : scope.variables) {
        if (variable.name == name) {
            variable.value = value;
            return true;
        }
    }
    if (scope.variables.size() >= kMaxAVM1Variables ||
        (scope.captured &&
         g_state.avm1_captured_variable_count >= kMaxAVM1CapturedVariables)) {
        set_error("Trop de variables locales AVM1");
        return false;
    }
    scope.variables.push_back({name, value});
    if (scope.captured) ++g_state.avm1_captured_variable_count;
    return true;
}

AVM1Value avm1_root_clip_value()
{
    AVM1Value value;
    value.type = AVM1ValueType::MovieClip;
    value.object_id = 0;
    return value;
}

AVM1Value avm1_movieclip_root_value(uint32_t context_id)
{
    uint32_t locked_root = 0;
    for (size_t guard = 0; context_id < g_state.avm1_movieclips.size() &&
         guard < g_state.avm1_movieclips.size(); ++guard) {
        const AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
        if (clip.lockroot) {
            locked_root = context_id;
            break;
        }
        if (context_id == 0 || clip.parent_id == context_id) break;
        context_id = clip.parent_id;
    }
    AVM1Value value = avm1_root_clip_value();
    value.object_id = locked_root;
    return value;
}

std::string avm1_movieclip_target_path(uint32_t context_id)
{
    if (context_id == 0) return "/_level0";
    std::string path;
    while (context_id > 0 && context_id < g_state.avm1_movieclips.size()) {
        const AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
        const std::string segment = clip.name.empty()
            ? std::to_string(clip.depth) : clip.name;
        path = "/" + segment + path;
        context_id = clip.parent_id;
    }
    return "/_level0" + path;
}

bool avm1_get_movieclip_property(
    const AVM1Value &clip_value, int property, AVM1Value *value)
{
    if (clip_value.type != AVM1ValueType::MovieClip ||
        clip_value.object_id >= g_state.avm1_movieclips.size()) {
        *value = avm1_undefined();
        return true;
    }
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_value.object_id];
    switch (property) {
    case 0: *value = avm1_number(clip.x); break;
    case 1: *value = avm1_number(clip.y); break;
    case 2: *value = avm1_number(clip.xscale); break;
    case 3: *value = avm1_number(clip.yscale); break;
    case 4: *value = avm1_number((double)(clip_value.object_id == 0
        ? g_state.current_frame : clip.current_frame) + 1); break;
    case 5: *value = avm1_number(clip_value.object_id == 0
        ? (double)g_state.frames.size() : (double)clip.total_frames); break;
    case 6: *value = avm1_number(clip.alpha); break;
    case 7: *value = avm1_boolean(clip.visible); break;
    case 8: {
        double l = 0, t = 0, r = 0, b = 0;
        if (g_state.has_v14_tree && v14_compute_clip_bounds(clip_value.object_id, false, true, &l, &t, &r, &b)) {
            *value = avm1_number(r - l);
        } else {
            *value = avm1_number(g_state.stage_width * fabs(clip.xscale) / 100.0);
        }
        break;
    }
    case 9: {
        double l = 0, t = 0, r = 0, b = 0;
        if (g_state.has_v14_tree && v14_compute_clip_bounds(clip_value.object_id, false, true, &l, &t, &r, &b)) {
            *value = avm1_number(b - t);
        } else {
            *value = avm1_number(g_state.stage_height * fabs(clip.yscale) / 100.0);
        }
        break;
    }
    case 10: *value = avm1_number(clip.rotation); break;
    case 11: *value = avm1_string(avm1_movieclip_target_path(clip_value.object_id)); break;
    case 12: *value = avm1_number((double)g_state.frames.size()); break;
    case 13: *value = avm1_string(clip.name); break;
    case 14: *value = avm1_string(""); break;
    case 15: *value = avm1_string(""); break;
    case 16: *value = avm1_number(1); break;
    case 17: *value = avm1_boolean(true); break;
    case 18: *value = avm1_number(0); break;
    case 19: *value = avm1_string("HIGH"); break;
    case 20:
    case 21: {
        if (g_state.has_v14_tree && clip_value.object_id != 0) {
            F3DMatrix2D wm = v14_clip_world_matrix(clip_value.object_id);
            double det = (double)wm.a * wm.d - (double)wm.b * wm.c;
            if (fabs(det) > 1e-9) {
                double dx = (double)g_state.input.pointer_x - wm.tx;
                double dy = (double)g_state.input.pointer_y - wm.ty;
                *value = avm1_number(property == 20
                    ? (wm.d * dx - wm.c * dy) / det
                    : (-wm.b * dx + wm.a * dy) / det);
                break;
            }
        }
        *value = avm1_number(property == 20 ? g_state.input.pointer_x : g_state.input.pointer_y);
        break;
    }
    default: *value = avm1_undefined(); break;
    }
    return true;
}

bool avm1_set_movieclip_property(
    const AVM1Value &clip_value, int property, const AVM1Value &value)
{
    if (clip_value.type != AVM1ValueType::MovieClip ||
        clip_value.object_id >= g_state.avm1_movieclips.size()) return true;
    AVM1MovieClip &clip = g_state.avm1_movieclips[clip_value.object_id];
    double number = avm1_to_number(value);
    if (!isfinite(number)) return true;
    switch (property) {
    case 0: clip.x = std::max(-1000000.0, std::min(1000000.0, number)); clip.x_override = true; break;
    case 1: clip.y = std::max(-1000000.0, std::min(1000000.0, number)); clip.y_override = true; break;
    case 2: clip.xscale = std::max(-10000.0, std::min(10000.0, number)); clip.xscale_override = true; break;
    case 3: clip.yscale = std::max(-10000.0, std::min(10000.0, number)); clip.yscale_override = true; break;
    case 4: {
        uint32_t frame_count = clip_value.object_id == 0
            ? (uint32_t)g_state.frames.size() : clip.total_frames;
        if (number >= 1 && number <= frame_count) {
            clip.current_frame = (uint32_t)number - 1;
            if (clip_value.object_id == 0) {
                g_state.current_frame = clip.current_frame;
                g_state.frame_actions_pending = true;
                g_state.root_frame_actions_pending = true;
            } else {
                uint32_t base_frame = 0;
                if (!g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
                    for (const F3DFrame::ActiveClip &active :
                         g_state.frames[g_state.current_frame].active_clips) {
                        if (active.context_id == clip_value.object_id) {
                            base_frame = active.frame_index;
                            break;
                        }
                    }
                }
                clip.timeline_offset = (int32_t)clip.current_frame - (int32_t)base_frame;
                clip.frame_action_pending = true;
                g_state.frame_actions_pending = true;
            }
        }
        break;
    }
    case 6: clip.alpha = std::max(0.0, std::min(100.0, number)); clip.alpha_override = true; break;
    case 7: clip.visible = avm1_to_boolean(value); break;
    case 8:
    case 9: {
        const bool is_width = (property == 8);
        if (clip.kind == 4 && clip.text_props.is_dynamic) {
            if (is_width) clip.text_props.width = std::max(0.0, number);
            else clip.text_props.height = std::max(0.0, number);
            break;
        }
        double &scale = is_width ? clip.xscale : clip.yscale;
        bool &override_flag = is_width ? clip.xscale_override : clip.yscale_override;
        const int stage_dim = is_width ? g_state.stage_width : g_state.stage_height;
        double l = 0, t = 0, r = 0, b = 0;
        double cur_dim = 0.0;
        if (g_state.has_v14_tree && fabs(scale) > 1e-6 &&
            v14_compute_clip_bounds(clip_value.object_id, false, true, &l, &t, &r, &b)) {
            cur_dim = is_width ? (r - l) : (b - t);
        }
        if (cur_dim > 1e-6) {
            const double sign = scale < 0.0 ? -1.0 : 1.0;
            scale = std::max(-10000.0, std::min(
                10000.0, sign * fabs(scale) * (std::max(0.0, number) / cur_dim)));
            override_flag = true;
        } else if (g_state.has_v14_tree && fabs(scale) <= 1e-6) {
            const double prev_scale = scale;
            const bool prev_ov = override_flag;
            scale = 100.0;
            override_flag = true;
            const bool has_bounds = v14_compute_clip_bounds(
                clip_value.object_id, false, true, &l, &t, &r, &b);
            const double base_dim = has_bounds ? (is_width ? (r - l) : (b - t)) : 0.0;
            if (base_dim > 1e-6) {
                scale = std::max(-10000.0, std::min(
                    10000.0, std::max(0.0, number) * 100.0 / base_dim));
            } else {
                scale = prev_scale;
                override_flag = prev_ov;
            }
        } else if (stage_dim > 0) {
            scale = std::max(-10000.0, std::min(10000.0, number * 100.0 / stage_dim));
            override_flag = true;
        }
        break;
    }
    case 10: clip.rotation = fmod(number, 360.0); clip.rotation_override = true; break;
    default: break;
    }
    return true;
}

int avm1_movieclip_property_index(const std::string &name)
{
    static const char *names[] = {
        "_x", "_y", "_xscale", "_yscale", "_currentframe", "_totalframes",
        "_alpha", "_visible", "_width", "_height", "_rotation", "_target",
        "_framesloaded", "_name", "_droptarget", "_url", "_highquality",
        "_focusrect", "_soundbuftime", "_quality", "_xmouse", "_ymouse",
    };
    const bool case_insensitive = g_state.swf_version <= 6;
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i) {
        if (name == names[i] || (case_insensitive && avm1_iequals(name, names[i])))
            return i;
    }
    return -1;
}

AVM1Value avm1_resolve_movieclip(const std::string &path)
{
    if (path.empty() || path == ".") {
        return g_state.current_this.type == AVM1ValueType::MovieClip
            ? g_state.current_this : avm1_root_clip_value();
    }
    const bool absolute = path[0] == '/';
    AVM1Value current = absolute ? avm1_root_clip_value()
        : (g_state.current_this.type == AVM1ValueType::MovieClip
            ? g_state.current_this : avm1_root_clip_value());
    size_t offset = absolute ? 1 : 0;
    if (!absolute && (path == ".." || path.rfind("../", 0) == 0)) {
        if (current.object_id < g_state.avm1_movieclips.size()) {
            current.object_id = g_state.avm1_movieclips[current.object_id].parent_id;
        } else {
            return avm1_undefined();
        }
        offset = path == ".." ? path.size() : 3;
    }
    while (offset <= path.size()) {
        size_t end = path.find_first_of("./", offset);
        if (end == std::string::npos) end = path.size();
        std::string segment = path.substr(offset, end - offset);
        if (!segment.empty() && segment != ".") {
            if (segment == "this") {
                // Keep the current target.
            } else if (segment == "_root" || segment == "_level0") {
                current = avm1_root_clip_value();
            } else {
                int level_num = -1;
                if (avm1_parse_level_name(segment, &level_num)) {
                    current = avm1_find_level(level_num);
                } else if (segment == ".." || segment == "_parent") {
                    if (current.object_id < g_state.avm1_movieclips.size()) {
                        current.object_id = g_state.avm1_movieclips[current.object_id].parent_id;
                    } else {
                        current = avm1_undefined();
                    }
                } else {
                    current = avm1_find_child_clip(current.object_id, segment);
                }
            }
            if (current.type != AVM1ValueType::MovieClip) return avm1_undefined();
        }
        if (end == path.size()) break;
        offset = end + 1;
    }
    return current;
}

bool avm1_alloc_raw_object(bool is_array, AVM1Value *value)
{
    uint32_t object_id;
    if (!g_state.avm1_free_object_ids.empty()) {
        object_id = g_state.avm1_free_object_ids.back();
        g_state.avm1_free_object_ids.pop_back();
        g_state.avm1_objects[object_id] = AVM1Object();
    } else if (g_state.avm1_objects.size() < kMaxAVM1Objects) {
        object_id = (uint32_t)g_state.avm1_objects.size();
        g_state.avm1_objects.emplace_back();
    } else {
        set_error("Trop d'objets AVM1 dans le film");
        return false;
    }
    g_state.avm1_objects[object_id].is_array = is_array;
    ++g_state.avm1_live_object_count;
    value->type = AVM1ValueType::Object;
    value->object_id = object_id;
    return true;
}

AVM1Value avm1_native_prototype(const std::string &class_name)
{
    auto found = g_state.native_prototypes.find(class_name);
    if (found != g_state.native_prototypes.end() &&
        found->second < g_state.avm1_objects.size() &&
        g_state.avm1_objects[found->second].allocated) {
        AVM1Value ref;
        ref.type = AVM1ValueType::Object;
        ref.object_id = found->second;
        return ref;
    }
    AVM1Value proto;
    if (!avm1_alloc_raw_object(false, &proto)) return avm1_undefined();
    g_state.native_prototypes[class_name] = proto.object_id;
    if (class_name != "Object") {
        AVM1Value obj_proto = avm1_native_prototype("Object");
        if (obj_proto.type == AVM1ValueType::Object) {
            g_state.avm1_objects[proto.object_id].prototype_id = obj_proto.object_id;
        }
    }
    return proto;
}

bool avm1_create_object(bool is_array, AVM1Value *value)
{
    if (!avm1_alloc_raw_object(is_array, value)) return false;
    AVM1Value proto = avm1_native_prototype(is_array ? "Array" : "Object");
    if (proto.type == AVM1ValueType::Object) {
        g_state.avm1_objects[value->object_id].prototype_id = proto.object_id;
    }
    return true;
}

bool avm1_parse_array_index(const std::string &name, uint32_t *index)
{
    if (name.empty() || (name.size() > 1 && name[0] == '0')) {
        return false;
    }
    uint32_t result = 0;
    for (char character : name) {
        if (character < '0' || character > '9') {
            return false;
        }
        uint32_t digit = (uint32_t)(character - '0');
        if (result > (UINT32_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    *index = result;
    return true;
}

size_t avm1_property_bytes(
    const std::string &name, const AVM1Value &value)
{
    return name.size() +
           (value.type == AVM1ValueType::String ? value.string.size() : 0);
}

struct AVM1GarbageCollector {
    std::vector<uint8_t> function_marks;
    std::vector<uint8_t> clip_marks;
    std::vector<uint32_t> pending_functions;
    std::vector<uint32_t> pending_objects;
    std::vector<uint32_t> pending_clips;

    void mark_value(const AVM1Value &value)
    {
        if (value.type == AVM1ValueType::Object) {
            mark_object(value.object_id);
        } else if (value.type == AVM1ValueType::Function) {
            mark_function(value.object_id);
        } else if (value.type == AVM1ValueType::MovieClip) {
            mark_clip(value.object_id);
        }
    }

    void mark_scope(const std::shared_ptr<AVM1Scope> &scope)
    {
        if (!scope) return;
        for (const AVM1Variable &variable : scope->variables) {
            mark_value(variable.value);
        }
    }

    void mark_function(uint32_t id)
    {
        if (id >= g_state.avm1_functions.size() || function_marks[id]) return;
        function_marks[id] = 1;
        pending_functions.push_back(id);
    }

    void mark_object(uint32_t id)
    {
        if (id >= g_state.avm1_objects.size()) return;
        AVM1Object &object = g_state.avm1_objects[id];
        if (!object.allocated || object.gc_marked) return;
        object.gc_marked = true;
        pending_objects.push_back(id);
    }

    void mark_clip(uint32_t id)
    {
        if (id >= g_state.avm1_movieclips.size() || clip_marks[id]) return;
        clip_marks[id] = 1;
        pending_clips.push_back(id);
    }

    void drain()
    {
        while (!pending_objects.empty() || !pending_functions.empty() ||
               !pending_clips.empty()) {
            while (!pending_objects.empty()) {
                const uint32_t id = pending_objects.back();
                pending_objects.pop_back();
                const AVM1Object &object = g_state.avm1_objects[id];
                mark_object(object.prototype_id);
                mark_function(object.constructor_id);
                for (const auto &property : object.properties) mark_value(property.second);
                for (const auto &accessor : object.accessors) {
                    mark_value(accessor.second.getter);
                    mark_value(accessor.second.setter);
                }
                for (const auto &watch : object.watchers) {
                    mark_value(watch.second.handler);
                    mark_value(watch.second.user_data);
                }
                for (const AVM1Value &listener : object.native_listeners) mark_value(listener);
                for (const AVM1Value &listener : object.broadcaster_listeners) mark_value(listener);
                mark_value(object.native_target);
                if (object.native_class == "SuperProxy" && object.native_int >= 0) {
                    mark_function((uint32_t)object.native_int);
                }
            }
            while (!pending_functions.empty()) {
                const uint32_t id = pending_functions.back();
                pending_functions.pop_back();
                const AVM1Function &function = g_state.avm1_functions[id];
                mark_object(function.prototype_id);
                for (const auto &scope : function.captured_scopes) mark_scope(scope);
                for (uint32_t interface_id : function.implemented_interfaces)
                    mark_function(interface_id);
            }
            while (!pending_clips.empty()) {
                const uint32_t id = pending_clips.back();
                pending_clips.pop_back();
                const AVM1MovieClip &clip = g_state.avm1_movieclips[id];
                for (const auto &property : clip.properties) mark_value(property.second);
                for (const auto &accessor : clip.accessors) {
                    mark_value(accessor.second.getter);
                    mark_value(accessor.second.setter);
                }
                for (const auto &watch : clip.watchers) {
                    mark_value(watch.second.handler);
                    mark_value(watch.second.user_data);
                }
                for (const AVM1Value &listener : clip.broadcaster_listeners)
                    mark_value(listener);
                mark_value(clip.text_props.new_text_format);
                mark_value(clip.attached_bitmap);
                mark_object(clip.prototype_id);
                for (const auto &child : clip.timeline_children) mark_clip(child.second);
            }
        }
    }
};

void avm1_collect_garbage(
    const std::vector<AVM1Value> *arguments, const AVM1Value *this_value,
    const AVM1Function *function, const std::vector<AVM1Value> *shared_registers,
    const std::vector<AVM1Value> *extra_roots = NULL)
{
    AVM1GarbageCollector collector;
    collector.function_marks.resize(g_state.avm1_functions.size(), 0);
    collector.clip_marks.resize(g_state.avm1_movieclips.size(), 0);
    if (function) {
        uint32_t function_id = function->id;
        if (function_id < g_state.avm1_functions.size() &&
            &g_state.avm1_functions[function_id] == function) {
            collector.mark_function(function_id);
        } else {
            for (size_t id = 0; id < g_state.avm1_functions.size(); ++id) {
                if (&g_state.avm1_functions[id] == function) {
                    collector.mark_function((uint32_t)id);
                    break;
                }
            }
        }
    }
    collector.mark_object(g_state.avm1_global_object_id);
    collector.mark_object(g_state.avm1_math_object_id);
    for (const auto &variable : g_state.avm1_variables)
        collector.mark_value(variable.second);
    for (const auto &entry : g_state.native_globals) collector.mark_object(entry.second);
    for (const auto &entry : g_state.native_prototypes) collector.mark_object(entry.second);
    for (const auto &scope : g_state.avm1_local_scopes) collector.mark_scope(scope);
    for (const AVM1Value &scope : g_state.avm1_with_scopes) collector.mark_value(scope);
    for (uint32_t function_id : g_state.avm1_call_stack)
        collector.mark_function(function_id);
    collector.mark_value(g_state.current_this);
    collector.mark_value(g_state.selection_focus);
    collector.mark_value(g_state.pending_exception);
    if (this_value) collector.mark_value(*this_value);
    if (arguments) {
        for (const AVM1Value &argument : *arguments) collector.mark_value(argument);
    }
    if (shared_registers) {
        for (const AVM1Value &value : *shared_registers) collector.mark_value(value);
    }
    if (extra_roots) {
        for (const AVM1Value &value : *extra_roots) collector.mark_value(value);
    }
    for (const AVM1Value &listener : g_state.key_listeners) collector.mark_value(listener);
    for (const AVM1Value &listener : g_state.mouse_listeners) collector.mark_value(listener);
    for (const AVM1Value &listener : g_state.stage_listeners) collector.mark_value(listener);
    for (const AVM1Value &listener : g_state.selection_listeners) collector.mark_value(listener);
    for (const auto &reg : g_state.registered_classes) collector.mark_value(reg.second);
    for (const AVM1Timer &timer : g_state.timers) {
        collector.mark_value(timer.target);
        collector.mark_value(timer.function);
        for (const AVM1Value &argument : timer.arguments) collector.mark_value(argument);
    }
    for (uint32_t object_id : g_state.shared_objects) collector.mark_object(object_id);
    for (const auto &connection : g_state.local_connections)
        collector.mark_object(connection.second);
    for (size_t id = 0; id < g_state.avm1_movieclips.size(); ++id) {
        if (id == 0 || !g_state.avm1_movieclips[id].removed)
            collector.mark_clip((uint32_t)id);
    }
    for (const AVM1XMLNode &node : g_state.xml_nodes)
        collector.mark_object(node.attributes_obj_id);
    collector.drain();

    for (size_t id = 0; id < g_state.avm1_objects.size(); ++id) {
        AVM1Object &object = g_state.avm1_objects[id];
        if (!object.allocated) continue;
        if (!object.gc_marked) {
            object = AVM1Object();
            object.allocated = false;
            g_state.avm1_free_object_ids.push_back((uint32_t)id);
            --g_state.avm1_live_object_count;
        } else {
            object.gc_marked = false;
        }
    }

    for (size_t id = 0; id < g_state.avm1_functions.size(); ++id) {
        AVM1Function &fn = g_state.avm1_functions[id];
        if (!fn.allocated) continue;
        if (collector.function_marks[id]) continue;
        if (fn.program) {
            const size_t bc_bytes = fn.program->bytecode.size();
            g_state.avm1_function_bytes = g_state.avm1_function_bytes > bc_bytes
                ? g_state.avm1_function_bytes - bc_bytes : 0;
            const size_t dec_bytes =
                fn.program->decoded_actions.capacity() * sizeof(AVM1ActionRecord);
            g_state.avm1_decoded_action_cache_bytes =
                g_state.avm1_decoded_action_cache_bytes > dec_bytes
                    ? g_state.avm1_decoded_action_cache_bytes - dec_bytes : 0;
        }
        const size_t sc_refs = fn.captured_scopes.size();
        g_state.avm1_closure_scope_references =
            g_state.avm1_closure_scope_references > sc_refs
                ? g_state.avm1_closure_scope_references - sc_refs : 0;
        fn = AVM1Function();
        fn.allocated = false;
        g_state.avm1_free_function_ids.push_back((uint32_t)id);
    }

    g_state.avm1_object_property_count = 0;
    g_state.avm1_object_bytes = 0;
    for (const AVM1Object &object : g_state.avm1_objects) {
        if (!object.allocated) continue;
        g_state.avm1_object_property_count += object.properties.size();
        for (const auto &property : object.properties) {
            g_state.avm1_object_bytes += avm1_property_bytes(property.first, property.second);
        }
    }
}

void avm1_erase_property(
    AVM1Object *object, std::unordered_map<std::string, AVM1Value>::iterator property)
{
    const std::string name = property->first;
    const size_t prop_bytes = avm1_property_bytes(property->first, property->second);
    g_state.avm1_object_bytes = g_state.avm1_object_bytes > prop_bytes
        ? g_state.avm1_object_bytes - prop_bytes : 0;
    if (g_state.avm1_object_property_count > 0) --g_state.avm1_object_property_count;
    object->properties.erase(property);
    object->property_flags.erase(name);
    object->accessors.erase(name);
    object->watchers.erase(name);
    object->active_watches.erase(name);
}

bool avm1_make_native_object(const char *native_class, AVM1Value *value);
std::string avm1_url_encode(const std::string &in);
void avm1_loadvars_decode(const AVM1Value &obj, const std::string &query);
bool avm1_read_local_text(const std::string &url, std::string *out);
int32_t avm1_xml_alloc_node(int type, const std::string &name, const std::string &val);
AVM1Value avm1_xml_wrap_node(int32_t node_id, const char *cls = "XMLNode");
void avm1_xml_parse_into(int32_t root_id, const std::string &src, bool ignore_white);
std::string avm1_xml_serialize(int32_t node_id);
int32_t avm1_xml_clone_recursive(int32_t node_id, bool deep);
void avm1_xml_detach_from_parent(int32_t node_id);
bool avm1_call_value(const AVM1Value &callable, const AVM1Value &this_value,
                     const std::vector<AVM1Value> &args, AVM1Value *result);
bool avm1_get_native_property(const AVM1Value &object_value, const std::string &name,
                              AVM1Value *value, bool *handled);
bool avm1_set_native_property(const AVM1Value &object_value, const std::string &name,
                              const AVM1Value &value, bool *handled);
size_t avm1_textfield_max_scroll(const AVM1MovieClip &clip);
AVM1TextProps avm1_textfield_metrics(const AVM1MovieClip &clip);
size_t avm1_textfield_total_lines(const AVM1MovieClip &clip);
size_t avm1_textfield_visible_lines(const AVM1TextProps &props);
bool avm1_get_textfield_property(const AVM1Value &clip_value, const std::string &name,
                                 AVM1Value *value, bool *handled);
bool avm1_set_textfield_property(const AVM1Value &clip_value, const std::string &name,
                                 const AVM1Value &value, bool *handled);

bool avm1_apply_watch(const AVM1Value &object_value,
                      std::map<std::string, AVM1Watch> *watchers,
                      std::set<std::string> *active_watches,
                      const std::string &name, AVM1Value *value)
{
    auto watch = watchers->find(name);
    if (watch == watchers->end() || active_watches->find(name) != active_watches->end())
        return true;
    const AVM1Watch current = watch->second;
    AVM1Value previous = avm1_undefined();
    if (!avm1_get_member(object_value, name, &previous)) return false;
    active_watches->insert(name);
    struct WatchGuard {
        std::set<std::string> *active;
        const std::string &name;
        ~WatchGuard() { active->erase(name); }
    } guard = {active_watches, name};
    AVM1Value replacement = avm1_undefined();
    if (!avm1_call_value(current.handler, object_value,
            {avm1_string(name), previous, *value, current.user_data}, &replacement)) return false;
    *value = replacement;
    return true;
}

bool avm1_set_member(
    const AVM1Value &object_value,
    const std::string &name,
    const AVM1Value &value)
{
    if (object_value.type == AVM1ValueType::Function) {
        if (object_value.object_id < g_state.avm1_functions.size() &&
            name == "prototype" && value.type == AVM1ValueType::Object &&
            value.object_id < g_state.avm1_objects.size()) {
            g_state.avm1_functions[object_value.object_id].prototype_id = value.object_id;
        }
        return true;
    }
    if (object_value.type == AVM1ValueType::MovieClip) {
        if (object_value.object_id >= g_state.avm1_movieclips.size() ||
            name.size() > kMaxAVM1StringBytes) return true;
        AVM1MovieClip &clip = g_state.avm1_movieclips[object_value.object_id];
        if (name == "_lockroot") {
            clip.lockroot = avm1_to_boolean(value);
            return true;
        }
        auto flags = clip.property_flags.find(name);
        if (flags != clip.property_flags.end() && (flags->second & 1)) return true;
        {
            auto acc = clip.accessors.find(name);
            if (acc != clip.accessors.end()) {
                if (acc->second.setter.type == AVM1ValueType::Function) {
                    AVM1Value ignored;
                    return avm1_call_value(acc->second.setter, object_value, {value}, &ignored);
                }
                return true;
            }
        }
        AVM1Value watched_value = value;
        if (!avm1_apply_watch(object_value, &clip.watchers, &clip.active_watches,
                              name, &watched_value)) return false;
        const AVM1Value &write_value = watched_value;
        int property = avm1_movieclip_property_index(name);
        if (property >= 0) return avm1_set_movieclip_property(object_value, property, write_value);
        if (clip.kind == 4) {
            bool tf_handled = false;
            if (!avm1_set_textfield_property(object_value, name, write_value, &tf_handled)) return false;
            if (tf_handled) return true;
        }
        auto found = avm1_find_key_swf_aware_mut(clip.properties, name);
        if (found == clip.properties.end()) {
            if (g_state.avm1_clip_property_count >= kMaxAVM1ObjectProperties) {
                set_error("Trop de propriétés MovieClip AVM1");
                return false;
            }
            clip.properties.emplace(name, write_value);
            ++g_state.avm1_clip_property_count;
        } else {
            found->second = write_value;
        }
        return true;
    }
    if (object_value.type != AVM1ValueType::Object) {
        if (object_value.type == AVM1ValueType::Undefined ||
            object_value.type == AVM1ValueType::Null) {
            avm1_note_gap("membre écrit sur undefined/null : ." + name);
        }
        return true;
    }
    if (object_value.object_id >= g_state.avm1_objects.size()) {
        set_error("Identifiant d'objet AVM1 invalide");
        return false;
    }
    auto own_flags = g_state.avm1_objects[object_value.object_id].property_flags.find(name);
    if (own_flags != g_state.avm1_objects[object_value.object_id].property_flags.end() &&
        (own_flags->second & 1)) return true;

    uint32_t acc_id = object_value.object_id;
    for (size_t depth = 0; depth <= g_state.avm1_objects.size(); ++depth) {
        if (acc_id >= g_state.avm1_objects.size()) break;
        const AVM1Object &proto = g_state.avm1_objects[acc_id];
        auto acc = proto.accessors.find(name);
        if (acc != proto.accessors.end()) {
            if (acc->second.setter.type == AVM1ValueType::Function) {
                AVM1Value ignored;
                return avm1_call_value(acc->second.setter, object_value, {value}, &ignored);
            }
            return true;
        }
        if (proto.prototype_id == UINT32_MAX || proto.prototype_id == acc_id) break;
        acc_id = proto.prototype_id;
    }

    AVM1Value watched_value = value;
    AVM1Object &object = g_state.avm1_objects[object_value.object_id];
    if (!avm1_apply_watch(object_value, &object.watchers, &object.active_watches,
                          name, &watched_value)) return false;
    const AVM1Value &write_value = watched_value;

    if (!g_state.avm1_objects[object_value.object_id].native_class.empty()) {
        bool native_handled = false;
        if (!avm1_set_native_property(object_value, name, write_value, &native_handled)) return false;
        if (native_handled) return true;
    }

    if (object.is_array && name == "length") {
        double numeric_length = avm1_to_number(write_value);
        if (!isfinite(numeric_length) || numeric_length < 0 ||
            numeric_length > kMaxAVM1ArrayLength ||
            floor(numeric_length) != numeric_length) {
            set_error("Longueur de tableau AVM1 invalide");
            return false;
        }
        object.array_length = (uint32_t)numeric_length;
        for (auto property = object.properties.begin();
             property != object.properties.end();) {
            uint32_t index = 0;
            if (avm1_parse_array_index(property->first, &index) &&
                index >= object.array_length) {
                auto removed = property++;
                avm1_erase_property(&object, removed);
            } else {
                ++property;
            }
        }
        return true;
    }

    uint32_t array_index = 0;
    if (object.is_array && avm1_parse_array_index(name, &array_index) &&
        array_index >= kMaxAVM1ArrayLength) {
        set_error("Indice de tableau AVM1 hors limites");
        return false;
    }

    auto property = avm1_find_key_swf_aware_mut(object.properties, name);
    const size_t old_bytes = property == object.properties.end()
        ? 0
        : avm1_property_bytes(property->first, property->second);
    const size_t new_bytes = avm1_property_bytes(
        property == object.properties.end() ? name : property->first, write_value);
    if (property == object.properties.end() &&
        g_state.avm1_object_property_count >= kMaxAVM1ObjectProperties) {
        set_error("Trop de propriétés AVM1 dans le film");
        return false;
    }
    const size_t base_bytes = g_state.avm1_object_bytes > old_bytes
        ? g_state.avm1_object_bytes - old_bytes : 0;
    if (new_bytes > kMaxAVM1ObjectBytes ||
        base_bytes > kMaxAVM1ObjectBytes - new_bytes) {
        set_error("Données des propriétés AVM1 trop volumineuses");
        return false;
    }

    g_state.avm1_object_bytes = base_bytes + new_bytes;
    if (property == object.properties.end()) {
        object.properties.emplace(name, write_value);
        ++g_state.avm1_object_property_count;
    } else {
        property->second = write_value;
    }
    if (object.is_array) {
        uint32_t index = 0;
        if (avm1_parse_array_index(name, &index) &&
            index < kMaxAVM1ArrayLength && index >= object.array_length) {
            object.array_length = index + 1;
        }
    }
    return true;
}

bool avm1_get_member(
    const AVM1Value &object_value,
    const std::string &name,
    AVM1Value *value)
{
    if (object_value.type == AVM1ValueType::Undefined ||
        object_value.type == AVM1ValueType::Null) {
        // Flash renvoie undefined sans interrompre le script ; on garde la trace du manque.
        avm1_note_gap("membre lu sur undefined/null : ." + name);
        *value = avm1_undefined();
        return true;
    }
    if (object_value.type == AVM1ValueType::String && name == "length") {
        *value = avm1_number((double)avm1_utf16_units(object_value.string).size());
        return true;
    }
    if (object_value.type == AVM1ValueType::MovieClip) {
        if (name == "_global" &&
            g_state.avm1_global_object_id < g_state.avm1_objects.size()) {
            *value = avm1_object_ref(g_state.avm1_global_object_id);
            return true;
        }
        if (name == "_level0") {
            *value = avm1_root_clip_value();
            return true;
        }
        {
            int level_num = -1;
            if (avm1_parse_level_name(name, &level_num)) {
                AVM1Value lvl = avm1_find_level(level_num);
                if (lvl.type == AVM1ValueType::MovieClip) {
                    *value = lvl;
                    return true;
                }
            }
        }
        if (name == "_root") {
            *value = avm1_movieclip_root_value(object_value.object_id);
            return true;
        }
        if (name == "_lockroot" && object_value.object_id < g_state.avm1_movieclips.size()) {
            *value = avm1_boolean(g_state.avm1_movieclips[object_value.object_id].lockroot);
            return true;
        }
        if (name == "_parent") {
            if (object_value.object_id == 0 ||
                object_value.object_id >= g_state.avm1_movieclips.size()) {
                *value = avm1_undefined();
            } else {
                value->type = AVM1ValueType::MovieClip;
                value->object_id = g_state.avm1_movieclips[object_value.object_id].parent_id;
            }
            return true;
        }
        if (object_value.object_id < g_state.avm1_movieclips.size()) {
            const auto &accessors = g_state.avm1_movieclips[object_value.object_id].accessors;
            auto acc = accessors.find(name);
            if (acc != accessors.end()) {
                if (acc->second.getter.type == AVM1ValueType::Function) {
                    return avm1_call_value(acc->second.getter, object_value, {}, value);
                }
                *value = avm1_undefined();
                return true;
            }
        }
        if (name == "transform" && object_value.object_id < g_state.avm1_movieclips.size()) {
            if (!avm1_make_native_object("Transform", value)) return false;
            g_state.avm1_objects[value->object_id].native_int = (int32_t)object_value.object_id;
            return true;
        }
        if (name == "filters" && object_value.object_id < g_state.avm1_movieclips.size()) {
            auto &props = g_state.avm1_movieclips[object_value.object_id].properties;
            auto it = props.find("filters");
            if (it != props.end()) {
                *value = it->second;
                return true;
            }
            AVM1Value empty_filters;
            if (!avm1_create_object(true, &empty_filters)) return false;
            props["filters"] = empty_filters;
            *value = empty_filters;
            return true;
        }
        int property = avm1_movieclip_property_index(name);
        if (property >= 0) return avm1_get_movieclip_property(object_value, property, value);
        if (object_value.object_id < g_state.avm1_movieclips.size() &&
            g_state.avm1_movieclips[object_value.object_id].kind == 4) {
            bool tf_handled = false;
            if (!avm1_get_textfield_property(object_value, name, value, &tf_handled)) return false;
            if (tf_handled) return true;
        }
        AVM1Value child = avm1_find_child_clip(object_value.object_id, name);
        if (child.type != AVM1ValueType::Undefined) {
            *value = child;
            return true;
        }
        if (object_value.object_id < g_state.avm1_movieclips.size()) {
            const auto &properties = g_state.avm1_movieclips[object_value.object_id].properties;
            auto found = avm1_find_key_swf_aware(properties, name);
            if (found != properties.end()) {
                *value = found->second;
                return true;
            }
            if (name != "__resolve") {
                auto resolver = properties.find("__resolve");
                if (resolver != properties.end() &&
                    resolver->second.type == AVM1ValueType::Function) {
                    return avm1_call_value(resolver->second, object_value,
                                           {avm1_string(name)}, value);
                }
            }
        }
        if (name == "cacheAsBitmap" || name == "trackAsMenu" || name == "tabEnabled") {
            *value = avm1_boolean(false);
            return true;
        }
        if (name == "enabled" || name == "useHandCursor" || name == "tabChildren") {
            *value = avm1_boolean(true);
            return true;
        }
        if (name == "blendMode") {
            const auto &properties = g_state.avm1_movieclips[object_value.object_id].properties;
            auto mode = properties.find("blendMode");
            *value = mode == properties.end() ? avm1_string("normal") : mode->second;
            return true;
        }
        const uint32_t clip_proto_id = g_state.avm1_movieclips[object_value.object_id].prototype_id;
        if (clip_proto_id < g_state.avm1_objects.size()) {
            AVM1Value proto_val;
            if (avm1_get_member(avm1_object_ref(clip_proto_id), name, &proto_val) &&
                proto_val.type != AVM1ValueType::Undefined) {
                *value = proto_val;
                return true;
            }
        }
        {
            AVM1Value mc_proto = avm1_native_prototype("MovieClip");
            if (mc_proto.type == AVM1ValueType::Object) {
                AVM1Value proto_val;
                if (avm1_get_member(mc_proto, name, &proto_val) &&
                    proto_val.type != AVM1ValueType::Undefined) {
                    *value = proto_val;
                    return true;
                }
            }
        }
        *value = avm1_undefined();
        return true;
    }
    if (object_value.type == AVM1ValueType::Function) {
        if (object_value.object_id < g_state.avm1_functions.size() && name == "prototype") {
            uint32_t prototype_id = g_state.avm1_functions[object_value.object_id].prototype_id;
            if (prototype_id < g_state.avm1_objects.size()) {
                value->type = AVM1ValueType::Object;
                value->object_id = prototype_id;
            } else {
                *value = avm1_undefined();
            }
        } else {
            AVM1Value fn_proto = avm1_native_prototype("Function");
            if (fn_proto.type == AVM1ValueType::Object) {
                AVM1Value proto_val;
                if (avm1_get_member(fn_proto, name, &proto_val) &&
                    proto_val.type != AVM1ValueType::Undefined) {
                    *value = proto_val;
                    return true;
                }
            }
            *value = avm1_undefined();
        }
        return true;
    }
    if (object_value.type != AVM1ValueType::Object) {
        *value = avm1_undefined();
        return true;
    }
    if (object_value.object_id >= g_state.avm1_objects.size()) {
        set_error("Identifiant d'objet AVM1 invalide");
        return false;
    }

    uint32_t current_id = object_value.object_id;
    for (size_t depth = 0; depth <= g_state.avm1_objects.size(); ++depth) {
        if (current_id >= g_state.avm1_objects.size()) break;
        const AVM1Object &object = g_state.avm1_objects[current_id];
        auto acc = object.accessors.find(name);
        if (acc != object.accessors.end()) {
            if (acc->second.getter.type == AVM1ValueType::Function) {
                return avm1_call_value(acc->second.getter, object_value, {}, value);
            }
            *value = avm1_undefined();
            return true;
        }
        if (depth == 0 && !object.native_class.empty()) {
            bool native_handled = false;
            if (!avm1_get_native_property(object_value, name, value, &native_handled)) return false;
            if (native_handled) return true;
        }
        if (depth == 0 && object.native_class == "Stage" && (name == "width" || name == "height")) {
            *value = avm1_number(name == "width" ? g_state.stage_width : g_state.stage_height);
            return true;
        }
        if (depth == 0 && object.is_array && name == "length") {
            *value = avm1_number(object.array_length);
            return true;
        }
        auto property = avm1_find_key_swf_aware(object.properties, name);
        if (property != object.properties.end()) {
            *value = property->second;
            return true;
        }
        if (depth == 0 && object.native_class == "Global") {
            AVM1Value native = avm1_native_global(name);
            if (native.type != AVM1ValueType::Undefined) {
                *value = native;
                return true;
            }
        }
        if (depth == 0 && object.is_math) {
            if (name == "E") *value = avm1_number(2.71828182845904523536);
            else if (name == "LN10") *value = avm1_number(2.30258509299404568402);
            else if (name == "LN2") *value = avm1_number(0.69314718055994530942);
            else if (name == "LOG10E") *value = avm1_number(0.43429448190325182765);
            else if (name == "LOG2E") *value = avm1_number(1.44269504088896340736);
            else if (name == "PI") *value = avm1_number(3.14159265358979323846);
            else if (name == "SQRT1_2") *value = avm1_number(0.70710678118654752440);
            else if (name == "SQRT2") *value = avm1_number(1.41421356237309504880);
            else *value = avm1_undefined();
            if (value->type != AVM1ValueType::Undefined) return true;
        }
        if (object.native_class == "Point" && name == "length") {
            AVM1Value xv, yv;
            avm1_get_member(object_value, "x", &xv);
            avm1_get_member(object_value, "y", &yv);
            *value = avm1_number(hypot(avm1_to_number(xv), avm1_to_number(yv)));
            return true;
        }
        if (object.native_class == "Rectangle" &&
            (name == "left" || name == "right" || name == "top" || name == "bottom" ||
             name == "topLeft" || name == "bottomRight" || name == "size")) {
            AVM1Value xv, yv, wv, hv;
            avm1_get_member(object_value, "x", &xv);
            avm1_get_member(object_value, "y", &yv);
            avm1_get_member(object_value, "width", &wv);
            avm1_get_member(object_value, "height", &hv);
            const double rx = avm1_to_number(xv), ry = avm1_to_number(yv);
            const double rw = avm1_to_number(wv), rh = avm1_to_number(hv);
            if (name == "left") *value = avm1_number(rx);
            else if (name == "right") *value = avm1_number(rx + rw);
            else if (name == "top") *value = avm1_number(ry);
            else if (name == "bottom") *value = avm1_number(ry + rh);
            else if (name == "topLeft" || name == "bottomRight" || name == "size") {
                if (!avm1_make_native_object("Point", value)) return false;
                avm1_set_member(*value, "x", avm1_number(
                    name == "topLeft" ? rx : (name == "bottomRight" ? rx + rw : rw)));
                avm1_set_member(*value, "y", avm1_number(
                    name == "topLeft" ? ry : (name == "bottomRight" ? ry + rh : rh)));
            }
            return true;
        }
        if (object.native_class == "BitmapData" && name == "rectangle" &&
            object.native_int >= 0 && (size_t)object.native_int < g_state.bitmap_datas.size()) {
            const AVM1BitmapData &bmp = g_state.bitmap_datas[(size_t)object.native_int];
            if (!avm1_make_native_object("Rectangle", value)) return false;
            avm1_set_member(*value, "x", avm1_number(0));
            avm1_set_member(*value, "y", avm1_number(0));
            avm1_set_member(*value, "width", avm1_number(bmp.width));
            avm1_set_member(*value, "height", avm1_number(bmp.height));
            return true;
        }
        if (object.prototype_id == UINT32_MAX || object.prototype_id == current_id) break;
        current_id = object.prototype_id;
    }
    if (name != "__resolve") {
        AVM1Value resolver;
        if (!avm1_get_member(object_value, "__resolve", &resolver)) return false;
        if (resolver.type == AVM1ValueType::Function) {
            return avm1_call_value(resolver, object_value, {avm1_string(name)}, value);
        }
    }
    *value = avm1_undefined();
    return true;
}

bool avm1_has_member(const AVM1Value &object_value, const std::string &name)
{
    if (object_value.type == AVM1ValueType::String) return name == "length";
    if (object_value.type == AVM1ValueType::MovieClip) {
        if (name == "_global" || name == "_level0" || name == "_root" ||
            name == "_lockroot" || name == "_parent" || name == "transform" ||
            avm1_movieclip_property_index(name) >= 0 ||
            avm1_find_child_clip(object_value.object_id, name).type !=
                AVM1ValueType::Undefined) return true;
        if (object_value.object_id >= g_state.avm1_movieclips.size()) return false;
        const AVM1MovieClip &clip = g_state.avm1_movieclips[object_value.object_id];
        return avm1_find_key_swf_aware(clip.properties, name) != clip.properties.end() ||
            avm1_find_key_swf_aware(clip.accessors, name) != clip.accessors.end();
    }
    if (object_value.type != AVM1ValueType::Object ||
        object_value.object_id >= g_state.avm1_objects.size()) return false;
    uint32_t object_id = object_value.object_id;
    for (size_t depth = 0; object_id < g_state.avm1_objects.size() &&
         depth <= g_state.avm1_objects.size(); ++depth) {
        const AVM1Object &object = g_state.avm1_objects[object_id];
        if (avm1_find_key_swf_aware(object.properties, name) != object.properties.end() ||
            avm1_find_key_swf_aware(object.accessors, name) != object.accessors.end() ||
            (depth == 0 && object.is_array && name == "length")) return true;
        if (object.prototype_id == UINT32_MAX || object.prototype_id == object_id) break;
        object_id = object.prototype_id;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Compatibilité AVM1 : objets natifs, minuteries, tri, persistance.
// ---------------------------------------------------------------------------

void avm1_note_gap(const std::string &what)
{
    auto found = g_state.compat_gaps.find(what);
    if (found != g_state.compat_gaps.end()) {
        if (found->second < UINT32_MAX) ++found->second;
    } else if (g_state.compat_gaps.size() < 512) {
        g_state.compat_gaps.emplace(what, 1);
    }
}

bool avm1_make_native_object(const char *native_class, AVM1Value *value)
{
    if (!avm1_alloc_raw_object(false, value)) return false;
    g_state.avm1_objects[value->object_id].native_class = native_class;
    if (strcmp(native_class, "NativeClass") != 0) {
        AVM1Value proto = avm1_native_prototype(native_class);
        if (proto.type == AVM1ValueType::Object) {
            g_state.avm1_objects[value->object_id].prototype_id = proto.object_id;
        }
    }
    return true;
}

AVM1Value avm1_object_ref(uint32_t id)
{
    AVM1Value value;
    value.type = AVM1ValueType::Object;
    value.object_id = id;
    return value;
}

void avm1_native_constants(AVM1Object *object)
{
    auto &p = object->properties;
    if (object->native_class == "Key") {
        static const struct { const char *name; int code; } keys[] = {
            {"BACKSPACE", 8}, {"TAB", 9}, {"ENTER", 13}, {"SHIFT", 16}, {"CONTROL", 17},
            {"CAPSLOCK", 20}, {"ESCAPE", 27}, {"SPACE", 32}, {"PGUP", 33}, {"PGDN", 34},
            {"END", 35}, {"HOME", 36}, {"LEFT", 37}, {"UP", 38}, {"RIGHT", 39},
            {"DOWN", 40}, {"INSERT", 45}, {"DELETEKEY", 46},
        };
        for (const auto &key : keys) p[key.name] = avm1_number(key.code);
    } else if (object->native_class == "Array") {
        p["CASEINSENSITIVE"] = avm1_number(1);
        p["DESCENDING"] = avm1_number(2);
        p["UNIQUESORT"] = avm1_number(4);
        p["RETURNINDEXEDARRAY"] = avm1_number(8);
        p["NUMERIC"] = avm1_number(16);
    } else if (object->native_class == "Number") {
        p["MAX_VALUE"] = avm1_number(f3d_as3::kNumberMaxValue);
        p["MIN_VALUE"] = avm1_number(f3d_as3::kNumberMinValue);
        p["NaN"] = avm1_number(std::numeric_limits<double>::quiet_NaN());
        p["POSITIVE_INFINITY"] = avm1_number(INFINITY);
        p["NEGATIVE_INFINITY"] = avm1_number(-INFINITY);
    } else if (object->native_class == "Stage") {
        p["scaleMode"] = avm1_string("showAll");
        p["align"] = avm1_string("");
        p["showMenu"] = avm1_boolean(true);
        p["displayState"] = avm1_string("normal");
    } else if (object->native_class == "ExternalInterface") {
        p["available"] = avm1_boolean(false);
    } else if (object->native_class == "ContextMenuItem") {
        p["separatorBefore"] = avm1_boolean(false);
        p["enabled"] = avm1_boolean(true);
        p["visible"] = avm1_boolean(true);
    }
}

// Globales natives créées à la demande (Key, Mouse, Stage, SharedObject...).
AVM1Value avm1_make_native_class_ref(const char *class_name)
{
    AVM1Value created;
    if (!avm1_make_native_object("NativeClass", &created)) return avm1_undefined();
    g_state.avm1_objects[created.object_id].native_name = class_name;
    AVM1Value proto = avm1_native_prototype(class_name);
    if (proto.type == AVM1ValueType::Object) {
        g_state.avm1_objects[created.object_id].properties["prototype"] = proto;
    }
    return created;
}

AVM1Value avm1_native_global(const std::string &name)
{
    static const char *const names[] = {
        "Key", "Mouse", "Stage", "SoundMixer", "SharedObject", "Array", "String",
        "Number", "Object", "Boolean", "Function", "IME", "Camera", "Microphone",
    };
    for (const char *candidate : names) {
        if (name == candidate) {
            auto found = g_state.native_globals.find(name);
            if (found != g_state.native_globals.end()) return avm1_object_ref(found->second);
            AVM1Value created;
            if (!avm1_make_native_object(name.c_str(), &created)) return avm1_undefined();
            avm1_native_constants(&g_state.avm1_objects[created.object_id]);
            if (name == "Array" || name == "String" || name == "Number" ||
                name == "Object" || name == "Boolean" || name == "Function") {
                AVM1Value proto = avm1_native_prototype(name);
                if (proto.type == AVM1ValueType::Object) {
                    g_state.avm1_objects[created.object_id].properties["prototype"] = proto;
                }
            }
            if (name == "SoundMixer") {
                g_state.avm1_objects[created.object_id].native_number = 100;
                f3d_platform_set_master_volume(100);
            } else if (name == "IME") {
                auto &ip = g_state.avm1_objects[created.object_id].properties;
                ip["ALPHANUMERIC_FULL"] = avm1_string("ALPHANUMERIC_FULL");
                ip["ALPHANUMERIC_HALF"] = avm1_string("ALPHANUMERIC_HALF");
                ip["CHINESE"] = avm1_string("CHINESE");
                ip["JAPANESE_HIRAGANA"] = avm1_string("JAPANESE_HIRAGANA");
                ip["JAPANESE_KATAKANA_FULL"] = avm1_string("JAPANESE_KATAKANA_FULL");
                ip["JAPANESE_KATAKANA_HALF"] = avm1_string("JAPANESE_KATAKANA_HALF");
                ip["KOREAN"] = avm1_string("KOREAN");
                ip["UNKNOWN"] = avm1_string("UNKNOWN");
                ip["__enabled"] = avm1_boolean(false);
                ip["__mode"] = avm1_string("UNKNOWN");
            } else if (name == "Camera" || name == "Microphone") {
                AVM1Value names_arr;
                if (avm1_create_object(true, &names_arr)) {
                    g_state.avm1_objects[created.object_id].properties["names"] = names_arr;
                }
            }
            g_state.native_globals[name] = created.object_id;
            return created;
        }
    }
    static const char *const class_names[] = {
        "Date", "Color", "ColorTransform", "Matrix", "Point", "Rectangle", "Transform",
        "TextFormat", "StyleSheet", "LoadVars", "XML", "XMLNode", "Error", "BitmapData",
        "MovieClipLoader", "AsBroadcaster", "ExternalInterface", "Selection",
        "ContextMenu", "ContextMenuItem", "LocalConnection", "XMLSocket",
        "NetConnection", "NetStream", "Video", "MovieClip", "BlurFilter", "GlowFilter",
        "BitmapFilter", "DropShadowFilter", "BevelFilter", "GradientGlowFilter",
        "GradientBevelFilter", "ColorMatrixFilter", "ConvolutionFilter",
        "DisplacementMapFilter",
    };
    for (const char *candidate : class_names) {
        if (name == candidate) {
            auto found = g_state.native_globals.find(name);
            if (found != g_state.native_globals.end()) return avm1_object_ref(found->second);
            AVM1Value created = avm1_make_native_class_ref(candidate);
            if (created.type == AVM1ValueType::Object) {
                if (name == "ExternalInterface" &&
                    !avm1_set_member(created, "available", avm1_boolean(false)))
                    return avm1_undefined();
                g_state.native_globals[name] = created.object_id;
            }
            return created;
        }
    }
    if (name == "MochiAd" || name == "mochi") {
        auto found = g_state.native_globals.find(name);
        if (found != g_state.native_globals.end()) return avm1_object_ref(found->second);
        AVM1Value mochi_ad;
        if (!avm1_make_native_object("MochiAd", &mochi_ad)) return avm1_undefined();
        if (name == "MochiAd") {
            g_state.native_globals[name] = mochi_ad.object_id;
            return mochi_ad;
        }
        AVM1Value mochi_root, mochi_as2;
        if (!avm1_create_object(false, &mochi_root) ||
            !avm1_create_object(false, &mochi_as2)) return avm1_undefined();
        g_state.avm1_objects[mochi_as2.object_id].properties["MochiAd"] = mochi_ad;
        g_state.avm1_objects[mochi_root.object_id].properties["as2"] = mochi_as2;
        g_state.native_globals[name] = mochi_root.object_id;
        return mochi_root;
    }
    if (name == "Newgrounds" || name == "NewgroundsAPI" || name == "kongregate" || name == "Kongregate") {
        auto found = g_state.native_globals.find(name);
        if (found != g_state.native_globals.end()) return avm1_object_ref(found->second);
        AVM1Value portal_obj;
        if (!avm1_make_native_object("PortalStub", &portal_obj)) return avm1_undefined();
        g_state.native_globals[name] = portal_obj.object_id;
        return portal_obj;
    }
    if (name == "System") {
        auto system_ref = g_state.native_globals.find(name);
        if (system_ref != g_state.native_globals.end())
            return avm1_object_ref(system_ref->second);
        AVM1Value system, capabilities, security;
        if (!avm1_make_native_object("System", &system) ||
            !avm1_make_native_object("Capabilities", &capabilities) ||
            !avm1_make_native_object("SystemSecurity", &security)) return avm1_undefined();
        g_state.native_globals[name] = system.object_id;
        AVM1Object &caps = g_state.avm1_objects[capabilities.object_id];
        caps.properties["version"] = avm1_string("WIN 8,0,0,0");
        caps.properties["playerType"] = avm1_string("StandAlone");
        caps.properties["language"] = avm1_string("en");
        caps.properties["screenResolutionX"] = avm1_number(g_state.stage_width);
        caps.properties["screenResolutionY"] = avm1_number(g_state.stage_height);
        caps.properties["screenDPI"] = avm1_number(96);
        caps.properties["pixelAspectRatio"] = avm1_number(1);
        caps.properties["hasAudio"] = avm1_boolean(true);
        caps.properties["hasMP3"] = avm1_boolean(true);
        caps.properties["hasVideo"] = avm1_boolean(false);
        caps.properties["hasStreamingAudio"] = avm1_boolean(false);
        caps.properties["hasStreamingVideo"] = avm1_boolean(false);
        caps.properties["hasEmbeddedVideo"] = avm1_boolean(false);
        caps.properties["hasTLS"] = avm1_boolean(false);
        AVM1Value security_type;
        security_type.type = AVM1ValueType::Object;
        security_type.object_id = security.object_id;
        if (!avm1_set_member(system, "capabilities", capabilities) ||
            !avm1_set_member(system, "security", security_type) ||
            !avm1_set_member(system, "IME", avm1_native_global("IME")) ||
            !avm1_set_member(system, "useCodepage", avm1_boolean(false)) ||
            !avm1_set_member(system, "exactSettings", avm1_boolean(true))) return avm1_undefined();
        return system;
    }
    if (name == "flash") {
        auto found = g_state.native_globals.find(name);
        if (found != g_state.native_globals.end()) return avm1_object_ref(found->second);
        AVM1Value flash_pkg, geom_pkg, display_pkg, text_pkg, filters_pkg, external_pkg;
        if (!avm1_make_native_object("Package", &flash_pkg) ||
            !avm1_make_native_object("Package", &geom_pkg) ||
            !avm1_make_native_object("Package", &display_pkg) ||
            !avm1_make_native_object("Package", &text_pkg) ||
            !avm1_make_native_object("Package", &filters_pkg) ||
            !avm1_make_native_object("Package", &external_pkg)) {
            return avm1_undefined();
        }
        g_state.avm1_objects[flash_pkg.object_id].native_name = "flash";
        g_state.avm1_objects[geom_pkg.object_id].native_name = "flash.geom";
        g_state.avm1_objects[display_pkg.object_id].native_name = "flash.display";
        g_state.avm1_objects[text_pkg.object_id].native_name = "flash.text";
        g_state.avm1_objects[filters_pkg.object_id].native_name = "flash.filters";
        g_state.avm1_objects[external_pkg.object_id].native_name = "flash.external";
        auto &gp = g_state.avm1_objects[geom_pkg.object_id].properties;
        gp["Matrix"] = avm1_native_global("Matrix");
        gp["Point"] = avm1_native_global("Point");
        gp["Rectangle"] = avm1_native_global("Rectangle");
        gp["ColorTransform"] = avm1_native_global("ColorTransform");
        gp["Transform"] = avm1_native_global("Transform");
        g_state.avm1_objects[display_pkg.object_id].properties["BitmapData"] =
            avm1_native_global("BitmapData");
        g_state.avm1_objects[text_pkg.object_id].properties["TextFormat"] =
            avm1_native_global("TextFormat");
        auto &flp = g_state.avm1_objects[filters_pkg.object_id].properties;
        flp["BitmapFilter"] = avm1_native_global("BitmapFilter");
        flp["BlurFilter"] = avm1_native_global("BlurFilter");
        flp["GlowFilter"] = avm1_native_global("GlowFilter");
        flp["DropShadowFilter"] = avm1_native_global("DropShadowFilter");
        flp["BevelFilter"] = avm1_native_global("BevelFilter");
        flp["GradientGlowFilter"] = avm1_native_global("GradientGlowFilter");
        flp["GradientBevelFilter"] = avm1_native_global("GradientBevelFilter");
        flp["ColorMatrixFilter"] = avm1_native_global("ColorMatrixFilter");
        flp["ConvolutionFilter"] = avm1_native_global("ConvolutionFilter");
        flp["DisplacementMapFilter"] = avm1_native_global("DisplacementMapFilter");
        g_state.avm1_objects[external_pkg.object_id].properties["ExternalInterface"] =
            avm1_native_global("ExternalInterface");
        AVM1Value system_pkg;
        if (avm1_make_native_object("Package", &system_pkg)) {
            g_state.avm1_objects[system_pkg.object_id].native_name = "flash.system";
            auto &sp = g_state.avm1_objects[system_pkg.object_id].properties;
            AVM1Value sys_obj = avm1_native_global("System");
            if (sys_obj.type == AVM1ValueType::Object &&
                sys_obj.object_id < g_state.avm1_objects.size()) {
                const auto &sys_props = g_state.avm1_objects[sys_obj.object_id].properties;
                auto cap_it = sys_props.find("capabilities");
                auto sec_it = sys_props.find("security");
                if (cap_it != sys_props.end()) sp["Capabilities"] = cap_it->second;
                if (sec_it != sys_props.end()) sp["Security"] = sec_it->second;
            }
            sp["System"] = sys_obj;
            sp["IME"] = avm1_native_global("IME");
            g_state.avm1_objects[flash_pkg.object_id].properties["system"] = system_pkg;
        }
        g_state.avm1_objects[text_pkg.object_id].properties["StyleSheet"] =
            avm1_native_global("StyleSheet");
        auto &fp = g_state.avm1_objects[flash_pkg.object_id].properties;
        fp["geom"] = geom_pkg;
        fp["display"] = display_pkg;
        fp["text"] = text_pkg;
        fp["filters"] = filters_pkg;
        fp["external"] = external_pkg;
        g_state.native_globals[name] = flash_pkg.object_id;
        return flash_pkg;
    }
    return avm1_undefined();
}

bool avm1_remove_listener(std::vector<AVM1Value> *listeners, const AVM1Value &target)
{
    for (auto it = listeners->begin(); it != listeners->end(); ++it) {
        if (it->type == target.type && it->object_id == target.object_id) {
            listeners->erase(it);
            return true;
        }
    }
    return false;
}

bool avm1_add_listener(std::vector<AVM1Value> *listeners, const AVM1Value &target)
{
    if (target.type != AVM1ValueType::Object && target.type != AVM1ValueType::MovieClip)
        return false;
    for (const AVM1Value &existing : *listeners) {
        if (existing.type == target.type && existing.object_id == target.object_id) return true;
    }
    if (listeners->size() >= 64) return false;
    listeners->push_back(target);
    return true;
}

// Exécute une fonction AVM1 (listener, minuterie, comparateur...). Retourne false en cas d'erreur fatale.
bool avm1_call_value(const AVM1Value &callable, const AVM1Value &this_value,
                     const std::vector<AVM1Value> &args, AVM1Value *result);

bool avm1_call_member(const AVM1Value &object, const char *method,
                      const std::vector<AVM1Value> &args)
{
    AVM1Value callable;
    if (!avm1_get_member(object, method, &callable)) return false;
    if (callable.type != AVM1ValueType::Function) return true;
    AVM1Value ignored;
    return avm1_call_value(callable, object, args, &ignored);
}

bool avm1_broadcast(const std::vector<AVM1Value> &listeners, const char *method,
                    const std::vector<AVM1Value> &args)
{
    const std::vector<AVM1Value> snapshot = listeners;
    for (const AVM1Value &listener : snapshot) {
        if (!avm1_call_member(listener, method, args)) return false;
    }
    return true;
}

bool avm1_array_read(const AVM1Value &array, std::vector<AVM1Value> *items)
{
    if (array.type != AVM1ValueType::Object || array.object_id >= g_state.avm1_objects.size() ||
        !g_state.avm1_objects[array.object_id].is_array) return false;
    const uint32_t length = g_state.avm1_objects[array.object_id].array_length;
    items->clear();
    items->reserve(length);
    for (uint32_t index = 0; index < length; ++index) {
        AVM1Value item;
        if (!avm1_get_member(array, std::to_string(index), &item)) return false;
        items->push_back(item);
    }
    return true;
}

bool avm1_array_write(const AVM1Value &array, const std::vector<AVM1Value> &items)
{
    AVM1Object &target = g_state.avm1_objects[array.object_id];
    for (auto property = target.properties.begin(); property != target.properties.end();) {
        uint32_t index = 0;
        if (avm1_parse_array_index(property->first, &index)) {
            auto removed = property++;
            avm1_erase_property(&target, removed);
        } else {
            ++property;
        }
    }
    target.array_length = 0;
    for (size_t index = 0; index < items.size(); ++index) {
        if (!avm1_set_member(array, std::to_string(index), items[index])) return false;
    }
    return true;
}

bool avm1_make_array(const std::vector<AVM1Value> &items, AVM1Value *result)
{
    if (!avm1_create_object(true, result)) return false;
    return avm1_array_write(*result, items);
}

// Tri fusion stable : tolère un comparateur incohérent sans jamais sortir des bornes.
template <typename Compare>
bool avm1_stable_sort(std::vector<size_t> *order, Compare compare)
{
    const size_t count = order->size();
    std::vector<size_t> buffer(count);
    for (size_t width = 1; width < count; width *= 2) {
        for (size_t start = 0; start < count; start += 2 * width) {
            const size_t middle = std::min(start + width, count);
            const size_t end = std::min(start + 2 * width, count);
            size_t left = start, right = middle, out = start;
            while (left < middle && right < end) {
                int order_result = 0;
                if (!compare((*order)[left], (*order)[right], &order_result)) return false;
                buffer[out++] = order_result <= 0 ? (*order)[left++] : (*order)[right++];
            }
            while (left < middle) buffer[out++] = (*order)[left++];
            while (right < end) buffer[out++] = (*order)[right++];
        }
        order->swap(buffer);
    }
    return true;
}

std::string avm1_lower(std::string text)
{
    for (char &ch : text) ch = (char)tolower((unsigned char)ch);
    return text;
}

// Array.sort / Array.sortOn. fields vide => tri sur les éléments eux-mêmes.
bool avm1_array_sort(const AVM1Value &array, const AVM1Value &comparator,
                     const std::vector<std::string> &fields, uint32_t options,
                     const std::vector<uint32_t> &field_options,
                     AVM1Value *result)
{
    std::vector<AVM1Value> items;
    if (!avm1_array_read(array, &items)) return false;
    std::vector<size_t> order(items.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;

    const bool unique = options & 4, indexed = options & 8;
    auto key_of = [&](size_t index, size_t field, AVM1Value *out) -> bool {
        if (fields.empty()) { *out = items[index]; return true; }
        return avm1_get_member(items[index], fields[field], out);
    };
    bool failed = false;
    auto compare = [&](size_t a, size_t b, int *out) -> bool {
        if (comparator.type == AVM1ValueType::Function) {
            std::vector<AVM1Value> args = {items[a], items[b]};
            AVM1Value verdict;
            if (!avm1_call_value(comparator, avm1_undefined(), args, &verdict)) {
                failed = true;
                return false;
            }
            const double number = avm1_to_number(verdict);
            *out = number < 0 ? -1 : (number > 0 ? 1 : 0);
            return true;
        }
        const size_t field_count = fields.empty() ? 1 : fields.size();
        for (size_t field = 0; field < field_count; ++field) {
            const uint32_t flags = field < field_options.size()
                ? field_options[field] : options;
            const bool numeric = flags & 16;
            const bool descending = flags & 2;
            const bool nocase = flags & 1;
            AVM1Value left, right;
            if (!key_of(a, field, &left) || !key_of(b, field, &right)) { failed = true; return false; }
            int verdict = 0;
            if (numeric) {
                const double x = avm1_to_number(left), y = avm1_to_number(right);
                verdict = (x < y || (isnan(x) && !isnan(y))) ? -1 : ((x > y || (!isnan(x) && isnan(y))) ? 1 : 0);
            } else {
                std::string x, y;
                if (!avm1_to_string(left, &x) || !avm1_to_string(right, &y)) { failed = true; return false; }
                if (nocase) { x = avm1_lower(x); y = avm1_lower(y); }
                verdict = x < y ? -1 : (x > y ? 1 : 0);
            }
            if (verdict != 0) { *out = descending ? -verdict : verdict; return true; }
        }
        *out = 0;
        return true;
    };
    if (!avm1_stable_sort(&order, compare)) return !failed;
    if (unique) {
        for (size_t i = 1; i < order.size(); ++i) {
            int verdict = 0;
            if (compare(order[i - 1], order[i], &verdict) && verdict == 0) {
                *result = avm1_number(0);
                return true;
            }
        }
    }
    std::vector<AVM1Value> sorted;
    sorted.reserve(order.size());
    for (size_t index : order) sorted.push_back(indexed ? avm1_number((double)index) : items[index]);
    if (indexed) return avm1_make_array(sorted, result);
    if (!avm1_array_write(array, sorted)) return false;
    *result = array;
    return true;
}

bool avm1_set_property_flags(const std::vector<AVM1Value> &args)
{
    if (args.empty()) return true;
    AVM1Value target = args[0];
    std::map<std::string, uint8_t> *flags = NULL;
    const std::unordered_map<std::string, AVM1Value> *properties = NULL;
    if (target.type == AVM1ValueType::Object &&
        target.object_id < g_state.avm1_objects.size()) {
        AVM1Object &object = g_state.avm1_objects[target.object_id];
        flags = &object.property_flags;
        properties = &object.properties;
    } else if (target.type == AVM1ValueType::MovieClip &&
               target.object_id < g_state.avm1_movieclips.size()) {
        AVM1MovieClip &clip = g_state.avm1_movieclips[target.object_id];
        flags = &clip.property_flags;
        properties = &clip.properties;
    }
    if (!flags || !properties) return true;

    std::vector<std::string> names;
    if (args.size() < 2 || args[1].type == AVM1ValueType::Null ||
        args[1].type == AVM1ValueType::Undefined) {
        for (const auto &property : *properties) names.push_back(property.first);
    } else if (args[1].type == AVM1ValueType::Object &&
               args[1].object_id < g_state.avm1_objects.size() &&
               g_state.avm1_objects[args[1].object_id].is_array) {
        std::vector<AVM1Value> listed;
        if (!avm1_array_read(args[1], &listed)) return false;
        for (const AVM1Value &entry : listed) {
            std::string name;
            if (!avm1_to_string(entry, &name)) return false;
            names.push_back(name);
        }
    } else {
        std::string name;
        if (!avm1_to_string(args[1], &name)) return false;
        names.push_back(name);
    }

    const uint8_t set_flags = args.size() > 2
        ? (uint8_t)avm1_to_uint32(args[2]) : 0;
    const uint8_t clear_flags = args.size() > 3
        ? (uint8_t)avm1_to_uint32(args[3]) : 0;
    for (const std::string &name : names) {
        uint8_t current = (*flags)[name];
        (*flags)[name] = (uint8_t)((current | set_flags) & (uint8_t)~clear_flags);
    }
    return true;
}

struct AVM1EvalParser {
    const std::string &source;
    size_t offset = 0;
    size_t depth = 0;
    bool suppress_calls = false;

    void skip_space()
    {
        while (offset < source.size() && isspace((unsigned char)source[offset])) ++offset;
    }

    bool consume(char ch)
    {
        skip_space();
        if (offset >= source.size() || source[offset] != ch) return false;
        ++offset;
        return true;
    }

    bool parse_primary(AVM1Value *value)
    {
        skip_space();
        if (offset >= source.size()) return false;
        AVM1Value member_receiver = avm1_undefined();
        std::string member_name;
        bool has_member_receiver = false;
        const char ch = source[offset];
        if (ch == '(') {
            ++offset;
            if (!parse_expression(0, value) || !consume(')')) return false;
        } else if (ch == '\'' || ch == '"') {
            ++offset;
            std::string text;
            bool closed = false;
            while (offset < source.size()) {
                char current = source[offset++];
                if (current == ch) {
                    closed = true;
                    break;
                }
                if (current == '\\' && offset < source.size()) {
                    current = source[offset++];
                    if (current == 'n') current = '\n';
                    else if (current == 'r') current = '\r';
                    else if (current == 't') current = '\t';
                }
                text += current;
                if (text.size() > kMaxAVM1StringBytes) return false;
            }
            if (!closed) return false;
            *value = avm1_string(text);
        } else if (isdigit((unsigned char)ch) ||
                   (ch == '.' && offset + 1 < source.size() &&
                    isdigit((unsigned char)source[offset + 1]))) {
            char *end = NULL;
            const double number = strtod(source.c_str() + offset, &end);
            if (end == source.c_str() + offset) return false;
            offset = (size_t)(end - source.c_str());
            *value = avm1_number(number);
        } else if (isalpha((unsigned char)ch) || ch == '_' || ch == '$') {
            const size_t start = offset++;
            while (offset < source.size() &&
                   (isalnum((unsigned char)source[offset]) ||
                    source[offset] == '_' || source[offset] == '$')) ++offset;
            const std::string identifier = source.substr(start, offset - start);
            if (identifier == "true") *value = avm1_boolean(true);
            else if (identifier == "false") *value = avm1_boolean(false);
            else if (identifier == "null") *value = avm1_null();
            else if (identifier == "undefined") *value = avm1_undefined();
            else *value = avm1_get_variable(identifier);
        } else {
            return false;
        }

        for (;;) {
            skip_space();
            if (offset < source.size() && source[offset] == '.') {
                ++offset;
                skip_space();
                if (offset >= source.size() ||
                    !(isalpha((unsigned char)source[offset]) ||
                      source[offset] == '_' || source[offset] == '$')) return false;
                const size_t start = offset++;
                while (offset < source.size() &&
                       (isalnum((unsigned char)source[offset]) ||
                        source[offset] == '_' || source[offset] == '$')) ++offset;
                member_receiver = *value;
                member_name = source.substr(start, offset - start);
                has_member_receiver = true;
                AVM1Value member;
                if (!avm1_get_member(*value, member_name, &member))
                    return false;
                *value = member;
            } else if (consume('[')) {
                AVM1Value index, member;
                if (!parse_expression(0, &index) || !consume(']')) return false;
                std::string name;
                if (!avm1_to_string(index, &name)) return false;
                member_receiver = *value;
                member_name = name;
                has_member_receiver = true;
                if (!avm1_get_member(*value, name, &member)) return false;
                *value = member;
            } else if (consume('(')) {
                std::vector<AVM1Value> arguments;
                if (!consume(')')) {
                    for (;;) {
                        AVM1Value argument;
                        if (!parse_expression(0, &argument) ||
                            arguments.size() >= kMaxAVM1Stack) return false;
                        arguments.push_back(argument);
                        if (consume(')')) break;
                        if (!consume(',')) return false;
                    }
                }
                AVM1Value called = avm1_undefined();
                bool handled = false;
                if (!suppress_calls && has_member_receiver &&
                    member_receiver.type == AVM1ValueType::Object &&
                    member_receiver.object_id < g_state.avm1_objects.size()) {
                    if (!avm1_call_native_method(member_receiver, member_name,
                                                 arguments, &called, &handled))
                        return false;
                }
                if (!suppress_calls && !handled) {
                    if (value->type != AVM1ValueType::Function) return false;
                    const AVM1Value this_value = has_member_receiver
                        ? member_receiver : g_state.current_this;
                    if (!avm1_call_value(*value, this_value, arguments, &called))
                        return false;
                }
                *value = called;
                member_receiver = avm1_undefined();
                member_name.clear();
                has_member_receiver = false;
            } else {
                break;
            }
        }
        return true;
    }

    bool parse_unary(AVM1Value *value)
    {
        skip_space();
        if (consume('!')) {
            if (!parse_unary(value)) return false;
            *value = avm1_boolean(!avm1_to_boolean(*value));
            return true;
        }
        if (consume('-')) {
            if (!parse_unary(value)) return false;
            *value = avm1_number(-avm1_to_number(*value));
            return true;
        }
        if (consume('+')) {
            if (!parse_unary(value)) return false;
            *value = avm1_number(avm1_to_number(*value));
            return true;
        }
        return parse_primary(value);
    }

    bool parse_expression_body(int minimum_precedence, AVM1Value *value)
    {
        if (!parse_unary(value)) return false;
        for (;;) {
            skip_space();
            const size_t operator_start = offset;
            std::string op;
            static const char *const operators[] = {
                "===", "!==", "==", "!=", "<=", ">=", "&&", "||",
                "<", ">", "+", "-", "*", "/", "%",
            };
            for (const char *candidate : operators) {
                const size_t length = strlen(candidate);
                if (source.compare(offset, length, candidate) == 0) {
                    op = candidate;
                    break;
                }
            }
            int precedence = 0;
            if (op == "||") precedence = 1;
            else if (op == "&&") precedence = 2;
            else if (op == "==" || op == "!=" || op == "===" || op == "!==")
                precedence = 3;
            else if (op == "<" || op == ">" || op == "<=" || op == ">=")
                precedence = 4;
            else if (op == "+" || op == "-") precedence = 5;
            else if (op == "*" || op == "/" || op == "%") precedence = 6;
            if (precedence < minimum_precedence || precedence == 0) {
                offset = operator_start;
                break;
            }
            offset += op.size();
            AVM1Value right;
            const bool skip_right =
                (op == "&&" && !avm1_to_boolean(*value)) ||
                (op == "||" && avm1_to_boolean(*value));
            const bool previous_suppression = suppress_calls;
            suppress_calls = suppress_calls || skip_right;
            if (!parse_expression(precedence + 1, &right)) return false;
            suppress_calls = previous_suppression;
            if (op == "+") {
                if (value->type == AVM1ValueType::String ||
                    right.type == AVM1ValueType::String) {
                    std::string left_text, right_text;
                    if (!avm1_to_string(*value, &left_text) ||
                        !avm1_to_string(right, &right_text) ||
                        left_text.size() + right_text.size() > kMaxAVM1StringBytes)
                        return false;
                    *value = avm1_string(left_text + right_text);
                } else {
                    *value = avm1_number(avm1_to_number(*value) + avm1_to_number(right));
                }
            } else if (op == "-") {
                *value = avm1_number(avm1_to_number(*value) - avm1_to_number(right));
            } else if (op == "*") {
                *value = avm1_number(avm1_to_number(*value) * avm1_to_number(right));
            } else if (op == "/") {
                *value = avm1_number(avm1_to_number(*value) / avm1_to_number(right));
            } else if (op == "%") {
                *value = avm1_number(fmod(avm1_to_number(*value), avm1_to_number(right)));
            } else if (op == "==" || op == "!=" || op == "===" || op == "!==") {
                const bool strict = op == "===" || op == "!==";
                const bool equal = strict
                    ? value->type == right.type && avm1_abstract_equal(*value, right)
                    : avm1_abstract_equal(*value, right);
                *value = avm1_boolean(op == "==" || op == "===" ? equal : !equal);
            } else if (op == "&&") {
                *value = avm1_boolean(avm1_to_boolean(*value) &&
                    avm1_to_boolean(right));
            } else if (op == "||") {
                *value = avm1_boolean(avm1_to_boolean(*value) ||
                    avm1_to_boolean(right));
            } else {
                bool less = false, greater = false;
                if (value->type == AVM1ValueType::String &&
                    right.type == AVM1ValueType::String) {
                    less = value->string < right.string;
                    greater = value->string > right.string;
                } else {
                    const double left_number = avm1_to_number(*value);
                    const double right_number = avm1_to_number(right);
                    less = left_number < right_number;
                    greater = left_number > right_number;
                }
                const bool comparison = op == "<" ? less : op == ">" ? greater :
                    op == "<=" ? !greater : !less;
                *value = avm1_boolean(comparison);
            }
        }
        if (minimum_precedence == 0 && consume('?')) {
            AVM1Value when_true, when_false;
            const bool condition = avm1_to_boolean(*value);
            const bool previous_suppression = suppress_calls;
            suppress_calls = suppress_calls || !condition;
            if (!parse_expression(0, &when_true) || !consume(':')) {
                suppress_calls = previous_suppression;
                return false;
            }
            suppress_calls = previous_suppression || condition;
            if (!parse_expression(0, &when_false)) {
                suppress_calls = previous_suppression;
                return false;
            }
            suppress_calls = previous_suppression;
            *value = condition ? when_true : when_false;
        }
        return true;
    }

    bool parse_expression(int minimum_precedence, AVM1Value *value)
    {
        if (depth >= 64) return false;
        ++depth;
        const bool parsed = parse_expression_body(minimum_precedence, value);
        --depth;
        return parsed;
    }
};

AVM1Value avm1_eval_expression(const std::string &source)
{
    if (source.size() > kMaxAVM1StringBytes) {
        avm1_note_gap("eval: source exceeds limit");
        return avm1_undefined();
    }
    auto trim = [](const std::string &text) {
        size_t begin = 0, end = text.size();
        while (begin < end && isspace((unsigned char)text[begin])) ++begin;
        while (end > begin && isspace((unsigned char)text[end - 1])) --end;
        return text.substr(begin, end - begin);
    };
    auto evaluate = [](const std::string &expression, AVM1Value *value) {
        AVM1EvalParser parser = {expression};
        if (!parser.parse_expression(0, value)) return false;
        parser.skip_space();
        return parser.offset == expression.size();
    };
    auto find_assignment = [](const std::string &text) {
        char quote = 0;
        bool escaped = false;
        int nesting = 0;
        for (size_t index = 0; index < text.size(); ++index) {
            const char ch = text[index];
            if (quote) {
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == quote) quote = 0;
                continue;
            }
            if (ch == '\'' || ch == '"') quote = ch;
            else if (ch == '(' || ch == '[' || ch == '{') ++nesting;
            else if ((ch == ')' || ch == ']' || ch == '}') && nesting > 0) --nesting;
            else if (ch == '=' && nesting == 0 &&
                     (index == 0 || (text[index - 1] != '=' && text[index - 1] != '!' &&
                                     text[index - 1] != '<' && text[index - 1] != '>')) &&
                     (index + 1 == text.size() || text[index + 1] != '=')) return index;
        }
        return std::string::npos;
    };
    auto evaluate_lvalue = [&](const std::string &lhs, const AVM1Value &value) {
        if (lhs.empty()) return false;
        const auto valid_identifier = [](const std::string &name) {
            if (name.empty() ||
                !(isalpha((unsigned char)name[0]) || name[0] == '_' || name[0] == '$'))
                return false;
            for (char ch : name) {
                if (!(isalnum((unsigned char)ch) || ch == '_' || ch == '$')) return false;
            }
            return true;
        };
        if (valid_identifier(lhs)) return avm1_set_variable(lhs, value);

        char quote = 0;
        bool escaped = false;
        int bracket_depth = 0;
        size_t last_open_bracket = std::string::npos;
        size_t last_dot = std::string::npos;
        for (size_t index = 0; index < lhs.size(); ++index) {
            const char ch = lhs[index];
            if (quote) {
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == quote) quote = 0;
                continue;
            }
            if (ch == '\'' || ch == '"') quote = ch;
            else if (ch == '[') {
                if (bracket_depth++ == 0) last_open_bracket = index;
            } else if (ch == ']') {
                if (bracket_depth > 0) --bracket_depth;
            } else if (ch == '.' && bracket_depth == 0) {
                last_dot = index;
            }
        }
        std::string base;
        std::string property;
        if (!lhs.empty() && lhs.back() == ']' &&
            last_open_bracket != std::string::npos) {
            base = trim(lhs.substr(0, last_open_bracket));
            const std::string index_expression = lhs.substr(
                last_open_bracket + 1, lhs.size() - last_open_bracket - 2);
            AVM1Value target, index_value;
            if (base.empty() || !evaluate(base, &target) ||
                !evaluate(index_expression, &index_value) ||
                !avm1_to_string(index_value, &property)) return false;
            return avm1_set_member(target, property, value);
        }
        if (last_dot != std::string::npos) {
            base = trim(lhs.substr(0, last_dot));
            property = trim(lhs.substr(last_dot + 1));
            AVM1Value target;
            if (base.empty() || !valid_identifier(property) ||
                !evaluate(base, &target)) return false;
            return avm1_set_member(target, property, value);
        }
        return false;
    };

    AVM1Value last_value = avm1_undefined();
    char quote = 0;
    bool escaped = false;
    int nesting = 0;
    size_t statement_start = 0;
    size_t statement_count = 0;
    for (size_t index = 0; index <= source.size(); ++index) {
        const char ch = index < source.size() ? source[index] : ';';
        if (quote) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '\'' || ch == '"') quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{') ++nesting;
        else if ((ch == ')' || ch == ']' || ch == '}') && nesting > 0) --nesting;
        if (ch != ';' || nesting != 0) continue;
        if (++statement_count > 128) {
            avm1_note_gap("eval: statement count exceeds limit");
            return avm1_undefined();
        }
        const std::string statement = trim(source.substr(
            statement_start, index - statement_start));
        statement_start = index + 1;
        if (statement.empty()) continue;
        const size_t assignment = find_assignment(statement);
        if (assignment != std::string::npos) {
            const std::string lhs = trim(statement.substr(0, assignment));
            const std::string rhs = trim(statement.substr(assignment + 1));
            if (lhs.empty() || rhs.empty() || !evaluate(rhs, &last_value) ||
                !evaluate_lvalue(lhs, last_value)) {
                avm1_note_gap("eval: unsupported assignment");
                return avm1_undefined();
            }
        } else if (!evaluate(statement, &last_value)) {
            avm1_note_gap("eval: unsupported expression");
            return avm1_undefined();
        }
    }
    if (quote || nesting != 0) {
        avm1_note_gap("eval: unterminated expression");
        return avm1_undefined();
    }
    return last_value;
}

// --- Persistance SharedObject --------------------------------------------------
bool avm1_serialize(const AVM1Value &value, std::string *out, int depth)
{
    if (depth > 16 || out->size() > 1024 * 1024) return false;
    auto put_u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) out->push_back((char)(v >> (8 * i))); };
    switch (value.type) {
    case AVM1ValueType::Undefined: out->push_back(0); return true;
    case AVM1ValueType::Null: out->push_back(1); return true;
    case AVM1ValueType::Boolean: out->push_back(2); out->push_back(value.boolean ? 1 : 0); return true;
    case AVM1ValueType::Number: {
        out->push_back(3);
        char raw[sizeof(double)];
        memcpy(raw, &value.number, sizeof(raw));
        out->append(raw, sizeof(raw));
        return true;
    }
    case AVM1ValueType::String:
        out->push_back(4);
        put_u32((uint32_t)value.string.size());
        out->append(value.string);
        return true;
    case AVM1ValueType::Object: {
        if (value.object_id >= g_state.avm1_objects.size()) return false;
        const AVM1Object object = g_state.avm1_objects[value.object_id];
        out->push_back(object.is_array ? 6 : 5);
        put_u32(object.array_length);
        put_u32((uint32_t)object.properties.size());
        for (const auto &property : object.properties) {
            put_u32((uint32_t)property.first.size());
            out->append(property.first);
            if (!avm1_serialize(property.second, out, depth + 1)) return false;
        }
        return true;
    }
    default: out->push_back(0); return true;  // fonctions et clips ne sont pas persistés
    }
}

bool avm1_deserialize(const std::string &data, size_t *offset, int depth, AVM1Value *value)
{
    if (depth > 16 || *offset >= data.size()) return false;
    auto get_u32 = [&](uint32_t *v) {
        if (data.size() - *offset < 4) return false;
        *v = 0;
        for (int i = 0; i < 4; ++i) *v |= (uint32_t)(unsigned char)data[*offset + i] << (8 * i);
        *offset += 4;
        return true;
    };
    const unsigned char tag = (unsigned char)data[(*offset)++];
    switch (tag) {
    case 0: *value = avm1_undefined(); return true;
    case 1: *value = avm1_null(); return true;
    case 2:
        if (*offset >= data.size()) return false;
        *value = avm1_boolean(data[(*offset)++] != 0);
        return true;
    case 3: {
        if (data.size() - *offset < sizeof(double)) return false;
        double number;
        memcpy(&number, data.data() + *offset, sizeof(number));
        *offset += sizeof(number);
        *value = avm1_number(number);
        return true;
    }
    case 4: {
        uint32_t length;
        if (!get_u32(&length) || length > kMaxAVM1StringBytes || data.size() - *offset < length) return false;
        *value = avm1_string(data.substr(*offset, length));
        *offset += length;
        return true;
    }
    case 5: case 6: {
        uint32_t array_length, count;
        if (!get_u32(&array_length) || !get_u32(&count) || count > kMaxAVM1ObjectProperties) return false;
        if (!avm1_create_object(tag == 6, value)) return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t key_length;
            if (!get_u32(&key_length) || key_length > kMaxAVM1StringBytes ||
                data.size() - *offset < key_length) return false;
            const std::string key = data.substr(*offset, key_length);
            *offset += key_length;
            AVM1Value child;
            if (!avm1_deserialize(data, offset, depth + 1, &child) ||
                !avm1_set_member(*value, key, child)) return false;
        }
        if (tag == 6 && array_length <= kMaxAVM1ArrayLength)
            g_state.avm1_objects[value->object_id].array_length =
                std::max(g_state.avm1_objects[value->object_id].array_length, array_length);
        return true;
    }
    default: return false;
    }
}

std::string avm1_shared_object_key(const std::string &name)
{
    uint32_t hash = 2166136261u;
    std::string clean;
    for (unsigned char ch : name) {
        hash = (hash ^ ch) * 16777619u;
        if (clean.size() < 30) clean += isalnum(ch) ? (char)ch : '_';
    }
    char suffix[16];
    snprintf(suffix, sizeof(suffix), "-%08x", (unsigned)hash);
    return "so-" + clean + suffix;
}

bool avm1_shared_object_flush(uint32_t object_id)
{
    if (object_id >= g_state.avm1_objects.size()) return false;
    const AVM1Object &object = g_state.avm1_objects[object_id];
    auto data = object.properties.find("data");
    if (data == object.properties.end()) return false;
    std::string blob;
    if (!avm1_serialize(data->second, &blob, 0)) return false;
    return f3d_save_write(avm1_shared_object_key(object.native_name).c_str(),
                          blob.data(), blob.size()) == 0;
}

AVM1Value avm1_shared_object_get_local(const std::string &name)
{
    for (uint32_t id : g_state.shared_objects) {
        if (g_state.avm1_objects[id].native_name == name) return avm1_object_ref(id);
    }
    AVM1Value shared;
    if (g_state.shared_objects.size() >= 16 || !avm1_make_native_object("SharedObjectInstance", &shared))
        return avm1_undefined();
    g_state.avm1_objects[shared.object_id].native_name = name;
    AVM1Value data = avm1_undefined();
    std::string blob(256 * 1024, '\0');
    size_t loaded = 0;
    if (f3d_save_read(avm1_shared_object_key(name).c_str(), &blob[0], blob.size(), &loaded) == 0) {
        blob.resize(loaded);
        size_t offset = 0;
        if (!avm1_deserialize(blob, &offset, 0, &data) || data.type != AVM1ValueType::Object)
            data = avm1_undefined();
    }
    g_last_error[0] = '\0';  // un fichier absent est le cas normal d'un premier lancement
    if (data.type != AVM1ValueType::Object && !avm1_create_object(false, &data)) return avm1_undefined();
    g_state.avm1_objects[shared.object_id].properties["data"] = data;
    g_state.shared_objects.push_back(shared.object_id);
    return shared;
}

void avm1_flush_shared_objects()
{
    for (uint32_t id : g_state.shared_objects) avm1_shared_object_flush(id);
}

// --- Date ------------------------------------------------------------------------
double avm1_now_ms()
{
    return (double)time(NULL) * 1000.0 + (double)(f3d_platform_milliseconds() % 1000);
}

static time_t avm1_mktime_utc(struct tm *parts)
{
    if (!parts) return (time_t)-1;
#ifdef _WIN32
    return _mkgmtime(parts);
#else
    int64_t year = (int64_t)parts->tm_year + 1900;
    int64_t month = (int64_t)parts->tm_mon;
    if (month >= 12 || month < 0) {
        int64_t year_delta = month / 12;
        month %= 12;
        if (month < 0) {
            month += 12;
            --year_delta;
        }
        year += year_delta;
    }
    const int64_t m = month + 1;
    const int64_t y = year - (m <= 2 ? 1 : 0);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (int64_t)parts->tm_mday - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097 + doe - 719468;
    const int64_t total_sec = days * 86400LL +
        (int64_t)parts->tm_hour * 3600LL +
        (int64_t)parts->tm_min * 60LL +
        (int64_t)parts->tm_sec;
    return (time_t)total_sec;
#endif
}

bool avm1_date_method(const AVM1Object &date, const std::string &method, AVM1Value *result)
{
    const double ms = date.native_number;
    if (method == "getTime" || method == "valueOf") { *result = avm1_number(ms); return true; }
    if (method == "getTimezoneOffset") {
        const time_t probe = isfinite(ms) ? (time_t)floor(ms / 1000.0) : (time_t)0;
        const struct tm *utc_ptr = gmtime(&probe);
        if (!utc_ptr) { *result = avm1_number(0); return true; }
        struct tm utc_tm = *utc_ptr;
        const struct tm *loc_ptr = localtime(&probe);
        if (!loc_ptr) { *result = avm1_number(0); return true; }
        struct tm loc_tm = *loc_ptr;
        const time_t utc_as_utc = avm1_mktime_utc(&utc_tm);
        const time_t loc_as_utc = avm1_mktime_utc(&loc_tm);
        if (utc_as_utc == (time_t)-1 || loc_as_utc == (time_t)-1) {
            *result = avm1_number(0);
        } else {
            *result = avm1_number((double)(utc_as_utc - loc_as_utc) / 60.0);
        }
        return true;
    }
    if (!isfinite(ms)) { *result = avm1_number(NAN); return true; }
    const bool utc = method.compare(0, 6, "getUTC") == 0;
    const std::string field = utc ? method.substr(6)
        : (method.compare(0, 3, "get") == 0 ? method.substr(3) : std::string());
    if (field.empty()) return false;
    const time_t seconds = (time_t)floor(ms / 1000.0);
    const struct tm *parts = utc ? gmtime(&seconds) : localtime(&seconds);
    if (!parts) { *result = avm1_number(NAN); return true; }
    const double millis = ms - floor(ms / 1000.0) * 1000.0;
    if (field == "FullYear") *result = avm1_number(parts->tm_year + 1900);
    else if (field == "Year") *result = avm1_number(parts->tm_year);
    else if (field == "Month") *result = avm1_number(parts->tm_mon);
    else if (field == "Date") *result = avm1_number(parts->tm_mday);
    else if (field == "Day") *result = avm1_number(parts->tm_wday);
    else if (field == "Hours") *result = avm1_number(parts->tm_hour);
    else if (field == "Minutes") *result = avm1_number(parts->tm_min);
    else if (field == "Seconds") *result = avm1_number(parts->tm_sec);
    else if (field == "Milliseconds") *result = avm1_number(millis);
    else return false;
    return true;
}

bool avm1_date_set_method(AVM1Object *date, const std::string &method,
                          const std::vector<AVM1Value> &args, AVM1Value *result)
{
    if (method.compare(0, 3, "set") != 0 || args.empty()) return false;
    const bool utc = method.compare(0, 6, "setUTC") == 0;
    const std::string field = utc ? method.substr(6) : method.substr(3);
    if (field != "FullYear" && field != "Year" && field != "Month" &&
        field != "Date" && field != "Hours" && field != "Minutes" &&
        field != "Seconds" && field != "Milliseconds") {
        return false;
    }
    const double base_ms = isfinite(date->native_number) ? date->native_number : 0.0;
    const time_t base_sec = (time_t)floor(base_ms / 1000.0);
    double millis = base_ms - floor(base_ms / 1000.0) * 1000.0;
    const struct tm *src = utc ? gmtime(&base_sec) : localtime(&base_sec);
    if (!src) {
        date->native_number = NAN;
        *result = avm1_number(NAN);
        return true;
    }
    struct tm parts = *src;
    parts.tm_isdst = utc ? 0 : -1;
    auto arg_i = [&](size_t idx, int fallback) -> int {
        if (idx >= args.size()) return fallback;
        const double v = avm1_to_number(args[idx]);
        return isfinite(v) ? (int)floor(v) : fallback;
    };
    if (field == "FullYear") {
        parts.tm_year = arg_i(0, parts.tm_year + 1900) - 1900;
        if (args.size() > 1) parts.tm_mon = arg_i(1, parts.tm_mon);
        if (args.size() > 2) parts.tm_mday = arg_i(2, parts.tm_mday);
    } else if (field == "Year") {
        int y = arg_i(0, parts.tm_year);
        if (y >= 0 && y <= 99) parts.tm_year = y;
        else parts.tm_year = y - 1900;
    } else if (field == "Month") {
        parts.tm_mon = arg_i(0, parts.tm_mon);
        if (args.size() > 1) parts.tm_mday = arg_i(1, parts.tm_mday);
    } else if (field == "Date") {
        parts.tm_mday = arg_i(0, parts.tm_mday);
    } else if (field == "Hours") {
        parts.tm_hour = arg_i(0, parts.tm_hour);
        if (args.size() > 1) parts.tm_min = arg_i(1, parts.tm_min);
        if (args.size() > 2) parts.tm_sec = arg_i(2, parts.tm_sec);
        if (args.size() > 3) millis = avm1_to_number(args[3]);
    } else if (field == "Minutes") {
        parts.tm_min = arg_i(0, parts.tm_min);
        if (args.size() > 1) parts.tm_sec = arg_i(1, parts.tm_sec);
        if (args.size() > 2) millis = avm1_to_number(args[2]);
    } else if (field == "Seconds") {
        parts.tm_sec = arg_i(0, parts.tm_sec);
        if (args.size() > 1) millis = avm1_to_number(args[1]);
    } else if (field == "Milliseconds") {
        millis = avm1_to_number(args[0]);
    }
    const time_t updated = utc ? avm1_mktime_utc(&parts) : mktime(&parts);
    date->native_number = (updated == (time_t)-1 || !isfinite(millis))
        ? NAN : (double)updated * 1000.0 + millis;
    *result = avm1_number(date->native_number);
    return true;
}

// --- Sound -----------------------------------------------------------------------
int avm1_sound_id_for_linkage(const std::string &name)
{
    for (const F3DLinkage &linkage : g_state.symbol_linkages) {
        if (linkage.name == name) return linkage.character_id;
    }
    return -1;
}

std::string avm1_number_to_radix(double value, int radix)
{
    if (!isfinite(value)) return isnan(value) ? "NaN" : (value < 0 ? "-Infinity" : "Infinity");
    if (radix < 2 || radix > 36) radix = 10;
    if (radix == 10) { std::string text; avm1_to_string(avm1_number(value), &text); return text; }
    const bool negative = value < 0;
    const double absolute = fabs(value);
    if (absolute >= (double)std::numeric_limits<unsigned long long>::max()) {
        std::string fallback;
        avm1_to_string(avm1_number(value), &fallback);
        return fallback;
    }
    unsigned long long whole = (unsigned long long)floor(absolute);
    double fraction = absolute - (double)whole;
    std::string digits;
    do { digits += "0123456789abcdefghijklmnopqrstuvwxyz"[whole % (unsigned)radix]; whole /= (unsigned)radix; }
    while (whole);
    std::reverse(digits.begin(), digits.end());
    if (fraction > 0) {
        digits += '.';
        for (int precision = 0; precision < 32 && fraction > 0; ++precision) {
            fraction *= radix;
            const unsigned digit = (unsigned)floor(fraction);
            digits += "0123456789abcdefghijklmnopqrstuvwxyz"[std::min(digit, 35u)];
            fraction -= digit;
        }
    }
    if (negative) digits.insert(digits.begin(), '-');
    return digits;
}

// Méthodes des objets natifs. handled=false laisse la main aux branches génériques.
bool avm1_call_native_method(const AVM1Value &object, const std::string &method,
                             const std::vector<AVM1Value> &args, AVM1Value *result,
                             bool *handled)
{
    *handled = true;
    AVM1Object &native = g_state.avm1_objects[object.object_id];
    const std::string kind = native.native_class;
    auto invoke_callback = [&](const char *name,
                               const std::vector<AVM1Value> &callback_args) {
        AVM1Value callback;
        if (!avm1_get_member(object, name, &callback)) return false;
        if (callback.type == AVM1ValueType::Undefined) return true;
        if (callback.type != AVM1ValueType::Function) {
            avm1_note_gap(kind + "." + name + ": callback is not callable");
            return true;
        }
        AVM1Value ignored;
        return avm1_call_value(callback, object, callback_args, &ignored);
    };
    if (kind == "Key") {
        if (method == "isDown") {
            const double code = args.empty() ? -1 : avm1_to_number(args[0]);
            if (code >= 1 && code < 256) {
                f3d_platform_learn_key((uint8_t)code);
            }
            *result = avm1_boolean(code >= 0 && code < 256 && g_state.keys_down[(int)code]);
        } else if (method == "getCode") {
            if (g_state.last_key_code) {
                f3d_platform_learn_key(g_state.last_key_code);
            }
            *result = avm1_number(g_state.last_key_code);
        } else if (method == "getAscii") {
            const int code = g_state.last_key_code;
            const bool shifted = g_state.keys_down[16];
            *result = avm1_number(code >= 'A' && code <= 'Z' && !shifted ? code + 32 : (code >= 32 && code < 127 ? code : (code == 13 ? 13 : (code == 8 ? 8 : 0))));
        } else if (method == "isToggled") {
            *result = avm1_boolean(false);
        } else if (method == "addListener") {
            *result = avm1_boolean(!args.empty() && avm1_add_listener(&g_state.key_listeners, args[0]));
        } else if (method == "removeListener") {
            *result = avm1_boolean(!args.empty() && avm1_remove_listener(&g_state.key_listeners, args[0]));
        } else *handled = false;
    } else if (kind == "MovieClipLoader") {
        if (method == "addListener") {
            *result = avm1_boolean(!args.empty() &&
                avm1_add_listener(&native.native_listeners, args[0]));
        } else if (method == "removeListener") {
            *result = avm1_boolean(!args.empty() &&
                avm1_remove_listener(&native.native_listeners, args[0]));
        } else if (method == "loadClip" && args.size() >= 2) {
            std::string url;
            AVM1Value target = args[1];
            if (target.type != AVM1ValueType::MovieClip) {
                std::string path;
                if (avm1_to_string(target, &path)) target = avm1_resolve_movieclip(path);
            }
            if (!avm1_to_string(args[0], &url)) return false;
            if (target.type == AVM1ValueType::MovieClip) {
                if (!avm1_broadcast(native.native_listeners, "onLoadStart", {target}))
                    return false;
                const bool loaded = avm1_load_movie_into(url, target);
                if (loaded) {
                    if (!avm1_broadcast(native.native_listeners, "onLoadProgress",
                            {target, avm1_number(1), avm1_number(1)}) ||
                        !avm1_broadcast(native.native_listeners, "onLoadComplete",
                            {target, avm1_number(0)}) ||
                        !avm1_broadcast(native.native_listeners, "onLoadInit", {target}))
                        return false;
                } else if (!avm1_broadcast(native.native_listeners, "onLoadError",
                               {target, avm1_string("Local F3DT load failed")})) {
                    return false;
                }
                *result = avm1_boolean(loaded);
            } else {
                avm1_note_gap("MovieClipLoader.loadClip: invalid target");
                *result = avm1_boolean(false);
            }
        } else if (method == "unloadClip" && !args.empty()) {
            AVM1Value target = args[0];
            if (target.type != AVM1ValueType::MovieClip) {
                std::string path;
                if (avm1_to_string(target, &path)) target = avm1_resolve_movieclip(path);
            }
            if (target.type == AVM1ValueType::MovieClip) {
                avm1_unload_movie(target);
                *result = avm1_boolean(true);
            } else {
                *result = avm1_boolean(false);
            }
        } else if (method == "getProgress") {
            if (!avm1_create_object(false, result) ||
                !avm1_set_member(*result, "bytesLoaded", avm1_number(0)) ||
                !avm1_set_member(*result, "bytesTotal", avm1_number(0))) return false;
        } else *handled = false;
    } else if (kind == "Mouse") {
        if (method == "addListener") {
            *result = avm1_boolean(!args.empty() && avm1_add_listener(&g_state.mouse_listeners, args[0]));
        } else if (method == "removeListener") {
            *result = avm1_boolean(!args.empty() && avm1_remove_listener(&g_state.mouse_listeners, args[0]));
        } else if (method == "show") {
            f3d_platform_set_mouse_visible(true);
            *result = avm1_number(1);
        } else if (method == "hide") {
            f3d_platform_set_mouse_visible(false);
            *result = avm1_number(0);
        } else *handled = false;
    } else if (kind == "Stage") {
        if (method == "addListener") {
            *result = avm1_boolean(!args.empty() && avm1_add_listener(&g_state.stage_listeners, args[0]));
        } else if (method == "removeListener") {
            *result = avm1_boolean(!args.empty() && avm1_remove_listener(&g_state.stage_listeners, args[0]));
        } else *handled = false;
    } else if (kind == "MochiAd") {
        if (method == "showPreGameAd" || method == "showInterLevelAd" ||
            method == "showTimedAd" || method == "showClickAwayAd" ||
            method == "unload" || method == "loadCommunicator") {
            if (!args.empty() && args[0].type == AVM1ValueType::Object &&
                args[0].object_id < g_state.avm1_objects.size()) {
                const auto &opts = g_state.avm1_objects[args[0].object_id].properties;
                auto cb_it = opts.find("ad_finished");
                if (cb_it == opts.end()) cb_it = opts.find("ad_skipped");
                if (cb_it != opts.end() && cb_it->second.type == AVM1ValueType::Function) {
                    AVM1Value ignored;
                    avm1_call_value(cb_it->second, args[0], {}, &ignored);
                }
            }
            *result = avm1_boolean(true);
        } else {
            *result = avm1_boolean(true);
        }
    } else if (kind == "IME") {
        if (method == "getEnabled") {
            auto it = native.properties.find("__enabled");
            *result = avm1_boolean(it != native.properties.end() && avm1_to_boolean(it->second));
        } else if (method == "setEnabled") {
            const bool en = !args.empty() && avm1_to_boolean(args[0]);
            native.properties["__enabled"] = avm1_boolean(en);
            *result = avm1_boolean(en);
        } else if (method == "getConversionMode") {
            auto it = native.properties.find("__mode");
            *result = it != native.properties.end() ? it->second : avm1_string("UNKNOWN");
        } else if (method == "setConversionMode") {
            std::string mode = "UNKNOWN";
            if (!args.empty()) avm1_to_string(args[0], &mode);
            native.properties["__mode"] = avm1_string(mode);
            *result = avm1_boolean(true);
        } else if (method == "doConversion" || method == "setCompositionString") {
            *result = avm1_undefined();
        } else *handled = false;
    } else if (kind == "Camera" || kind == "Microphone") {
        if (method == "get") {
            *result = avm1_null();
        } else *handled = false;
    } else if (kind == "StyleSheet") {
        AVM1Value styles_val;
        auto sit = native.properties.find("__styles");
        if (sit == native.properties.end() || sit->second.type != AVM1ValueType::Object) {
            avm1_create_object(false, &styles_val);
            native.properties["__styles"] = styles_val;
        } else {
            styles_val = sit->second;
        }
        if (method == "setStyle" && args.size() >= 2) {
            std::string sel;
            if (!avm1_to_string(args[0], &sel)) return false;
            g_state.avm1_objects[styles_val.object_id].properties[sel] = args[1];
            *result = avm1_undefined();
        } else if (method == "getStyle" && !args.empty()) {
            std::string sel;
            if (!avm1_to_string(args[0], &sel)) return false;
            const auto &sp = g_state.avm1_objects[styles_val.object_id].properties;
            auto found = sp.find(sel);
            *result = found != sp.end() ? found->second : avm1_undefined();
        } else if (method == "getStyleNames") {
            AVM1Value out;
            if (!avm1_create_object(true, &out)) return false;
            const auto &sp = g_state.avm1_objects[styles_val.object_id].properties;
            size_t idx = 0;
            for (const auto &kv : sp) {
                g_state.avm1_objects[out.object_id].properties[std::to_string(idx++)] =
                    avm1_string(kv.first);
            }
            g_state.avm1_objects[out.object_id].properties["length"] = avm1_number((double)idx);
            *result = out;
        } else if (method == "clear") {
            g_state.avm1_objects[styles_val.object_id].properties.clear();
            *result = avm1_undefined();
        } else if (method == "parseCSS") {
            *result = avm1_boolean(true);
        } else if (method == "transform") {
            AVM1Value tf;
            if (!avm1_make_native_object("TextFormat", &tf)) return false;
            *result = tf;
        } else if (method == "load" && !args.empty()) {
            std::string url, body;
            if (!avm1_to_string(args[0], &url)) return false;
            const bool ok = avm1_read_local_text(url, &body);
            if (!ok) avm1_note_gap("StyleSheet.load(" + url + ")");
            avm1_call_member(object, "onLoad", {avm1_boolean(ok)});
            *result = avm1_boolean(ok);
        } else *handled = false;
    } else if (kind == "PortalStub") {
        (void)method;
        *result = avm1_boolean(true);
    } else if (kind == "LocalConnection") {
        if (method == "connect" && !args.empty()) {
            std::string name;
            if (!avm1_to_string(args[0], &name)) return false;
            auto existing = g_state.local_connections.find(name);
            if (existing != g_state.local_connections.end() &&
                existing->second != object.object_id) {
                *result = avm1_boolean(false);
            } else {
                for (auto it = g_state.local_connections.begin();
                     it != g_state.local_connections.end();) {
                    if (it->second == object.object_id)
                        it = g_state.local_connections.erase(it);
                    else ++it;
                }
                g_state.local_connections[name] = object.object_id;
                native.native_int = 1;
                *result = avm1_boolean(true);
            }
        } else if (method == "send" && args.size() >= 2) {
            std::string name, method_name;
            if (!avm1_to_string(args[0], &name) ||
                !avm1_to_string(args[1], &method_name)) return false;
            auto connection = g_state.local_connections.find(name);
            if (connection == g_state.local_connections.end() ||
                connection->second >= g_state.avm1_objects.size()) {
                *result = avm1_boolean(false);
                avm1_note_gap("LocalConnection.send: destination unavailable");
            } else {
                AVM1Value recipient = avm1_object_ref(connection->second);
                AVM1Value client;
                if (!avm1_get_member(recipient, "client", &client)) return false;
                if (client.type == AVM1ValueType::Undefined) client = recipient;
                AVM1Value callback;
                if (!avm1_get_member(client, method_name, &callback)) return false;
                if (callback.type != AVM1ValueType::Function) {
                    *result = avm1_boolean(false);
                    avm1_note_gap("LocalConnection.send: destination method unavailable");
                } else {
                    std::vector<AVM1Value> call_args(args.begin() + 2, args.end());
                    AVM1Value ignored;
                    if (!avm1_call_value(callback, client, call_args, &ignored)) return false;
                    *result = avm1_boolean(true);
                }
            }
        } else if (method == "close") {
            for (auto it = g_state.local_connections.begin();
                 it != g_state.local_connections.end();) {
                if (it->second == object.object_id) it = g_state.local_connections.erase(it);
                else ++it;
            }
            native.native_int = 0;
            *result = avm1_undefined();
        } else if (method == "allowDomain" || method == "allowInsecureDomain") {
            *result = avm1_undefined();
        } else *handled = false;
    } else if (kind == "XMLSocket") {
        if (method == "connect") {
            avm1_note_gap("XMLSocket.connect: network sockets unavailable");
            if (!invoke_callback("onConnect", {avm1_boolean(false)})) return false;
            *result = avm1_boolean(false);
        } else if (method == "send") {
            avm1_note_gap("XMLSocket.send: network sockets unavailable");
            *result = avm1_boolean(false);
        } else if (method == "close") {
            *result = avm1_undefined();
        } else *handled = false;
    } else if (kind == "NetConnection") {
        if (method == "connect") {
            avm1_note_gap("NetConnection.connect: streaming unavailable");
            AVM1Value status;
            if (!avm1_create_object(false, &status) ||
                !avm1_set_member(status, "code",
                    avm1_string("NetConnection.Connect.Failed")) ||
                !avm1_set_member(status, "level", avm1_string("error")) ||
                !invoke_callback("onStatus", {status})) return false;
            *result = avm1_boolean(false);
        } else if (method == "close") {
            *result = avm1_undefined();
        } else if (method == "call") {
            avm1_note_gap("NetConnection.call: streaming unavailable");
            *result = avm1_undefined();
        } else if (method == "addHeader") {
            avm1_note_gap("NetConnection.addHeader: streaming unavailable");
            *result = avm1_undefined();
        } else *handled = false;
    } else if (kind == "NetStream") {
        if (method == "play") {
            avm1_note_gap("NetStream.play: streaming unavailable");
            AVM1Value status;
            if (!avm1_create_object(false, &status) ||
                !avm1_set_member(status, "code",
                    avm1_string("NetStream.Play.StreamNotFound")) ||
                !avm1_set_member(status, "level", avm1_string("error")) ||
                !invoke_callback("onStatus", {status})) return false;
            *result = avm1_undefined();
        } else if (method == "close" || method == "pause" ||
                   method == "resume" || method == "seek" ||
                   method == "setBufferTime" || method == "attachAudio" ||
                   method == "attachVideo" || method == "publish" ||
                   method == "send" || method == "receiveAudio" ||
                   method == "receiveVideo" || method == "togglePause") {
            avm1_note_gap("NetStream." + method + ": streaming unavailable");
            *result = method == "attachVideo" || method == "publish" ||
                method == "send" ? avm1_boolean(false) : avm1_undefined();
        } else *handled = false;
    } else if (kind == "Video") {
        if (method == "attachVideo" || method == "attachNetStream") {
            avm1_note_gap("Video.attach: video rendering unavailable");
            *result = avm1_boolean(false);
        } else if (method == "clear") {
            *result = avm1_undefined();
        } else *handled = false;
    } else if ((kind == "BitmapFilter" || kind == "BlurFilter" ||
                kind == "GlowFilter" || kind == "DropShadowFilter" ||
                kind == "BevelFilter" || kind == "GradientGlowFilter" ||
                kind == "GradientBevelFilter" || kind == "ColorMatrixFilter" ||
                kind == "ConvolutionFilter" || kind == "DisplacementMapFilter") &&
               method == "clone") {
        const AVM1Object source = native;
        if (!avm1_make_native_object(source.native_class.c_str(), result)) return false;
        for (const auto &property : source.properties) {
            if (!avm1_set_member(*result, property.first, property.second)) return false;
        }
    } else if (kind == "ContextMenu") {
        if (method == "hideBuiltInItems") {
            AVM1Value built_in_items;
            if (avm1_get_member(object, "builtInItems", &built_in_items) &&
                built_in_items.type == AVM1ValueType::Object) {
                static const char *const item_names[] = {
                    "forwardAndBack", "loop", "play", "print", "quality",
                    "rewind", "save", "zoom",
                };
                for (const char *name : item_names) {
                    if (!avm1_set_member(built_in_items, name, avm1_boolean(false)))
                        return false;
                }
            }
            *result = avm1_undefined();
        } else if (method == "copy") {
            const AVM1Object source = native;
            if (!avm1_make_native_object("ContextMenu", result)) return false;
            for (const auto &property : source.properties) {
                if (!avm1_set_member(*result, property.first, property.second)) return false;
            }
        } else *handled = false;
    } else if (kind == "ContextMenuItem") {
        if (method == "copy") {
            const AVM1Object source = native;
            if (!avm1_make_native_object("ContextMenuItem", result)) return false;
            for (const auto &property : source.properties) {
                if (!avm1_set_member(*result, property.first, property.second)) return false;
            }
        } else *handled = false;
    } else if (kind == "SystemSecurity") {
        if (method == "allowDomain" || method == "allowInsecureDomain") {
            avm1_note_gap("System.security." + method + " (sandbox not enforced)");
        } else if (method == "loadPolicyFile") {
            // Local offline player: no cross-domain policy files to fetch.
        } else if (method == "setClipboard") {
            *result = avm1_boolean(false);
        } else *handled = false;
    } else if (kind == "SharedObject") {
        if (method == "getLocal" && !args.empty()) {
            std::string name;
            if (!avm1_to_string(args[0], &name)) return false;
            *result = avm1_shared_object_get_local(name);
        } else *handled = false;
    } else if (kind == "SharedObjectInstance") {
        if (method == "flush") {
            *result = avm1_boolean(avm1_shared_object_flush(object.object_id));
        } else if (method == "clear") {
            AVM1Value empty;
            if (!avm1_create_object(false, &empty)) return false;
            g_state.avm1_objects[object.object_id].properties["data"] = empty;
        } else if (method == "getSize") {
            size_t total_bytes = 0;
            auto data_it = object.object_id < g_state.avm1_objects.size()
                ? g_state.avm1_objects[object.object_id].properties.find("data")
                : g_state.avm1_objects[0].properties.end();
            if (object.object_id < g_state.avm1_objects.size() &&
                data_it != g_state.avm1_objects[object.object_id].properties.end()) {
                std::string blob;
                if (avm1_serialize(data_it->second, &blob, 0)) total_bytes = blob.size();
            }
            *result = avm1_number((double)total_bytes);
        } else *handled = false;
    } else if (kind == "String") {
        if (method == "fromCharCode") {
            std::vector<uint16_t> units;
            units.reserve(std::min(args.size(), kMaxAVM1StringBytes));
            for (const AVM1Value &arg : args) {
                if (units.size() >= kMaxAVM1StringBytes) break;
                units.push_back((uint16_t)(avm1_to_uint32(arg) & 0xFFFFu));
            }
            std::string text;
            for (size_t index = 0; index < units.size(); ++index) {
                uint32_t codepoint = units[index];
                if (codepoint >= 0xD800 && codepoint <= 0xDBFF &&
                    index + 1 < units.size() && units[index + 1] >= 0xDC00 &&
                    units[index + 1] <= 0xDFFF) {
                    codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                        (units[++index] - 0xDC00);
                } else if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
                    codepoint = 0xFFFD;
                }
                text += avm1_utf8_from_cp(codepoint);
            }
            *result = avm1_string(text);
        } else *handled = false;
    } else if (kind == "Object") {
        if (method == "registerClass" && args.size() >= 2) {
            std::string linkage_name;
            if (!avm1_to_string(args[0], &linkage_name) || linkage_name.empty()) {
                *result = avm1_boolean(false);
            } else if (args[1].type == AVM1ValueType::Function) {
                g_state.registered_classes[linkage_name] = args[1];
                *result = avm1_boolean(true);
            } else if (args[1].type == AVM1ValueType::Null ||
                       args[1].type == AVM1ValueType::Undefined) {
                g_state.registered_classes.erase(linkage_name);
                *result = avm1_boolean(true);
            } else {
                *result = avm1_boolean(false);
            }
        } else *handled = false;
    } else if (kind == "Date") {
        if (method == "setTime" && !args.empty()) {
            native.native_number = avm1_to_number(args[0]);
            *result = avm1_number(native.native_number);
        } else if (!avm1_date_method(native, method, result) &&
                   !avm1_date_set_method(&native, method, args, result)) {
            if (method == "toString") {
                const time_t seconds = (time_t)floor(native.native_number / 1000.0);
                char text[64] = "";
                const struct tm *parts = localtime(&seconds);
                if (parts) strftime(text, sizeof(text), "%a %b %d %H:%M:%S GMT%z %Y", parts);
                *result = avm1_string(text);
            } else if (method == "toUTCString" || method == "toGMTString") {
                const time_t seconds = (time_t)floor(native.native_number / 1000.0);
                char text[64] = "";
                const struct tm *parts = gmtime(&seconds);
                if (parts) strftime(text, sizeof(text), "%a %b %d %H:%M:%S GMT+0000 %Y", parts);
                *result = avm1_string(text);
            } else *handled = false;
        }
    } else if (kind == "SoundMixer") {
        if (method == "setVolume") {
            const double requested = args.empty() ? 100 : avm1_to_number(args[0]);
            const double volume = isfinite(requested)
                ? std::max(0.0, std::min(100.0, requested)) : 0.0;
            native.native_number = volume;
            f3d_platform_set_master_volume((uint8_t)volume);
        } else if (method == "getVolume") {
            *result = avm1_number(native.native_number);
        } else if (method == "stopAll") {
            f3d_platform_stop_sounds();
        } else *handled = false;
    } else if (kind == "Sound") {
        if (method == "attachSound") {
            std::string name;
            native.native_int = args.empty() || !avm1_to_string(args[0], &name)
                ? -1 : avm1_sound_id_for_linkage(name);
            if (native.native_int < 0) avm1_note_gap("Sound.attachSound(linkage inconnu)");
        } else if (method == "start") {
            if (native.native_int >= 0) {
                const double raw_offset = !args.empty() ? avm1_to_number(args[0]) : 0.0;
                const double offset_ms = (isfinite(raw_offset) && raw_offset > 0.0)
                    ? raw_offset * 1000.0 : 0.0;
                const double raw_loops = args.size() > 1 ? avm1_to_number(args[1]) : 1;
                const uint16_t loops = !isfinite(raw_loops) || raw_loops < 1 ? 1
                    : (raw_loops >= 65535 ? 65535 : (uint16_t)raw_loops);
                const double volume = std::max(0.0, std::min(100.0, native.native_number));
                native.properties["__playing"] = avm1_boolean(true);
                native.properties["__start_ms"] = avm1_number(avm1_now_ms());
                native.properties["__offset_ms"] = avm1_number(offset_ms);
                native.properties["__loops"] = avm1_number((double)loops);
                f3d_platform_play_sound((uint16_t)native.native_int, loops, 0,
                                        (uint8_t)volume, object.object_id + 1,
                                        sound_asset_root((uint16_t)native.native_int),
                                        sound_asset_file_id((uint16_t)native.native_int));
            }
        } else if (method == "stop") {
            native.properties["__playing"] = avm1_boolean(false);
            native.properties["__offset_ms"] = avm1_number(0.0);
            std::string name;
            if (!args.empty() && avm1_to_string(args[0], &name)) {
                const int id = avm1_sound_id_for_linkage(name);
                if (id >= 0) f3d_platform_stop_sound((uint16_t)id);
            } else if (native.native_int >= 0) {
                f3d_platform_stop_sound_instance(object.object_id + 1);
            } else {
                f3d_platform_stop_sounds();
            }
        } else if (method == "setVolume") {
            const double requested = args.empty() ? 100 : avm1_to_number(args[0]);
            const double volume = isfinite(requested)
                ? std::max(0.0, std::min(100.0, requested)) : 0.0;
            native.native_number = volume;
            if (native.native_int >= 0) {
                f3d_platform_set_sound_volume(object.object_id + 1, (uint8_t)volume);
            }
        } else if (method == "getVolume") {
            *result = avm1_number(native.native_number);
        } else if (method == "setPan" && !args.empty()) {
            double pan = avm1_to_number(args[0]);
            if (!isfinite(pan)) pan = 0.0;
            pan = std::max(-100.0, std::min(100.0, pan));
            native.properties["__pan"] = avm1_number(pan);
        } else if (method == "getPan") {
            auto pit = native.properties.find("__pan");
            *result = pit != native.properties.end() ? pit->second : avm1_number(0);
        } else if (method == "setTransform" && !args.empty() && args[0].type == AVM1ValueType::Object) {
            native.properties["__xform"] = args[0];
        } else if (method == "getTransform") {
            auto xit = native.properties.find("__xform");
            if (xit != native.properties.end()) {
                *result = xit->second;
            } else if (avm1_create_object(false, result)) {
                avm1_set_member(*result, "ll", avm1_number(100));
                avm1_set_member(*result, "lr", avm1_number(0));
                avm1_set_member(*result, "rl", avm1_number(0));
                avm1_set_member(*result, "rr", avm1_number(100));
            }
        } else if (method == "loadSound") {
            std::string url;
            if (!args.empty()) avm1_to_string(args[0], &url);
            avm1_note_gap("Sound.loadSound(" + url + ")");
            avm1_call_member(object, "onLoad", {avm1_boolean(false)});
            *result = avm1_undefined();
        } else if (method == "getBytesLoaded" || method == "getBytesTotal") {
            *result = avm1_number(0);
        } else *handled = false;
    } else if (kind == "Color") {
        if (native.native_int < 0 || (size_t)native.native_int >= g_state.avm1_movieclips.size()) {
            *result = avm1_undefined();
            return true;
        }
        AVM1MovieClip &clip = g_state.avm1_movieclips[(size_t)native.native_int];
        if (method == "setRGB" && !args.empty()) {
            uint32_t rgb = (uint32_t)(int64_t)avm1_to_number(args[0]) & 0xFFFFFFu;
            clip.placement_cxform.mr = 0;
            clip.placement_cxform.mg = 0;
            clip.placement_cxform.mb = 0;
            clip.placement_cxform.ar = (int16_t)((rgb >> 16) & 0xFFu);
            clip.placement_cxform.ag = (int16_t)((rgb >> 8) & 0xFFu);
            clip.placement_cxform.ab = (int16_t)(rgb & 0xFFu);
            clip.cxform_override = true;
        } else if (method == "getRGB") {
            uint32_t rgb = (((uint32_t)clip.placement_cxform.ar & 0xFFu) << 16) |
                           (((uint32_t)clip.placement_cxform.ag & 0xFFu) << 8) |
                           ((uint32_t)clip.placement_cxform.ab & 0xFFu);
            *result = avm1_number((double)rgb);
        } else if (method == "setTransform" && !args.empty() && args[0].type == AVM1ValueType::Object) {
            auto read_opt = [&](const char *k, double def) {
                AVM1Value v;
                if (avm1_get_member(args[0], k, &v) && v.type != AVM1ValueType::Undefined) {
                    double n = avm1_to_number(v);
                    if (isfinite(n)) return n;
                }
                return def;
            };
            auto clamp16 = [](double v) -> int16_t {
                return (int16_t)std::max(-32768.0, std::min(32767.0, round(v)));
            };
            const F3DColorTransform &c = clip.placement_cxform;
            clip.placement_cxform.mr = clamp16(read_opt("ra", c.mr * 100.0 / 256.0) * 256.0 / 100.0);
            clip.placement_cxform.mg = clamp16(read_opt("ga", c.mg * 100.0 / 256.0) * 256.0 / 100.0);
            clip.placement_cxform.mb = clamp16(read_opt("ba", c.mb * 100.0 / 256.0) * 256.0 / 100.0);
            clip.placement_cxform.ma = clamp16(read_opt("aa", c.ma * 100.0 / 256.0) * 256.0 / 100.0);
            clip.placement_cxform.ar = clamp16(read_opt("rb", c.ar));
            clip.placement_cxform.ag = clamp16(read_opt("gb", c.ag));
            clip.placement_cxform.ab = clamp16(read_opt("bb", c.ab));
            clip.placement_cxform.aa = clamp16(read_opt("ab", c.aa));
            clip.cxform_override = true;
        } else if (method == "getTransform") {
            if (!avm1_create_object(false, result)) return false;
            const F3DColorTransform &c = clip.placement_cxform;
            avm1_set_member(*result, "ra", avm1_number(c.mr * 100.0 / 256.0));
            avm1_set_member(*result, "ga", avm1_number(c.mg * 100.0 / 256.0));
            avm1_set_member(*result, "ba", avm1_number(c.mb * 100.0 / 256.0));
            avm1_set_member(*result, "aa", avm1_number(c.ma * 100.0 / 256.0));
            avm1_set_member(*result, "rb", avm1_number(c.ar));
            avm1_set_member(*result, "gb", avm1_number(c.ag));
            avm1_set_member(*result, "bb", avm1_number(c.ab));
            avm1_set_member(*result, "ab", avm1_number(c.aa));
        } else *handled = false;
    } else if (kind == "ColorTransform") {
        auto num_prop = [&](const AVM1Value &obj, const char *k, double def) {
            AVM1Value v;
            if (avm1_get_member(obj, k, &v) && v.type != AVM1ValueType::Undefined) {
                double n = avm1_to_number(v);
                if (isfinite(n)) return n;
            }
            return def;
        };
        if (method == "concat" && !args.empty() && args[0].type == AVM1ValueType::Object) {
            const char *mkeys[4] = {"redMultiplier", "greenMultiplier", "blueMultiplier", "alphaMultiplier"};
            const char *okeys[4] = {"redOffset", "greenOffset", "blueOffset", "alphaOffset"};
            for (int i = 0; i < 4; ++i) {
                double m1 = num_prop(object, mkeys[i], 1.0);
                double o1 = num_prop(object, okeys[i], 0.0);
                double m2 = num_prop(args[0], mkeys[i], 1.0);
                double o2 = num_prop(args[0], okeys[i], 0.0);
                avm1_set_member(object, okeys[i], avm1_number(o1 + m1 * o2));
                avm1_set_member(object, mkeys[i], avm1_number(m1 * m2));
            }
        } else if (method == "toString") {
            char buf[256];
            snprintf(buf, sizeof(buf),
                "(redMultiplier=%g, greenMultiplier=%g, blueMultiplier=%g, alphaMultiplier=%g, redOffset=%g, greenOffset=%g, blueOffset=%g, alphaOffset=%g)",
                num_prop(object, "redMultiplier", 1.0), num_prop(object, "greenMultiplier", 1.0),
                num_prop(object, "blueMultiplier", 1.0), num_prop(object, "alphaMultiplier", 1.0),
                num_prop(object, "redOffset", 0.0), num_prop(object, "greenOffset", 0.0),
                num_prop(object, "blueOffset", 0.0), num_prop(object, "alphaOffset", 0.0));
            *result = avm1_string(buf);
        } else *handled = false;
    } else if (kind == "Point") {
        auto get_xy = [&](const AVM1Value &obj, double *x, double *y) {
            AVM1Value xv, yv;
            avm1_get_member(obj, "x", &xv);
            avm1_get_member(obj, "y", &yv);
            *x = avm1_to_number(xv);
            *y = avm1_to_number(yv);
            if (!isfinite(*x)) *x = 0.0;
            if (!isfinite(*y)) *y = 0.0;
        };
        auto make_pt = [&](double px, double py) -> AVM1Value {
            AVM1Value pt;
            if (!avm1_make_native_object("Point", &pt)) return avm1_undefined();
            avm1_set_member(pt, "x", avm1_number(px));
            avm1_set_member(pt, "y", avm1_number(py));
            return pt;
        };
        double x = 0.0, y = 0.0;
        get_xy(object, &x, &y);
        if (method == "clone") {
            *result = make_pt(x, y);
        } else if (method == "offset") {
            double dx = args.size() > 0 ? avm1_to_number(args[0]) : 0.0;
            double dy = args.size() > 1 ? avm1_to_number(args[1]) : 0.0;
            avm1_set_member(object, "x", avm1_number(x + dx));
            avm1_set_member(object, "y", avm1_number(y + dy));
        } else if (method == "equals" && !args.empty()) {
            double ox = 0.0, oy = 0.0;
            get_xy(args[0], &ox, &oy);
            *result = avm1_boolean(args[0].type == AVM1ValueType::Object && x == ox && y == oy);
        } else if (method == "add" && !args.empty()) {
            double ox = 0.0, oy = 0.0;
            get_xy(args[0], &ox, &oy);
            *result = make_pt(x + ox, y + oy);
        } else if (method == "subtract" && !args.empty()) {
            double ox = 0.0, oy = 0.0;
            get_xy(args[0], &ox, &oy);
            *result = make_pt(x - ox, y - oy);
        } else if (method == "normalize") {
            double thickness = args.empty() ? 1.0 : avm1_to_number(args[0]);
            double len = hypot(x, y);
            if (len > 0.0) {
                avm1_set_member(object, "x", avm1_number(x * thickness / len));
                avm1_set_member(object, "y", avm1_number(y * thickness / len));
            }
        } else if (method == "toString") {
            char buf[128];
            snprintf(buf, sizeof(buf), "(x=%g, y=%g)", x, y);
            *result = avm1_string(buf);
        } else *handled = false;
    } else if (kind == "Rectangle") {
        auto get_rect = [&](const AVM1Value &obj, double *rx, double *ry, double *rw, double *rh) {
            AVM1Value v;
            avm1_get_member(obj, "x", &v); *rx = avm1_to_number(v);
            avm1_get_member(obj, "y", &v); *ry = avm1_to_number(v);
            avm1_get_member(obj, "width", &v); *rw = avm1_to_number(v);
            avm1_get_member(obj, "height", &v); *rh = avm1_to_number(v);
        };
        auto set_rect = [&](const AVM1Value &obj, double rx, double ry, double rw, double rh) {
            avm1_set_member(obj, "x", avm1_number(rx));
            avm1_set_member(obj, "y", avm1_number(ry));
            avm1_set_member(obj, "width", avm1_number(rw));
            avm1_set_member(obj, "height", avm1_number(rh));
        };
        auto make_rect = [&](double rx, double ry, double rw, double rh) -> AVM1Value {
            AVM1Value r;
            if (!avm1_make_native_object("Rectangle", &r)) return avm1_undefined();
            set_rect(r, rx, ry, rw, rh);
            return r;
        };
        double x = 0, y = 0, w = 0, h = 0;
        get_rect(object, &x, &y, &w, &h);
        if (method == "clone") {
            *result = make_rect(x, y, w, h);
        } else if (method == "isEmpty") {
            *result = avm1_boolean(w <= 0.0 || h <= 0.0);
        } else if (method == "setEmpty") {
            set_rect(object, 0, 0, 0, 0);
        } else if (method == "contains" && args.size() >= 2) {
            double px = avm1_to_number(args[0]), py = avm1_to_number(args[1]);
            *result = avm1_boolean(px >= x && px < x + w && py >= y && py < y + h);
        } else if (method == "containsPoint" && !args.empty()) {
            AVM1Value xv, yv;
            avm1_get_member(args[0], "x", &xv);
            avm1_get_member(args[0], "y", &yv);
            double px = avm1_to_number(xv), py = avm1_to_number(yv);
            *result = avm1_boolean(px >= x && px < x + w && py >= y && py < y + h);
        } else if (method == "containsRect" && !args.empty()) {
            double ox = 0, oy = 0, ow = 0, oh = 0;
            get_rect(args[0], &ox, &oy, &ow, &oh);
            *result = avm1_boolean(ox >= x && oy >= y && ox + ow <= x + w && oy + oh <= y + h);
        } else if (method == "intersects" && !args.empty()) {
            double ox = 0, oy = 0, ow = 0, oh = 0;
            get_rect(args[0], &ox, &oy, &ow, &oh);
            *result = avm1_boolean(w > 0 && h > 0 && ow > 0 && oh > 0 &&
                x < ox + ow && x + w > ox && y < oy + oh && y + h > oy);
        } else if (method == "intersection" && !args.empty()) {
            double ox = 0, oy = 0, ow = 0, oh = 0;
            get_rect(args[0], &ox, &oy, &ow, &oh);
            double ix = std::max(x, ox), iy = std::max(y, oy);
            double ir = std::min(x + w, ox + ow), ib = std::min(y + h, oy + oh);
            *result = (ir > ix && ib > iy) ? make_rect(ix, iy, ir - ix, ib - iy) : make_rect(0, 0, 0, 0);
        } else if (method == "union" && !args.empty()) {
            double ox = 0, oy = 0, ow = 0, oh = 0;
            get_rect(args[0], &ox, &oy, &ow, &oh);
            if (w <= 0 || h <= 0) *result = make_rect(ox, oy, ow, oh);
            else if (ow <= 0 || oh <= 0) *result = make_rect(x, y, w, h);
            else {
                double ux = std::min(x, ox), uy = std::min(y, oy);
                double ur = std::max(x + w, ox + ow), ub = std::max(y + h, oy + oh);
                *result = make_rect(ux, uy, ur - ux, ub - uy);
            }
        } else if (method == "inflate" && args.size() >= 2) {
            double dx = avm1_to_number(args[0]), dy = avm1_to_number(args[1]);
            set_rect(object, x - dx, y - dy, w + 2.0 * dx, h + 2.0 * dy);
        } else if (method == "inflatePoint" && !args.empty()) {
            AVM1Value xv, yv;
            avm1_get_member(args[0], "x", &xv);
            avm1_get_member(args[0], "y", &yv);
            double dx = avm1_to_number(xv), dy = avm1_to_number(yv);
            set_rect(object, x - dx, y - dy, w + 2.0 * dx, h + 2.0 * dy);
        } else if (method == "offset" && args.size() >= 2) {
            set_rect(object, x + avm1_to_number(args[0]), y + avm1_to_number(args[1]), w, h);
        } else if (method == "offsetPoint" && !args.empty()) {
            AVM1Value xv, yv;
            avm1_get_member(args[0], "x", &xv);
            avm1_get_member(args[0], "y", &yv);
            set_rect(object, x + avm1_to_number(xv), y + avm1_to_number(yv), w, h);
        } else if (method == "equals" && !args.empty()) {
            double ox = 0, oy = 0, ow = 0, oh = 0;
            get_rect(args[0], &ox, &oy, &ow, &oh);
            *result = avm1_boolean(args[0].type == AVM1ValueType::Object &&
                x == ox && y == oy && w == ow && h == oh);
        } else if (method == "toString") {
            char buf[160];
            snprintf(buf, sizeof(buf), "(x=%g, y=%g, w=%g, h=%g)", x, y, w, h);
            *result = avm1_string(buf);
        } else *handled = false;
    } else if (kind == "Matrix") {
        auto get_mat = [&](const AVM1Value &obj, double m[6]) {
            const char *keys[6] = {"a", "b", "c", "d", "tx", "ty"};
            const double defs[6] = {1, 0, 0, 1, 0, 0};
            for (int i = 0; i < 6; ++i) {
                AVM1Value v;
                if (avm1_get_member(obj, keys[i], &v) && v.type != AVM1ValueType::Undefined) {
                    m[i] = avm1_to_number(v);
                } else {
                    m[i] = defs[i];
                }
            }
        };
        auto set_mat = [&](const AVM1Value &obj, const double m[6]) {
            const char *keys[6] = {"a", "b", "c", "d", "tx", "ty"};
            for (int i = 0; i < 6; ++i) avm1_set_member(obj, keys[i], avm1_number(m[i]));
        };
        double m[6];
        get_mat(object, m);
        if (method == "identity") {
            const double id[6] = {1, 0, 0, 1, 0, 0};
            set_mat(object, id);
        } else if (method == "clone") {
            AVM1Value cloned;
            if (!avm1_make_native_object("Matrix", &cloned)) return false;
            set_mat(cloned, m);
            *result = cloned;
        } else if (method == "concat" && !args.empty()) {
            double o[6];
            get_mat(args[0], o);
            const double res[6] = {
                m[0] * o[0] + m[1] * o[2],
                m[0] * o[1] + m[1] * o[3],
                m[2] * o[0] + m[3] * o[2],
                m[2] * o[1] + m[3] * o[3],
                m[4] * o[0] + m[5] * o[2] + o[4],
                m[4] * o[1] + m[5] * o[3] + o[5],
            };
            set_mat(object, res);
        } else if (method == "invert") {
            double det = m[0] * m[3] - m[1] * m[2];
            if (fabs(det) < 1e-12) {
                const double id[6] = {1, 0, 0, 1, 0, 0};
                set_mat(object, id);
            } else {
                const double inv[6] = {
                    m[3] / det, -m[1] / det,
                    -m[2] / det, m[0] / det,
                    (m[2] * m[5] - m[3] * m[4]) / det,
                    (m[1] * m[4] - m[0] * m[5]) / det,
                };
                set_mat(object, inv);
            }
        } else if (method == "translate" && args.size() >= 2) {
            m[4] += avm1_to_number(args[0]);
            m[5] += avm1_to_number(args[1]);
            set_mat(object, m);
        } else if (method == "scale" && args.size() >= 2) {
            double sx = avm1_to_number(args[0]), sy = avm1_to_number(args[1]);
            m[0] *= sx; m[1] *= sy;
            m[2] *= sx; m[3] *= sy;
            m[4] *= sx; m[5] *= sy;
            set_mat(object, m);
        } else if (method == "rotate" && !args.empty()) {
            double ang = avm1_to_number(args[0]);
            double cs = cos(ang), sn = sin(ang);
            const double res[6] = {
                m[0] * cs - m[1] * sn, m[0] * sn + m[1] * cs,
                m[2] * cs - m[3] * sn, m[2] * sn + m[3] * cs,
                m[4] * cs - m[5] * sn, m[4] * sn + m[5] * cs,
            };
            set_mat(object, res);
        } else if (method == "createBox" && args.size() >= 2) {
            double sx = avm1_to_number(args[0]);
            double sy = avm1_to_number(args[1]);
            double rot = args.size() > 2 ? avm1_to_number(args[2]) : 0.0;
            double tx = args.size() > 3 ? avm1_to_number(args[3]) : 0.0;
            double ty = args.size() > 4 ? avm1_to_number(args[4]) : 0.0;
            double cs = cos(rot), sn = sin(rot);
            const double box[6] = {sx * cs, sx * sn, -sy * sn, sy * cs, tx, ty};
            set_mat(object, box);
        } else if (method == "createGradientBox" && args.size() >= 2) {
            double w = avm1_to_number(args[0]);
            double h = avm1_to_number(args[1]);
            double rot = args.size() > 2 ? avm1_to_number(args[2]) : 0.0;
            double tx = args.size() > 3 ? avm1_to_number(args[3]) : 0.0;
            double ty = args.size() > 4 ? avm1_to_number(args[4]) : 0.0;
            double cs = cos(rot), sn = sin(rot);
            double sx = w / 1638.4, sy = h / 1638.4;
            const double box[6] = {sx * cs, sx * sn, -sy * sn, sy * cs, tx + w * 0.5, ty + h * 0.5};
            set_mat(object, box);
        } else if ((method == "transformPoint" || method == "deltaTransformPoint") && !args.empty()) {
            AVM1Value xv, yv;
            avm1_get_member(args[0], "x", &xv);
            avm1_get_member(args[0], "y", &yv);
            double px = avm1_to_number(xv), py = avm1_to_number(yv);
            double ox = m[0] * px + m[2] * py + (method == "transformPoint" ? m[4] : 0.0);
            double oy = m[1] * px + m[3] * py + (method == "transformPoint" ? m[5] : 0.0);
            AVM1Value pt;
            if (!avm1_make_native_object("Point", &pt)) return false;
            avm1_set_member(pt, "x", avm1_number(ox));
            avm1_set_member(pt, "y", avm1_number(oy));
            *result = pt;
        } else if (method == "toString") {
            char buf[192];
            snprintf(buf, sizeof(buf), "(a=%g, b=%g, c=%g, d=%g, tx=%g, ty=%g)",
                     m[0], m[1], m[2], m[3], m[4], m[5]);
            *result = avm1_string(buf);
        } else *handled = false;
    } else if (kind == "Error") {
        if (method == "toString") {
            AVM1Value nm, msg;
            avm1_get_member(object, "name", &nm);
            avm1_get_member(object, "message", &msg);
            std::string ns, ms;
            avm1_to_string(nm, &ns);
            avm1_to_string(msg, &ms);
            *result = avm1_string(ms.empty() ? ns : (ns + ": " + ms));
        } else *handled = false;
    } else if (kind == "LoadVars") {
        if (method == "decode" && !args.empty()) {
            std::string q;
            if (!avm1_to_string(args[0], &q)) return false;
            avm1_loadvars_decode(object, q);
        } else if (method == "toString") {
            std::string out;
            for (const auto &kv : native.properties) {
                if (kv.first == "loaded" || kv.first == "contentType" ||
                    kv.second.type == AVM1ValueType::Function) continue;
                std::string vs;
                if (!avm1_to_string(kv.second, &vs)) return false;
                if (!out.empty()) out += "&";
                out += avm1_url_encode(kv.first) + "=" + avm1_url_encode(vs);
            }
            *result = avm1_string(out);
        } else if (method == "load" && !args.empty()) {
            std::string url, body;
            if (!avm1_to_string(args[0], &url)) return false;
            bool ok = avm1_read_local_text(url, &body);
            if (ok) {
                avm1_loadvars_decode(object, body);
                native.native_int = (int32_t)body.size();
            } else {
                avm1_note_gap("LoadVars.load(" + url + ")");
            }
            avm1_set_member(object, "loaded", avm1_boolean(ok));
            if (!ok) avm1_call_member(object, "onData", {avm1_undefined()});
            avm1_call_member(object, "onLoad", {avm1_boolean(ok)});
            *result = avm1_boolean(ok);
        } else if (method == "sendAndLoad" && args.size() >= 2) {
            std::string url, body;
            if (!avm1_to_string(args[0], &url)) return false;
            bool ok = avm1_read_local_text(url, &body);
            if (ok) avm1_loadvars_decode(args[1], body);
            else avm1_note_gap("LoadVars.sendAndLoad(" + url + ")");
            avm1_set_member(args[1], "loaded", avm1_boolean(ok));
            if (!ok) avm1_call_member(args[1], "onData", {avm1_undefined()});
            avm1_call_member(args[1], "onLoad", {avm1_boolean(ok)});
            *result = avm1_boolean(ok);
        } else if (method == "send" || method == "addRequestHeader") {
            *result = avm1_boolean(true);
        } else if (method == "getBytesLoaded" || method == "getBytesTotal") {
            *result = avm1_number(native.native_int > 0 ? (double)native.native_int : 0.0);
        } else *handled = false;
    } else if (kind == "XML" || kind == "XMLNode") {
        int32_t node_id = native.native_int;
        if (node_id < 0 || (size_t)node_id >= g_state.xml_nodes.size()) {
            *handled = false;
            return true;
        }
        if (method == "parseXML" && !args.empty()) {
            std::string src;
            if (!avm1_to_string(args[0], &src)) return false;
            bool iw = g_state.xml_nodes[(size_t)node_id].ignore_white;
            avm1_xml_parse_into(node_id, src, iw);
        } else if (method == "createElement" && !args.empty()) {
            std::string nm;
            if (!avm1_to_string(args[0], &nm)) return false;
            int32_t nid = avm1_xml_alloc_node(1, nm, "");
            *result = avm1_xml_wrap_node(nid);
        } else if (method == "createTextNode" && !args.empty()) {
            std::string val;
            if (!avm1_to_string(args[0], &val)) return false;
            int32_t nid = avm1_xml_alloc_node(3, "", val);
            *result = avm1_xml_wrap_node(nid);
        } else if (method == "appendChild" && !args.empty() && args[0].type == AVM1ValueType::Object) {
            int32_t cid = g_state.avm1_objects[args[0].object_id].native_int;
            if (cid >= 0 && (size_t)cid < g_state.xml_nodes.size() && cid != node_id) {
                avm1_xml_detach_from_parent(cid);
                g_state.xml_nodes[(size_t)cid].parent_id = node_id;
                g_state.xml_nodes[(size_t)node_id].children.push_back(cid);
            }
        } else if (method == "insertBefore" && args.size() >= 2 && args[0].type == AVM1ValueType::Object) {
            int32_t cid = g_state.avm1_objects[args[0].object_id].native_int;
            int32_t bid = args[1].type == AVM1ValueType::Object
                ? g_state.avm1_objects[args[1].object_id].native_int : -1;
            if (cid >= 0 && (size_t)cid < g_state.xml_nodes.size() && cid != node_id) {
                avm1_xml_detach_from_parent(cid);
                g_state.xml_nodes[(size_t)cid].parent_id = node_id;
                auto &ch = g_state.xml_nodes[(size_t)node_id].children;
                auto it = std::find(ch.begin(), ch.end(), bid);
                ch.insert(it, cid);
            }
        } else if (method == "removeNode") {
            avm1_xml_detach_from_parent(node_id);
        } else if (method == "cloneNode") {
            bool deep = !args.empty() && avm1_to_boolean(args[0]);
            int32_t cid = avm1_xml_clone_recursive(node_id, deep);
            *result = avm1_xml_wrap_node(cid);
        } else if (method == "hasChildNodes") {
            *result = avm1_boolean(!g_state.xml_nodes[(size_t)node_id].children.empty());
        } else if (method == "toString") {
            *result = avm1_string(avm1_xml_serialize(node_id));
        } else if (method == "load" && !args.empty()) {
            std::string url, body;
            if (!avm1_to_string(args[0], &url)) return false;
            bool ok = avm1_read_local_text(url, &body);
            if (ok) {
                bool iw = g_state.xml_nodes[(size_t)node_id].ignore_white;
                avm1_xml_parse_into(node_id, body, iw);
                g_state.xml_nodes[(size_t)node_id].loaded = true;
                native.native_number = (double)body.size();
            } else {
                g_state.xml_nodes[(size_t)node_id].loaded = false;
                avm1_note_gap("XML.load(" + url + ")");
            }
            avm1_call_member(object, "onLoad", {avm1_boolean(ok)});
            *result = avm1_boolean(ok);
        } else if (method == "sendAndLoad" && args.size() >= 2) {
            std::string url, body;
            if (!avm1_to_string(args[0], &url)) return false;
            bool ok = avm1_read_local_text(url, &body);
            if (ok && args[1].type == AVM1ValueType::Object) {
                int32_t tid = g_state.avm1_objects[args[1].object_id].native_int;
                if (tid >= 0 && (size_t)tid < g_state.xml_nodes.size()) {
                    avm1_xml_parse_into(tid, body, g_state.xml_nodes[(size_t)tid].ignore_white);
                    g_state.xml_nodes[(size_t)tid].loaded = true;
                }
            } else if (!ok) {
                avm1_note_gap("XML.sendAndLoad(" + url + ")");
            }
            avm1_call_member(args[1], "onLoad", {avm1_boolean(ok)});
            *result = avm1_boolean(ok);
        } else if (method == "getBytesLoaded" || method == "getBytesTotal") {
            *result = avm1_number(native.native_number);
        } else *handled = false;
    } else if (kind == "BitmapData") {
        if (native.native_int < 0 || (size_t)native.native_int >= g_state.bitmap_datas.size()) {
            *handled = false;
            return true;
        }
        AVM1BitmapData &bmp = g_state.bitmap_datas[(size_t)native.native_int];
        auto read_rect = [&](const AVM1Value &rv, int32_t *rx, int32_t *ry, int32_t *rw, int32_t *rh) {
            AVM1Value v;
            avm1_get_member(rv, "x", &v); *rx = (int32_t)avm1_to_number(v);
            avm1_get_member(rv, "y", &v); *ry = (int32_t)avm1_to_number(v);
            avm1_get_member(rv, "width", &v); *rw = (int32_t)avm1_to_number(v);
            avm1_get_member(rv, "height", &v); *rh = (int32_t)avm1_to_number(v);
        };
        if (method == "dispose") {
            bmp.disposed = true;
            bmp.width = 0;
            bmp.height = 0;
            std::vector<uint32_t>().swap(bmp.pixels);
        } else if (bmp.disposed) {
            *result = avm1_number(0);
        } else if ((method == "getPixel" || method == "getPixel32") && args.size() >= 2) {
            int32_t px = (int32_t)avm1_to_number(args[0]);
            int32_t py = (int32_t)avm1_to_number(args[1]);
            if (px >= 0 && px < bmp.width && py >= 0 && py < bmp.height) {
                uint32_t c = bmp.pixels[(size_t)py * (size_t)bmp.width + (size_t)px];
                *result = avm1_number((double)(method == "getPixel" ? (c & 0xFFFFFFu) : c));
            } else {
                *result = avm1_number(0);
            }
        } else if ((method == "setPixel" || method == "setPixel32") && args.size() >= 3) {
            int32_t px = (int32_t)avm1_to_number(args[0]);
            int32_t py = (int32_t)avm1_to_number(args[1]);
            uint32_t c = (uint32_t)(int64_t)avm1_to_number(args[2]);
            if (px >= 0 && px < bmp.width && py >= 0 && py < bmp.height) {
                size_t idx = (size_t)py * (size_t)bmp.width + (size_t)px;
                if (method == "setPixel") {
                    uint32_t a = bmp.transparent ? (bmp.pixels[idx] & 0xFF000000u) : 0xFF000000u;
                    bmp.pixels[idx] = a | (c & 0xFFFFFFu);
                } else {
                    bmp.pixels[idx] = bmp.transparent ? c : (0xFF000000u | (c & 0xFFFFFFu));
                }
            }
        } else if (method == "fillRect" && args.size() >= 2) {
            int32_t rx = 0, ry = 0, rw = 0, rh = 0;
            read_rect(args[0], &rx, &ry, &rw, &rh);
            uint32_t c = (uint32_t)(int64_t)avm1_to_number(args[1]);
            if (!bmp.transparent) c = 0xFF000000u | (c & 0xFFFFFFu);
            int32_t x0 = std::max<int32_t>(0, rx), y0 = std::max<int32_t>(0, ry);
            int32_t x1 = std::min(bmp.width, rx + rw), y1 = std::min(bmp.height, ry + rh);
            for (int32_t y = y0; y < y1; ++y) {
                for (int32_t x = x0; x < x1; ++x) {
                    bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] = c;
                }
            }
        } else if (method == "copyPixels" && args.size() >= 3 && args[0].type == AVM1ValueType::Object) {
            int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            if (sid >= 0 && (size_t)sid < g_state.bitmap_datas.size() &&
                !g_state.bitmap_datas[(size_t)sid].disposed) {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                for (int32_t iy = 0; iy < sh; ++iy) {
                    int32_t py = sy + iy, ty = dy + iy;
                    if (py < 0 || py >= src.height || ty < 0 || ty >= bmp.height) continue;
                    for (int32_t ix = 0; ix < sw; ++ix) {
                        int32_t px = sx + ix, tx = dx + ix;
                        if (px < 0 || px >= src.width || tx < 0 || tx >= bmp.width) continue;
                        uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                        if (!bmp.transparent) sc = 0xFF000000u | (sc & 0xFFFFFFu);
                        bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] = sc;
                    }
                }
            }
        } else if (method == "clone") {
            if (g_state.bitmap_datas.size() < 256) {
                AVM1BitmapData copy = bmp;
                g_state.bitmap_datas.push_back(std::move(copy));
                if (!avm1_make_native_object("BitmapData", result)) return false;
                g_state.avm1_objects[result->object_id].native_int = (int32_t)g_state.bitmap_datas.size() - 1;
            }
        } else if (method == "scroll" && args.size() >= 2) {
            int32_t sx = (int32_t)avm1_to_number(args[0]);
            int32_t sy = (int32_t)avm1_to_number(args[1]);
            std::vector<uint32_t> copy = bmp.pixels;
            for (int32_t y = 0; y < bmp.height; ++y) {
                int32_t oy = y - sy;
                for (int32_t x = 0; x < bmp.width; ++x) {
                    int32_t ox = x - sx;
                    if (ox >= 0 && ox < bmp.width && oy >= 0 && oy < bmp.height) {
                        bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] =
                            copy[(size_t)oy * (size_t)bmp.width + (size_t)ox];
                    }
                }
            }
        } else if (method == "colorTransform" && args.size() >= 2) {
            int32_t rx = 0, ry = 0, rw = 0, rh = 0;
            read_rect(args[0], &rx, &ry, &rw, &rh);
            auto rd = [&](const char *k, double def) {
                AVM1Value v;
                return (avm1_get_member(args[1], k, &v) && v.type != AVM1ValueType::Undefined)
                    ? avm1_to_number(v) : def;
            };
            double rm = rd("redMultiplier", 1.0), gm = rd("greenMultiplier", 1.0),
                   bm = rd("blueMultiplier", 1.0), am = rd("alphaMultiplier", 1.0);
            double ro = rd("redOffset", 0.0), go = rd("greenOffset", 0.0),
                   bo = rd("blueOffset", 0.0), ao = rd("alphaOffset", 0.0);
            auto cl = [](double v) -> uint32_t {
                return (uint32_t)std::max(0, std::min(255, (int)round(v)));
            };
            int32_t x0 = std::max<int32_t>(0, rx), y0 = std::max<int32_t>(0, ry);
            int32_t x1 = std::min(bmp.width, rx + rw), y1 = std::min(bmp.height, ry + rh);
            for (int32_t y = y0; y < y1; ++y) {
                for (int32_t x = x0; x < x1; ++x) {
                    uint32_t &p = bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x];
                    uint32_t a = bmp.transparent ? cl(((p >> 24) & 0xFF) * am + ao) : 0xFFu;
                    uint32_t r = cl(((p >> 16) & 0xFF) * rm + ro);
                    uint32_t g = cl(((p >> 8) & 0xFF) * gm + go);
                    uint32_t b = cl((p & 0xFF) * bm + bo);
                    p = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
        } else if (method == "getColorBoundsRect" && args.size() >= 2) {
            uint32_t mask = (uint32_t)(int64_t)avm1_to_number(args[0]);
            uint32_t col = (uint32_t)(int64_t)avm1_to_number(args[1]);
            bool find_col = args.size() < 3 || avm1_to_boolean(args[2]);
            int32_t min_x = bmp.width, min_y = bmp.height, max_x = -1, max_y = -1;
            for (int32_t y = 0; y < bmp.height; ++y) {
                for (int32_t x = 0; x < bmp.width; ++x) {
                    bool match = (bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] & mask) == col;
                    if (match == find_col) {
                        min_x = std::min(min_x, x); min_y = std::min(min_y, y);
                        max_x = std::max(max_x, x); max_y = std::max(max_y, y);
                    }
                }
            }
            if (!avm1_make_native_object("Rectangle", result)) return false;
            if (max_x >= min_x) {
                avm1_set_member(*result, "x", avm1_number(min_x));
                avm1_set_member(*result, "y", avm1_number(min_y));
                avm1_set_member(*result, "width", avm1_number(max_x - min_x + 1));
                avm1_set_member(*result, "height", avm1_number(max_y - min_y + 1));
            } else {
                avm1_set_member(*result, "x", avm1_number(0));
                avm1_set_member(*result, "y", avm1_number(0));
                avm1_set_member(*result, "width", avm1_number(0));
                avm1_set_member(*result, "height", avm1_number(0));
            }
        } else if (method == "floodFill" && args.size() >= 3) {
            int32_t sx = (int32_t)avm1_to_number(args[0]);
            int32_t sy = (int32_t)avm1_to_number(args[1]);
            uint32_t col = (uint32_t)(int64_t)avm1_to_number(args[2]);
            if (!bmp.transparent) col = 0xFF000000u | (col & 0xFFFFFFu);
            if (sx >= 0 && sx < bmp.width && sy >= 0 && sy < bmp.height) {
                uint32_t target = bmp.pixels[(size_t)sy * (size_t)bmp.width + (size_t)sx];
                if (target != col) {
                    std::vector<std::pair<int32_t, int32_t>> q;
                    q.push_back({sx, sy});
                    bmp.pixels[(size_t)sy * (size_t)bmp.width + (size_t)sx] = col;
                    for (size_t qi = 0; qi < q.size() && qi < 262144; ++qi) {
                        int32_t cx = q[qi].first, cy = q[qi].second;
                        const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                        for (int d = 0; d < 4; ++d) {
                            int32_t nx = cx + dx[d], ny = cy + dy[d];
                            if (nx >= 0 && nx < bmp.width && ny >= 0 && ny < bmp.height) {
                                uint32_t &p = bmp.pixels[(size_t)ny * (size_t)bmp.width + (size_t)nx];
                                if (p == target) { p = col; q.push_back({nx, ny}); }
                            }
                        }
                    }
                }
            }
        } else if (method == "noise" && !args.empty()) {
            uint32_t seed = (uint32_t)(int64_t)avm1_to_number(args[0]);
            if (seed == 0) seed = 1;
            int low = args.size() > 1 ? std::max(0, std::min(255, (int)avm1_to_number(args[1]))) : 0;
            int high = args.size() > 2 ? std::max(low, std::min(255, (int)avm1_to_number(args[2]))) : 255;
            int opts = args.size() > 3 ? (int)avm1_to_number(args[3]) : 7;
            bool gray = args.size() > 4 && avm1_to_boolean(args[4]);
            int span = high - low + 1;
            auto rng = [&]() -> uint32_t {
                seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                return (uint32_t)(low + (seed % (uint32_t)span));
            };
            for (uint32_t &p : bmp.pixels) {
                uint32_t r = (opts & 1) ? rng() : 0;
                uint32_t g = gray ? r : ((opts & 2) ? rng() : 0);
                uint32_t b = gray ? r : ((opts & 4) ? rng() : 0);
                uint32_t a = (bmp.transparent && (opts & 8)) ? rng() : 255;
                p = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (method == "hitTest" && args.size() >= 3) {
            AVM1Value p1x, p1y;
            avm1_get_member(args[0], "x", &p1x); avm1_get_member(args[0], "y", &p1y);
            int32_t x1 = (int32_t)avm1_to_number(p1x), y1 = (int32_t)avm1_to_number(p1y);
            uint32_t t1 = (uint32_t)std::max(0, std::min(255, (int)avm1_to_number(args[1])));
            bool hit = false;
            if (args[2].type == AVM1ValueType::Object) {
                const AVM1Object &so = g_state.avm1_objects[args[2].object_id];
                if (so.native_class == "Point") {
                    AVM1Value sx, sy;
                    avm1_get_member(args[2], "x", &sx); avm1_get_member(args[2], "y", &sy);
                    int32_t lx = (int32_t)avm1_to_number(sx) - x1;
                    int32_t ly = (int32_t)avm1_to_number(sy) - y1;
                    if (lx >= 0 && lx < bmp.width && ly >= 0 && ly < bmp.height) {
                        hit = ((bmp.pixels[(size_t)ly * (size_t)bmp.width + (size_t)lx] >> 24) & 0xFFu) >= t1;
                    }
                } else if (so.native_class == "Rectangle") {
                    int32_t rx = 0, ry = 0, rw = 0, rh = 0;
                    read_rect(args[2], &rx, &ry, &rw, &rh);
                    int32_t ax0 = std::max<int32_t>(0, rx - x1), ay0 = std::max<int32_t>(0, ry - y1);
                    int32_t ax1 = std::min(bmp.width, rx + rw - x1), ay1 = std::min(bmp.height, ry + rh - y1);
                    for (int32_t y = ay0; y < ay1 && !hit; ++y)
                        for (int32_t x = ax0; x < ax1 && !hit; ++x)
                            if (((bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] >> 24) & 0xFFu) >= t1) hit = true;
                } else if (so.native_class == "BitmapData" && so.native_int >= 0 &&
                           (size_t)so.native_int < g_state.bitmap_datas.size()) {
                    const AVM1BitmapData &b2 = g_state.bitmap_datas[(size_t)so.native_int];
                    int32_t x2 = 0, y2 = 0;
                    if (args.size() > 3 && args[3].type == AVM1ValueType::Object) {
                        AVM1Value p2x, p2y;
                        avm1_get_member(args[3], "x", &p2x); avm1_get_member(args[3], "y", &p2y);
                        x2 = (int32_t)avm1_to_number(p2x); y2 = (int32_t)avm1_to_number(p2y);
                    }
                    uint32_t t2 = args.size() > 4 ? (uint32_t)std::max(0, std::min(255, (int)avm1_to_number(args[4]))) : 1;
                    for (int32_t y = 0; y < bmp.height && !hit; ++y) {
                        int32_t by = y1 + y - y2;
                        if (by < 0 || by >= b2.height) continue;
                        for (int32_t x = 0; x < bmp.width && !hit; ++x) {
                            int32_t bx = x1 + x - x2;
                            if (bx < 0 || bx >= b2.width) continue;
                            uint32_t a1 = (bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] >> 24) & 0xFFu;
                            uint32_t a2 = (b2.pixels[(size_t)by * (size_t)b2.width + (size_t)bx] >> 24) & 0xFFu;
                            if (a1 >= t1 && a2 >= t2) hit = true;
                        }
                    }
                }
            }
            *result = avm1_boolean(hit);
        } else if (method == "draw" && !args.empty()) {
            if (args[0].type == AVM1ValueType::Object) {
                const AVM1Object &so = g_state.avm1_objects[args[0].object_id];
                if (so.native_class == "BitmapData" && so.native_int >= 0 &&
                    (size_t)so.native_int < g_state.bitmap_datas.size()) {
                    const AVM1BitmapData src = g_state.bitmap_datas[(size_t)so.native_int];
                    int32_t mw = std::min(bmp.width, src.width), mh = std::min(bmp.height, src.height);
                    for (int32_t y = 0; y < mh; ++y)
                        for (int32_t x = 0; x < mw; ++x)
                            bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] =
                                src.pixels[(size_t)y * (size_t)src.width + (size_t)x];
                }
            }
        } else if (method == "floodFill" && args.size() >= 3) {
            const int32_t sx = (int32_t)avm1_to_number(args[0]);
            const int32_t sy = (int32_t)avm1_to_number(args[1]);
            uint32_t fill_col = (uint32_t)(int64_t)avm1_to_number(args[2]);
            if (!bmp.transparent) fill_col = 0xFF000000u | (fill_col & 0xFFFFFFu);
            if (sx >= 0 && sx < bmp.width && sy >= 0 && sy < bmp.height &&
                bmp.width > 0 && bmp.height > 0 &&
                (int64_t)bmp.width * bmp.height <= 1048576) {
                const uint32_t target_col = bmp.pixels[(size_t)sy * (size_t)bmp.width + (size_t)sx];
                if (target_col != fill_col) {
                    std::vector<std::pair<int32_t, int32_t>> stack;
                    stack.reserve(256);
                    stack.emplace_back(sx, sy);
                    while (!stack.empty()) {
                        const auto pt = stack.back();
                        stack.pop_back();
                        const int32_t px = pt.first, py = pt.second;
                        if (px < 0 || px >= bmp.width || py < 0 || py >= bmp.height) continue;
                        size_t idx = (size_t)py * (size_t)bmp.width + (size_t)px;
                        if (bmp.pixels[idx] != target_col) continue;
                        bmp.pixels[idx] = fill_col;
                        stack.emplace_back(px + 1, py);
                        stack.emplace_back(px - 1, py);
                        stack.emplace_back(px, py + 1);
                        stack.emplace_back(px, py - 1);
                    }
                }
            }
        } else if (method == "noise" && !args.empty()) {
            uint32_t rng = (uint32_t)(int64_t)avm1_to_number(args[0]);
            if (rng == 0) rng = 1u;
            int low = args.size() > 1 ? (int)avm1_to_number(args[1]) : 0;
            int high = args.size() > 2 ? (int)avm1_to_number(args[2]) : 255;
            low = std::max(0, std::min(255, low));
            high = std::max(low, std::min(255, high));
            const int span = high - low + 1;
            const int channels = args.size() > 3 ? (int)avm1_to_number(args[3]) : 7;
            const bool gray = args.size() > 4 && avm1_to_boolean(args[4]);
            auto next_byte = [&]() -> uint32_t {
                rng = rng * 1664525u + 1013904223u;
                return (uint32_t)(low + ((rng >> 16) % (uint32_t)span));
            };
            for (size_t i = 0; i < bmp.pixels.size(); ++i) {
                uint32_t r = 0, g = 0, b = 0, a = 255u;
                if (gray) {
                    const uint32_t v = next_byte();
                    r = (channels & 1) ? v : 0;
                    g = (channels & 2) ? v : 0;
                    b = (channels & 4) ? v : 0;
                } else {
                    r = (channels & 1) ? next_byte() : 0;
                    g = (channels & 2) ? next_byte() : 0;
                    b = (channels & 4) ? next_byte() : 0;
                }
                if (bmp.transparent && (channels & 8)) a = next_byte();
                bmp.pixels[i] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (method == "getColorBoundsRect" && args.size() >= 2) {
            const uint32_t mask = (uint32_t)(int64_t)avm1_to_number(args[0]);
            const uint32_t color = (uint32_t)(int64_t)avm1_to_number(args[1]);
            const bool find_color = args.size() < 3 || avm1_to_boolean(args[2]);
            int32_t min_x = bmp.width, min_y = bmp.height, max_x = -1, max_y = -1;
            for (int32_t y = 0; y < bmp.height; ++y) {
                for (int32_t x = 0; x < bmp.width; ++x) {
                    const uint32_t px = bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x];
                    const bool match = ((px & mask) == (color & mask));
                    if (match == find_color) {
                        min_x = std::min(min_x, x);
                        min_y = std::min(min_y, y);
                        max_x = std::max(max_x, x);
                        max_y = std::max(max_y, y);
                    }
                }
            }
            if (!avm1_make_native_object("Rectangle", result)) return false;
            if (max_x >= min_x && max_y >= min_y) {
                avm1_set_member(*result, "x", avm1_number(min_x));
                avm1_set_member(*result, "y", avm1_number(min_y));
                avm1_set_member(*result, "width", avm1_number(max_x - min_x + 1));
                avm1_set_member(*result, "height", avm1_number(max_y - min_y + 1));
            } else {
                avm1_set_member(*result, "x", avm1_number(0));
                avm1_set_member(*result, "y", avm1_number(0));
                avm1_set_member(*result, "width", avm1_number(0));
                avm1_set_member(*result, "height", avm1_number(0));
            }
        } else if (method == "compare" && !args.empty() && args[0].type == AVM1ValueType::Object) {
            const int32_t oid = g_state.avm1_objects[args[0].object_id].native_int;
            if (oid < 0 || (size_t)oid >= g_state.bitmap_datas.size() ||
                g_state.bitmap_datas[(size_t)oid].disposed) {
                *result = avm1_number(-1);
            } else {
                const AVM1BitmapData &other = g_state.bitmap_datas[(size_t)oid];
                if (bmp.width != other.width) *result = avm1_number(-3);
                else if (bmp.height != other.height) *result = avm1_number(-4);
                else if (bmp.pixels == other.pixels) *result = avm1_number(0);
                else {
                    AVM1BitmapData diff;
                    diff.width = bmp.width;
                    diff.height = bmp.height;
                    diff.transparent = true;
                    diff.pixels.resize(bmp.pixels.size(), 0);
                    for (size_t i = 0; i < bmp.pixels.size(); ++i) {
                        if (bmp.pixels[i] != other.pixels[i]) {
                            diff.pixels[i] = 0xFFFF0000u;
                        }
                    }
                    if (g_state.bitmap_datas.size() < 256) {
                        g_state.bitmap_datas.push_back(std::move(diff));
                        if (!avm1_make_native_object("BitmapData", result)) return false;
                        g_state.avm1_objects[result->object_id].native_int =
                            (int32_t)g_state.bitmap_datas.size() - 1;
                    } else {
                        *result = avm1_number(0);
                    }
                }
            }
        } else if (method == "threshold" && args.size() >= 5 && args[0].type == AVM1ValueType::Object) {
            const int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            if (sid < 0 || (size_t)sid >= g_state.bitmap_datas.size() ||
                g_state.bitmap_datas[(size_t)sid].disposed) {
                *result = avm1_number(0);
            } else {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                const int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                std::string op;
                if (!avm1_to_string(args[3], &op)) return false;
                const uint32_t thresh = (uint32_t)(int64_t)avm1_to_number(args[4]);
                const uint32_t color = args.size() > 5 ? (uint32_t)(int64_t)avm1_to_number(args[5]) : 0u;
                const uint32_t mask = args.size() > 6 ? (uint32_t)(int64_t)avm1_to_number(args[6]) : 0xFFFFFFFFu;
                const bool copy_src = args.size() > 7 && avm1_to_boolean(args[7]);
                const uint32_t t_masked = thresh & mask;
                uint32_t hits = 0;
                for (int32_t iy = 0; iy < sh; ++iy) {
                    const int32_t py = sy + iy, ty = dy + iy;
                    if (py < 0 || py >= src.height || ty < 0 || ty >= bmp.height) continue;
                    for (int32_t ix = 0; ix < sw; ++ix) {
                        const int32_t px = sx + ix, tx = dx + ix;
                        if (px < 0 || px >= src.width || tx < 0 || tx >= bmp.width) continue;
                        const uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                        const uint32_t val = sc & mask;
                        bool pass = false;
                        if (op == "<") pass = val < t_masked;
                        else if (op == "<=") pass = val <= t_masked;
                        else if (op == ">") pass = val > t_masked;
                        else if (op == ">=") pass = val >= t_masked;
                        else if (op == "==") pass = val == t_masked;
                        else if (op == "!=") pass = val != t_masked;
                        if (pass) {
                            bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] =
                                bmp.transparent ? color : (0xFF000000u | (color & 0xFFFFFFu));
                            ++hits;
                        } else if (copy_src) {
                            bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] =
                                bmp.transparent ? sc : (0xFF000000u | (sc & 0xFFFFFFu));
                        }
                    }
                }
                *result = avm1_number((double)hits);
            }
        } else if (method == "merge" && args.size() >= 7 && args[0].type == AVM1ValueType::Object) {
            const int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            if (sid >= 0 && (size_t)sid < g_state.bitmap_datas.size() &&
                !g_state.bitmap_datas[(size_t)sid].disposed) {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                const int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                const int32_t rm = std::max<int32_t>(0, std::min<int32_t>(256, (int32_t)avm1_to_number(args[3])));
                const int32_t gm = std::max<int32_t>(0, std::min<int32_t>(256, (int32_t)avm1_to_number(args[4])));
                const int32_t bm = std::max<int32_t>(0, std::min<int32_t>(256, (int32_t)avm1_to_number(args[5])));
                const int32_t am = std::max<int32_t>(0, std::min<int32_t>(256, (int32_t)avm1_to_number(args[6])));
                auto blend_ch = [](uint32_t s, uint32_t d, int32_t m) -> uint32_t {
                    return (uint32_t)std::min<int32_t>(255, ((int32_t)s * m + (int32_t)d * (256 - m)) / 256);
                };
                for (int32_t iy = 0; iy < sh; ++iy) {
                    const int32_t py = sy + iy, ty = dy + iy;
                    if (py < 0 || py >= src.height || ty < 0 || ty >= bmp.height) continue;
                    for (int32_t ix = 0; ix < sw; ++ix) {
                        const int32_t px = sx + ix, tx = dx + ix;
                        if (px < 0 || px >= src.width || tx < 0 || tx >= bmp.width) continue;
                        const uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                        const uint32_t dc = bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx];
                        const uint32_t a = bmp.transparent ? blend_ch((sc >> 24) & 0xFFu, (dc >> 24) & 0xFFu, am) : 255u;
                        const uint32_t r = blend_ch((sc >> 16) & 0xFFu, (dc >> 16) & 0xFFu, rm);
                        const uint32_t g = blend_ch((sc >> 8) & 0xFFu, (dc >> 8) & 0xFFu, gm);
                        const uint32_t b = blend_ch(sc & 0xFFu, dc & 0xFFu, bm);
                        bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] =
                            (a << 24) | (r << 16) | (g << 8) | b;
                    }
                }
            }
        } else if (method == "hitTest" && args.size() >= 3) {
            AVM1Value fxv, fyv;
            avm1_get_member(args[0], "x", &fxv);
            avm1_get_member(args[0], "y", &fyv);
            const int32_t fx = (int32_t)avm1_to_number(fxv), fy = (int32_t)avm1_to_number(fyv);
            const uint32_t alpha1 = (uint32_t)std::max(0, std::min(255, (int)avm1_to_number(args[1])));
            bool hit = false;
            if (args[2].type == AVM1ValueType::Object &&
                args[2].object_id < g_state.avm1_objects.size()) {
                const AVM1Object &so = g_state.avm1_objects[args[2].object_id];
                if (so.native_class == "BitmapData" && so.native_int >= 0 &&
                    (size_t)so.native_int < g_state.bitmap_datas.size()) {
                    const AVM1BitmapData &other = g_state.bitmap_datas[(size_t)so.native_int];
                    int32_t sx = 0, sy = 0;
                    if (args.size() > 3) {
                        AVM1Value sxv, syv;
                        avm1_get_member(args[3], "x", &sxv);
                        avm1_get_member(args[3], "y", &syv);
                        sx = (int32_t)avm1_to_number(sxv);
                        sy = (int32_t)avm1_to_number(syv);
                    }
                    const uint32_t alpha2 = args.size() > 4
                        ? (uint32_t)std::max(0, std::min(255, (int)avm1_to_number(args[4]))) : 1u;
                    const int32_t x0 = std::max(fx, sx), y0 = std::max(fy, sy);
                    const int32_t x1 = std::min(fx + bmp.width, sx + other.width);
                    const int32_t y1 = std::min(fy + bmp.height, sy + other.height);
                    for (int32_t y = y0; y < y1 && !hit; ++y) {
                        for (int32_t x = x0; x < x1; ++x) {
                            const uint32_t a1 = (bmp.pixels[(size_t)(y - fy) * (size_t)bmp.width + (size_t)(x - fx)] >> 24) & 0xFFu;
                            const uint32_t a2 = (other.pixels[(size_t)(y - sy) * (size_t)other.width + (size_t)(x - sx)] >> 24) & 0xFFu;
                            if (a1 >= alpha1 && a2 >= alpha2) { hit = true; break; }
                        }
                    }
                } else if (so.native_class == "Rectangle") {
                    int32_t rx = 0, ry = 0, rw = 0, rh = 0;
                    read_rect(args[2], &rx, &ry, &rw, &rh);
                    const int32_t x0 = std::max<int32_t>(0, rx - fx), y0 = std::max<int32_t>(0, ry - fy);
                    const int32_t x1 = std::min(bmp.width, rx + rw - fx), y1 = std::min(bmp.height, ry + rh - fy);
                    for (int32_t y = y0; y < y1 && !hit; ++y) {
                        for (int32_t x = x0; x < x1; ++x) {
                            const uint32_t a1 = (bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] >> 24) & 0xFFu;
                            if (a1 >= alpha1) { hit = true; break; }
                        }
                    }
                } else {
                    AVM1Value pxv, pyv;
                    avm1_get_member(args[2], "x", &pxv);
                    avm1_get_member(args[2], "y", &pyv);
                    const int32_t px = (int32_t)avm1_to_number(pxv) - fx;
                    const int32_t py = (int32_t)avm1_to_number(pyv) - fy;
                    if (px >= 0 && px < bmp.width && py >= 0 && py < bmp.height) {
                        const uint32_t a1 = (bmp.pixels[(size_t)py * (size_t)bmp.width + (size_t)px] >> 24) & 0xFFu;
                        hit = a1 >= alpha1;
                    }
                }
            }
            *result = avm1_boolean(hit);
        } else if (method == "paletteMap" && args.size() >= 3 && args[0].type == AVM1ValueType::Object) {
            const int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            if (sid >= 0 && (size_t)sid < g_state.bitmap_datas.size() &&
                !g_state.bitmap_datas[(size_t)sid].disposed) {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                const int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                auto read_lut = [&](size_t arg_idx, std::vector<uint32_t> *lut, uint32_t shift) {
                    lut->resize(256);
                    for (uint32_t i = 0; i < 256; ++i) (*lut)[i] = i << shift;
                    if (args.size() > arg_idx && args[arg_idx].type == AVM1ValueType::Object) {
                        for (uint32_t i = 0; i < 256; ++i) {
                            AVM1Value v;
                            char idx_buf[8];
                            snprintf(idx_buf, sizeof(idx_buf), "%u", (unsigned)i);
                            if (avm1_get_member(args[arg_idx], idx_buf, &v) &&
                                v.type != AVM1ValueType::Undefined) {
                                (*lut)[i] = (uint32_t)(int64_t)avm1_to_number(v);
                            }
                        }
                    }
                };
                std::vector<uint32_t> r_lut, g_lut, b_lut, a_lut;
                read_lut(3, &r_lut, 16);
                read_lut(4, &g_lut, 8);
                read_lut(5, &b_lut, 0);
                read_lut(6, &a_lut, 24);
                for (int32_t iy = 0; iy < sh; ++iy) {
                    const int32_t py = sy + iy, ty = dy + iy;
                    if (py < 0 || py >= src.height || ty < 0 || ty >= bmp.height) continue;
                    for (int32_t ix = 0; ix < sw; ++ix) {
                        const int32_t px = sx + ix, tx = dx + ix;
                        if (px < 0 || px >= src.width || tx < 0 || tx >= bmp.width) continue;
                        const uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                        uint32_t out = r_lut[(sc >> 16) & 0xFFu] + g_lut[(sc >> 8) & 0xFFu] +
                                       b_lut[sc & 0xFFu] + a_lut[(sc >> 24) & 0xFFu];
                        if (!bmp.transparent) out = 0xFF000000u | (out & 0xFFFFFFu);
                        bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] = out;
                    }
                }
            }
        } else if (method == "pixelDissolve" && args.size() >= 3 && args[0].type == AVM1ValueType::Object) {
            const int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            uint32_t seed = args.size() > 3 ? (uint32_t)(int64_t)avm1_to_number(args[3]) : 1u;
            if (seed == 0) seed = 1u;
            if (sid >= 0 && (size_t)sid < g_state.bitmap_datas.size() &&
                !g_state.bitmap_datas[(size_t)sid].disposed) {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                const int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                const int32_t num_px = args.size() > 4 ? std::max<int32_t>(0, (int32_t)avm1_to_number(args[4])) : 0;
                const uint32_t fill_col = args.size() > 5 ? (uint32_t)(int64_t)avm1_to_number(args[5]) : 0u;
                const bool same_bmp = (sid == native.native_int);
                if (sw > 0 && sh > 0) {
                    const int32_t total = sw * sh;
                    const int32_t count = std::min(total, num_px);
                    for (int32_t i = 0; i < count; ++i) {
                        seed = seed * 1664525u + 1013904223u;
                        const int32_t pos = (int32_t)((seed >> 8) % (uint32_t)total);
                        const int32_t ix = pos % sw, iy = pos / sw;
                        const int32_t px = sx + ix, py = sy + iy;
                        const int32_t tx = dx + ix, ty = dy + iy;
                        if (tx >= 0 && tx < bmp.width && ty >= 0 && ty < bmp.height) {
                            uint32_t col = fill_col;
                            if (!same_bmp && px >= 0 && px < src.width && py >= 0 && py < src.height) {
                                col = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                            }
                            if (!bmp.transparent) col = 0xFF000000u | (col & 0xFFFFFFu);
                            bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] = col;
                        }
                    }
                }
            }
            *result = avm1_number((double)seed);
        } else if (method == "applyFilter" && args.size() >= 4 &&
                   args[0].type == AVM1ValueType::Object && args[3].type == AVM1ValueType::Object) {
            const int32_t sid = g_state.avm1_objects[args[0].object_id].native_int;
            const std::string &flt_cls = g_state.avm1_objects[args[3].object_id].native_class;
            if (sid >= 0 && (size_t)sid < g_state.bitmap_datas.size() &&
                !g_state.bitmap_datas[(size_t)sid].disposed) {
                const AVM1BitmapData src = g_state.bitmap_datas[(size_t)sid];
                int32_t sx = 0, sy = 0, sw = 0, sh = 0;
                read_rect(args[1], &sx, &sy, &sw, &sh);
                AVM1Value dxv, dyv;
                avm1_get_member(args[2], "x", &dxv);
                avm1_get_member(args[2], "y", &dyv);
                const int32_t dx = (int32_t)avm1_to_number(dxv), dy = (int32_t)avm1_to_number(dyv);
                if (flt_cls == "ColorMatrixFilter") {
                    AVM1Value mat_v;
                    avm1_get_member(args[3], "matrix", &mat_v);
                    double m[20] = {1,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,1,0};
                    if (mat_v.type == AVM1ValueType::Object) {
                        for (int i = 0; i < 20; ++i) {
                            AVM1Value mv;
                            char ib[8];
                            snprintf(ib, sizeof(ib), "%d", i);
                            if (avm1_get_member(mat_v, ib, &mv) && mv.type != AVM1ValueType::Undefined)
                                m[i] = avm1_to_number(mv);
                        }
                    }
                    auto clamp_u8 = [](double v) -> uint32_t {
                        return (uint32_t)std::max(0, std::min(255, (int)llround(v)));
                    };
                    for (int32_t iy = 0; iy < sh; ++iy) {
                        const int32_t py = sy + iy, ty = dy + iy;
                        if (py < 0 || py >= src.height || ty < 0 || ty >= bmp.height) continue;
                        for (int32_t ix = 0; ix < sw; ++ix) {
                            const int32_t px = sx + ix, tx = dx + ix;
                            if (px < 0 || px >= src.width || tx < 0 || tx >= bmp.width) continue;
                            const uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                            const double sr = (double)((sc >> 16) & 0xFFu);
                            const double sg = (double)((sc >> 8) & 0xFFu);
                            const double sb = (double)(sc & 0xFFu);
                            const double sa = (double)((sc >> 24) & 0xFFu);
                            const uint32_t nr = clamp_u8(m[0]*sr + m[1]*sg + m[2]*sb + m[3]*sa + m[4]);
                            const uint32_t ng = clamp_u8(m[5]*sr + m[6]*sg + m[7]*sb + m[8]*sa + m[9]);
                            const uint32_t nb = clamp_u8(m[10]*sr + m[11]*sg + m[12]*sb + m[13]*sa + m[14]);
                            const uint32_t na = bmp.transparent
                                ? clamp_u8(m[15]*sr + m[16]*sg + m[17]*sb + m[18]*sa + m[19]) : 255u;
                            bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] =
                                (na << 24) | (nr << 16) | (ng << 8) | nb;
                        }
                    }
                } else {
                    AVM1Value bxv, byv;
                    avm1_get_member(args[3], "blurX", &bxv);
                    avm1_get_member(args[3], "blurY", &byv);
                    const int32_t rx = std::max<int32_t>(0, std::min<int32_t>(8, (int32_t)(avm1_to_number(bxv) * 0.5)));
                    const int32_t ry = std::max<int32_t>(0, std::min<int32_t>(8, (int32_t)(avm1_to_number(byv) * 0.5)));
                    for (int32_t iy = 0; iy < sh; ++iy) {
                        const int32_t ty = dy + iy;
                        if (ty < 0 || ty >= bmp.height) continue;
                        for (int32_t ix = 0; ix < sw; ++ix) {
                            const int32_t tx = dx + ix;
                            if (tx < 0 || tx >= bmp.width) continue;
                            uint32_t sa = 0, sr = 0, sg = 0, sb = 0, cnt = 0;
                            for (int32_t ky = -ry; ky <= ry; ++ky) {
                                const int32_t py = sy + iy + ky;
                                if (py < 0 || py >= src.height) continue;
                                for (int32_t kx = -rx; kx <= rx; ++kx) {
                                    const int32_t px = sx + ix + kx;
                                    if (px < 0 || px >= src.width) continue;
                                    const uint32_t sc = src.pixels[(size_t)py * (size_t)src.width + (size_t)px];
                                    sa += (sc >> 24) & 0xFFu;
                                    sr += (sc >> 16) & 0xFFu;
                                    sg += (sc >> 8) & 0xFFu;
                                    sb += sc & 0xFFu;
                                    ++cnt;
                                }
                            }
                            if (cnt > 0) {
                                const uint32_t na = bmp.transparent ? (sa / cnt) : 255u;
                                bmp.pixels[(size_t)ty * (size_t)bmp.width + (size_t)tx] =
                                    (na << 24) | ((sr / cnt) << 16) | ((sg / cnt) << 8) | (sb / cnt);
                            }
                        }
                    }
                }
            }
            *result = avm1_number(0);
        } else if (method == "perlinNoise" && args.size() >= 4) {
            const double base_x = std::max(1.0, avm1_to_number(args[0]));
            const double base_y = std::max(1.0, avm1_to_number(args[1]));
            const int octaves = std::max(1, std::min(8, (int)avm1_to_number(args[2])));
            const uint32_t seed = (uint32_t)(int64_t)avm1_to_number(args[3]);
            const bool fractal = args.size() > 5 && avm1_to_boolean(args[5]);
            const int channels = args.size() > 6 ? (int)avm1_to_number(args[6]) : 7;
            const bool gray = args.size() > 7 && avm1_to_boolean(args[7]);
            auto hash2d = [&](int32_t ix, int32_t iy, uint32_t ch_seed) -> double {
                uint32_t h = (uint32_t)ix * 374761393u + (uint32_t)iy * 668265263u + ch_seed * 1442695041u;
                h = (h ^ (h >> 13)) * 1274126177u;
                return (double)((h ^ (h >> 16)) & 0xFFFFu) / 65535.0;
            };
            auto smooth_noise = [&](double x, double y, uint32_t ch_seed) -> double {
                const int32_t ix = (int32_t)floor(x), iy = (int32_t)floor(y);
                const double fx = x - ix, fy = y - iy;
                const double ux = fx * fx * (3.0 - 2.0 * fx);
                const double uy = fy * fy * (3.0 - 2.0 * fy);
                const double a = hash2d(ix, iy, ch_seed), b = hash2d(ix + 1, iy, ch_seed);
                const double c = hash2d(ix, iy + 1, ch_seed), d = hash2d(ix + 1, iy + 1, ch_seed);
                return (a + (b - a) * ux) * (1.0 - uy) + (c + (d - c) * ux) * uy;
            };
            auto fbm = [&](int32_t px, int32_t py, uint32_t ch_seed) -> uint32_t {
                double sum = 0.0, amp = 1.0, norm = 0.0, freq = 1.0;
                for (int o = 0; o < octaves; ++o) {
                    const double n = smooth_noise((double)px * freq / base_x, (double)py * freq / base_y, ch_seed + (uint32_t)o * 97u);
                    sum += (fractal ? n : fabs(n * 2.0 - 1.0)) * amp;
                    norm += amp;
                    amp *= 0.5;
                    freq *= 2.0;
                }
                return (uint32_t)std::max(0, std::min(255, (int)llround((sum / norm) * 255.0)));
            };
            for (int32_t y = 0; y < bmp.height; ++y) {
                for (int32_t x = 0; x < bmp.width; ++x) {
                    uint32_t r = 0, g = 0, b = 0, a = 255u;
                    if (gray) {
                        const uint32_t v = fbm(x, y, seed);
                        r = (channels & 1) ? v : 0;
                        g = (channels & 2) ? v : 0;
                        b = (channels & 4) ? v : 0;
                    } else {
                        r = (channels & 1) ? fbm(x, y, seed + 11u) : 0;
                        g = (channels & 2) ? fbm(x, y, seed + 23u) : 0;
                        b = (channels & 4) ? fbm(x, y, seed + 37u) : 0;
                    }
                    if (bmp.transparent && (channels & 8)) a = fbm(x, y, seed + 53u);
                    bmp.pixels[(size_t)y * (size_t)bmp.width + (size_t)x] = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
            *result = avm1_number(0);
        } else *handled = false;
    } else if (kind == "TextSnapshot") {
        if (method == "getCount") {
            *result = avm1_number((double)native.native_int);
        } else if (method == "getText") {
            const std::string &full = native.native_name;
            int32_t b = args.size() > 0 ? std::max<int32_t>(0, (int32_t)avm1_to_number(args[0])) : 0;
            int32_t e = args.size() > 1 ? (int32_t)avm1_to_number(args[1]) : (int32_t)full.size();
            b = std::min<int32_t>(b, (int32_t)full.size());
            e = std::max<int32_t>(b, std::min<int32_t>(e, (int32_t)full.size()));
            *result = avm1_string(full.substr((size_t)b, (size_t)(e - b)));
        } else if (method == "findText" && args.size() >= 2) {
            const std::string &full = native.native_name;
            const int32_t start = std::max<int32_t>(0, (int32_t)avm1_to_number(args[0]));
            std::string needle;
            if (!avm1_to_string(args[1], &needle)) return false;
            const bool case_sens = args.size() < 3 || avm1_to_boolean(args[2]);
            if (needle.empty() || (size_t)start >= full.size()) {
                *result = avm1_number(-1);
            } else if (case_sens) {
                size_t pos = full.find(needle, (size_t)start);
                *result = avm1_number(pos == std::string::npos ? -1.0 : (double)pos);
            } else {
                auto ci_eq = [](char a, char b) {
                    return tolower((unsigned char)a) == tolower((unsigned char)b);
                };
                auto it = std::search(full.begin() + start, full.end(),
                                      needle.begin(), needle.end(), ci_eq);
                *result = avm1_number(it == full.end() ? -1.0 : (double)(it - full.begin()));
            }
        } else if (method == "getSelected" || method == "setSelected") {
            *result = avm1_boolean(false);
        } else if (method == "getSelectedText") {
            *result = avm1_string("");
        } else *handled = false;
    } else if (kind == "TextFormat") {
        if (method == "getTextExtent" && !args.empty()) {
            std::string text;
            if (!avm1_to_string(args[0], &text)) return false;
            AVM1Value size_v;
            avm1_get_member(object, "size", &size_v);
            double font_size = avm1_to_number(size_v);
            if (!isfinite(font_size) || font_size <= 0.0) font_size = 12.0;
            const double ascent = font_size * 0.85;
            const double descent = font_size * 0.25;
            const double line_h = ascent + descent;
            const double char_w = font_size * 0.55;
            const double max_w = args.size() > 1 ? avm1_to_number(args[1]) : 0.0;
            const double raw_w = (double)text.size() * char_w;
            const int lines = (isfinite(max_w) && max_w > char_w)
                ? std::max(1, (int)ceil(raw_w / max_w)) : 1;
            const double out_w = (isfinite(max_w) && max_w > 0.0) ? std::min(raw_w, max_w) : raw_w;
            const double out_h = lines * line_h;
            if (!avm1_create_object(false, result)) return false;
            avm1_set_member(*result, "width", avm1_number(out_w));
            avm1_set_member(*result, "height", avm1_number(out_h));
            avm1_set_member(*result, "ascent", avm1_number(ascent));
            avm1_set_member(*result, "descent", avm1_number(descent));
            avm1_set_member(*result, "textFieldWidth", avm1_number(out_w + 4.0));
            avm1_set_member(*result, "textFieldHeight", avm1_number(out_h + 4.0));
        } else *handled = false;
    } else if (kind == "NativeClass") {
        if (native.native_name == "Point") {
            auto pt_xy = [&](const AVM1Value &v, double *x, double *y) {
                AVM1Value xv, yv;
                avm1_get_member(v, "x", &xv);
                avm1_get_member(v, "y", &yv);
                *x = avm1_to_number(xv);
                *y = avm1_to_number(yv);
                if (!isfinite(*x)) *x = 0.0;
                if (!isfinite(*y)) *y = 0.0;
            };
            if (method == "distance" && args.size() >= 2) {
                double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
                pt_xy(args[0], &x1, &y1);
                pt_xy(args[1], &x2, &y2);
                *result = avm1_number(hypot(x2 - x1, y2 - y1));
            } else if (method == "interpolate" && args.size() >= 3) {
                double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
                pt_xy(args[0], &x1, &y1);
                pt_xy(args[1], &x2, &y2);
                const double f = avm1_to_number(args[2]);
                if (!avm1_make_native_object("Point", result)) return false;
                avm1_set_member(*result, "x", avm1_number(x2 + (x1 - x2) * f));
                avm1_set_member(*result, "y", avm1_number(y2 + (y1 - y2) * f));
            } else if (method == "polar" && args.size() >= 2) {
                const double len = avm1_to_number(args[0]);
                const double ang = avm1_to_number(args[1]);
                if (!avm1_make_native_object("Point", result)) return false;
                avm1_set_member(*result, "x", avm1_number(len * cos(ang)));
                avm1_set_member(*result, "y", avm1_number(len * sin(ang)));
            } else *handled = false;
        } else if (native.native_name == "System") {
            if (method == "setClipboard" || method == "showSettings") {
                *result = avm1_undefined();
            } else *handled = false;
        } else if (native.native_name == "ExternalInterface") {
            if (method == "call") {
                avm1_note_gap("ExternalInterface.call: host bridge unavailable");
                *result = avm1_undefined();
            } else if (method == "addCallback") {
                avm1_note_gap("ExternalInterface.addCallback: host bridge unavailable");
                *result = avm1_boolean(false);
            } else *handled = false;
        } else if (native.native_name == "Selection") {
            if (method == "setFocus" && !args.empty()) {
                AVM1Value focus = args[0];
                if (focus.type == AVM1ValueType::String) {
                    std::string path;
                    if (!avm1_to_string(focus, &path)) return false;
                    focus = avm1_resolve_movieclip(path);
                }
                if (focus.type == AVM1ValueType::MovieClip ||
                    (focus.type == AVM1ValueType::Object &&
                     focus.object_id < g_state.avm1_objects.size())) {
                    if (focus.type == AVM1ValueType::MovieClip &&
                        focus.object_id < g_state.avm1_movieclips.size() &&
                        g_state.avm1_movieclips[focus.object_id].is_v14_node &&
                        !v14_focusable_clip(focus.object_id)) {
                        *result = avm1_boolean(false);
                        return true;
                    }
                    AVM1Value prev_focus = g_state.selection_focus;
                    g_state.selection_focus = focus;
                    g_state.selection_begin = g_state.selection_end = -1;
                    if (prev_focus.type != focus.type || prev_focus.object_id != focus.object_id) {
                        if (prev_focus.type == AVM1ValueType::MovieClip ||
                            prev_focus.type == AVM1ValueType::Object) {
                            avm1_call_member(prev_focus, "onKillFocus", {focus});
                        }
                        avm1_call_member(focus, "onSetFocus", {prev_focus});
                    }
                    *result = avm1_boolean(true);
                } else {
                    *result = avm1_boolean(false);
                }
            } else if (method == "getFocus") {
                if (g_state.selection_focus.type == AVM1ValueType::MovieClip &&
                    g_state.selection_focus.object_id < g_state.avm1_movieclips.size()) {
                    *result = avm1_string(avm1_movieclip_target_path(
                        g_state.selection_focus.object_id));
                } else {
                    *result = avm1_undefined();
                }
            } else if (method == "setSelection" && args.size() >= 2) {
                auto index = [](const AVM1Value &value) {
                    const double number = avm1_to_number(value);
                    return isfinite(number)
                        ? (int32_t)std::max(0.0, std::min(1000000.0, floor(number)))
                        : 0;
                };
                g_state.selection_begin = index(args[0]);
                g_state.selection_end = index(args[1]);
                *result = avm1_undefined();
            } else if (method == "getBeginIndex") {
                *result = avm1_number(g_state.selection_begin);
            } else if (method == "getEndIndex") {
                *result = avm1_number(g_state.selection_end);
            } else if (method == "getCaretIndex") {
                *result = avm1_number(g_state.selection_begin == g_state.selection_end
                    ? g_state.selection_begin : -1);
            } else if (method == "addListener") {
                *result = avm1_boolean(!args.empty() &&
                    avm1_add_listener(&g_state.selection_listeners, args[0]));
            } else if (method == "removeListener") {
                *result = avm1_boolean(!args.empty() &&
                    avm1_remove_listener(&g_state.selection_listeners, args[0]));
            } else *handled = false;
        } else if (native.native_name == "AsBroadcaster") {
            if (method == "initialize" && !args.empty()) {
                if (args[0].type == AVM1ValueType::Object &&
                    args[0].object_id < g_state.avm1_objects.size()) {
                    g_state.avm1_objects[args[0].object_id].is_broadcaster = true;
                    *result = avm1_boolean(true);
                } else if (args[0].type == AVM1ValueType::MovieClip &&
                           args[0].object_id < g_state.avm1_movieclips.size()) {
                    g_state.avm1_movieclips[args[0].object_id].is_broadcaster = true;
                    *result = avm1_boolean(true);
                } else {
                    *result = avm1_boolean(false);
                }
            } else *handled = false;
        } else if (native.native_name == "Date") {
            if (method == "UTC" && args.size() >= 2) {
                struct tm parts = {};
                int y = (int)avm1_to_number(args[0]);
                parts.tm_year = (y >= 0 && y <= 99) ? y : (y - 1900);
                parts.tm_mon = (int)avm1_to_number(args[1]);
                parts.tm_mday = args.size() > 2 ? (int)avm1_to_number(args[2]) : 1;
                parts.tm_hour = args.size() > 3 ? (int)avm1_to_number(args[3]) : 0;
                parts.tm_min = args.size() > 4 ? (int)avm1_to_number(args[4]) : 0;
                parts.tm_sec = args.size() > 5 ? (int)avm1_to_number(args[5]) : 0;
                parts.tm_isdst = 0;
                const time_t seconds = avm1_mktime_utc(&parts);
                *result = avm1_number(seconds == (time_t)-1 ? NAN
                    : (double)seconds * 1000.0 + (args.size() > 6 ? avm1_to_number(args[6]) : 0.0));
            } else *handled = false;
        } else if (native.native_name == "BitmapData") {
            if (method == "loadBitmap") {
                std::string linkage_name;
                if (!args.empty() && avm1_to_string(args[0], &linkage_name)) {
                    uint16_t character_id = 0;
                    for (const F3DLinkage &linkage : g_state.symbol_linkages) {
                        if (linkage.name == linkage_name) {
                            character_id = linkage.character_id;
                            break;
                        }
                    }
                    const F3DGraphicDef *g = character_id ? v14_find_graphic(character_id) : NULL;
                    if (!g && character_id) {
                        for (const auto &entry : g_state.v14_graphics) {
                            if (entry.second.bitmap_id == character_id) {
                                g = &entry.second;
                                break;
                            }
                        }
                    }
                    if (g && g_state.bitmap_datas.size() < 64) {
                        const int32_t gw = (g->x_max - g->x_min) / 20;
                        const int32_t gh = (g->y_max - g->y_min) / 20;
                        AVM1BitmapData bmp;
                        bmp.width = std::max<int32_t>(1, std::min<int32_t>(2048, gw));
                        bmp.height = std::max<int32_t>(1, std::min<int32_t>(2048, gh));
                        bmp.transparent = true;
                        bmp.backing_bitmap_id = g->bitmap_id ? g->bitmap_id : g->character_id;
                        bmp.backing_bitmap_format = g->bitmap_format;
                        bmp.pixels.assign((size_t)bmp.width * (size_t)bmp.height, 0);
                        if (!avm1_make_native_object("BitmapData", result)) return false;
                        g_state.bitmap_datas.push_back(std::move(bmp));
                        g_state.avm1_objects[result->object_id].native_int =
                            (int32_t)(g_state.bitmap_datas.size() - 1);
                        return true;
                    }
                }
                avm1_note_gap("BitmapData.loadBitmap()");
                *result = avm1_undefined();
            } else *handled = false;
        } else *handled = false;
    } else {
        *handled = false;
    }
    return true;
}

std::string avm1_url_decode(const std::string &in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out += ' ';
        } else if (in[i] == '%' && i + 2 < in.size() &&
                   isxdigit((unsigned char)in[i + 1]) &&
                   isxdigit((unsigned char)in[i + 2])) {
            char hex[3] = {in[i + 1], in[i + 2], 0};
            out += (char)strtoul(hex, NULL, 16);
            i += 2;
        } else {
            out += in[i];
        }
    }
    return out;
}

std::string avm1_url_encode(const std::string &in)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size());
    for (unsigned char c : in) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else if (c == ' ') {
            out += '+';
        } else {
            out += '%';
            out += hex[(c >> 4) & 0xF];
            out += hex[c & 0xF];
        }
    }
    return out;
}

void avm1_loadvars_decode(const AVM1Value &obj, const std::string &query)
{
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        std::string pair = query.substr(pos, amp - pos);
        if (!pair.empty()) {
            size_t eq = pair.find('=');
            if (eq != std::string::npos) {
                std::string k = avm1_url_decode(pair.substr(0, eq));
                std::string v = avm1_url_decode(pair.substr(eq + 1));
                if (!k.empty()) avm1_set_member(obj, k, avm1_string(v));
            } else {
                std::string k = avm1_url_decode(pair);
                if (!k.empty()) avm1_set_member(obj, k, avm1_string(""));
            }
        }
        if (amp == query.size()) break;
        pos = amp + 1;
    }
}

bool avm1_read_local_text(const std::string &url, std::string *out)
{
    out->clear();
    if (url.empty() || url.find("://") != std::string::npos) return false;
    if (url.find("..") != std::string::npos) return false;
    FILE *f = nullptr;
    if (!g_state.movie_directory.empty()) {
        std::string full = g_state.movie_directory;
        const char last = full.back();
        if (last != '/' && last != '\\') full.push_back('/');
        std::string rel = url;
        while (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) rel.erase(rel.begin());
        if (rel.rfind("./", 0) == 0) rel.erase(0, 2);
        full += rel;
        f = f3d_platform_open(full.c_str(), "rb");
    }
    if (!f) f = f3d_platform_open(url.c_str(), "rb");
    if (!f) return false;
    char buf[4096];
    size_t total = 0;
    constexpr size_t kMaxLocalTextBytes = 2u * 1024u * 1024u;
    while (total < kMaxLocalTextBytes) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        out->append(buf, n);
        total += n;
    }
    fclose(f);
    return true;
}

std::string avm1_xml_unescape(const std::string &s)
{
    return f3d_as3::xml_decode_entities(s);
}

std::string avm1_xml_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '&') out += "&amp;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

int32_t avm1_xml_alloc_node(int type, const std::string &name, const std::string &val)
{
    if (g_state.xml_nodes.size() >= 16384) return -1;
    AVM1XMLNode node;
    node.node_type = type;
    node.node_name = name;
    node.node_value = val;
    g_state.xml_nodes.push_back(std::move(node));
    return (int32_t)g_state.xml_nodes.size() - 1;
}

AVM1Value avm1_xml_wrap_node(int32_t node_id, const char *cls)
{
    if (node_id < 0 || (size_t)node_id >= g_state.xml_nodes.size()) return avm1_null();
    AVM1Value v;
    if (!avm1_make_native_object(cls, &v)) return avm1_undefined();
    g_state.avm1_objects[v.object_id].native_int = node_id;
    return v;
}

void avm1_xml_parse_into(int32_t root_id, const std::string &src, bool ignore_white)
{
    if (root_id < 0 || (size_t)root_id >= g_state.xml_nodes.size()) return;
    AVM1XMLNode &root = g_state.xml_nodes[(size_t)root_id];
    root.children.clear();
    root.xml_decl.clear();
    root.doc_type_decl.clear();
    root.status = 0;

    std::vector<int32_t> stack;
    stack.push_back(root_id);
    size_t i = 0;
    const size_t n = src.size();

    while (i < n) {
        if (src[i] == '<') {
            if (i + 3 < n && src.compare(i, 4, "<!--") == 0) {
                size_t end = src.find("-->", i + 4);
                if (end == std::string::npos) { root.status = -2; break; }
                i = end + 3;
            } else if (i + 8 < n && src.compare(i, 9, "<![CDATA[") == 0) {
                size_t end = src.find("]]>", i + 9);
                if (end == std::string::npos) { root.status = -3; break; }
                int32_t txt = avm1_xml_alloc_node(3, "", src.substr(i + 9, end - (i + 9)));
                if (txt >= 0) {
                    g_state.xml_nodes[(size_t)txt].parent_id = stack.back();
                    g_state.xml_nodes[(size_t)stack.back()].children.push_back(txt);
                }
                i = end + 3;
            } else if (i + 1 < n && src[i + 1] == '?') {
                size_t end = src.find("?>", i + 2);
                if (end == std::string::npos) { root.status = -4; break; }
                root.xml_decl = src.substr(i, end + 2 - i);
                i = end + 2;
            } else if (i + 1 < n && src[i + 1] == '!') {
                size_t end = src.find('>', i + 2);
                if (end == std::string::npos) { root.status = -5; break; }
                root.doc_type_decl = src.substr(i, end + 1 - i);
                i = end + 1;
            } else if (i + 1 < n && src[i + 1] == '/') {
                size_t end = src.find('>', i + 2);
                if (end == std::string::npos) { root.status = -10; break; }
                std::string close_name = src.substr(i + 2, end - (i + 2));
                while (!close_name.empty() && isspace((unsigned char)close_name.back())) close_name.pop_back();
                if (stack.size() <= 1 || g_state.xml_nodes[(size_t)stack.back()].node_name != close_name) {
                    root.status = -9;
                    break;
                }
                stack.pop_back();
                i = end + 1;
            } else {
                size_t pos = i + 1;
                while (pos < n && !isspace((unsigned char)src[pos]) && src[pos] != '>' && src[pos] != '/') ++pos;
                std::string tag = src.substr(i + 1, pos - (i + 1));
                if (tag.empty()) { root.status = -6; break; }
                int32_t elem = avm1_xml_alloc_node(1, tag, "");
                if (elem < 0) { root.status = -1; break; }
                g_state.xml_nodes[(size_t)elem].parent_id = stack.back();
                g_state.xml_nodes[(size_t)stack.back()].children.push_back(elem);

                bool self_close = false;
                while (pos < n) {
                    while (pos < n && isspace((unsigned char)src[pos])) ++pos;
                    if (pos >= n) { root.status = -10; break; }
                    if (src[pos] == '/') {
                        self_close = true;
                        ++pos;
                        if (pos < n && src[pos] == '>') ++pos;
                        break;
                    }
                    if (src[pos] == '>') { ++pos; break; }
                    size_t ak0 = pos;
                    while (pos < n && !isspace((unsigned char)src[pos]) && src[pos] != '=' &&
                           src[pos] != '>' && src[pos] != '/') ++pos;
                    std::string ak = src.substr(ak0, pos - ak0);
                    while (pos < n && isspace((unsigned char)src[pos])) ++pos;
                    std::string av;
                    if (pos < n && src[pos] == '=') {
                        ++pos;
                        while (pos < n && isspace((unsigned char)src[pos])) ++pos;
                        if (pos < n && (src[pos] == '"' || src[pos] == '\'')) {
                            char q = src[pos++];
                            size_t av0 = pos;
                            while (pos < n && src[pos] != q) ++pos;
                            av = avm1_xml_unescape(src.substr(av0, pos - av0));
                            if (pos < n) ++pos;
                        } else {
                            size_t av0 = pos;
                            while (pos < n && !isspace((unsigned char)src[pos]) && src[pos] != '>') ++pos;
                            av = avm1_xml_unescape(src.substr(av0, pos - av0));
                        }
                    }
                    if (!ak.empty()) g_state.xml_nodes[(size_t)elem].attributes[ak] = av;
                }
                if (root.status != 0) break;
                if (!self_close) stack.push_back(elem);
                i = pos;
            }
        } else {
            size_t next = src.find('<', i);
            if (next == std::string::npos) next = n;
            std::string raw = src.substr(i, next - i);
            bool all_ws = true;
            for (char c : raw) if (!isspace((unsigned char)c)) { all_ws = false; break; }
            if (!(ignore_white && all_ws) && !raw.empty()) {
                int32_t txt = avm1_xml_alloc_node(3, "", avm1_xml_unescape(raw));
                if (txt >= 0) {
                    g_state.xml_nodes[(size_t)txt].parent_id = stack.back();
                    g_state.xml_nodes[(size_t)stack.back()].children.push_back(txt);
                }
            }
            i = next;
        }
    }
    if (root.status == 0 && stack.size() > 1) root.status = -10;
}

std::string avm1_xml_serialize(int32_t node_id)
{
    if (node_id < 0 || (size_t)node_id >= g_state.xml_nodes.size()) return "";
    const AVM1XMLNode &node = g_state.xml_nodes[(size_t)node_id];
    if (node.node_type == 3) return avm1_xml_escape(node.node_value);
    std::string out;
    if (!node.xml_decl.empty()) out += node.xml_decl;
    if (!node.doc_type_decl.empty()) out += node.doc_type_decl;
    if (node.node_name.empty()) {
        for (int32_t cid : node.children) out += avm1_xml_serialize(cid);
        return out;
    }
    out += "<" + node.node_name;
    for (const auto &kv : node.attributes) {
        out += " " + kv.first + "=\"" + avm1_xml_escape(kv.second) + "\"";
    }
    if (node.children.empty()) {
        out += " />";
    } else {
        out += ">";
        for (int32_t cid : node.children) out += avm1_xml_serialize(cid);
        out += "</" + node.node_name + ">";
    }
    return out;
}

int32_t avm1_xml_clone_recursive(int32_t node_id, bool deep)
{
    if (node_id < 0 || (size_t)node_id >= g_state.xml_nodes.size()) return -1;
    AVM1XMLNode copy = g_state.xml_nodes[(size_t)node_id];
    copy.parent_id = -1;
    copy.attributes_obj_id = UINT32_MAX;
    std::vector<int32_t> orig_children = copy.children;
    copy.children.clear();
    if (g_state.xml_nodes.size() >= 16384) return -1;
    g_state.xml_nodes.push_back(std::move(copy));
    int32_t new_id = (int32_t)g_state.xml_nodes.size() - 1;
    if (deep) {
        for (int32_t cid : orig_children) {
            int32_t c_copy = avm1_xml_clone_recursive(cid, true);
            if (c_copy >= 0) {
                g_state.xml_nodes[(size_t)c_copy].parent_id = new_id;
                g_state.xml_nodes[(size_t)new_id].children.push_back(c_copy);
            }
        }
    }
    return new_id;
}

void avm1_xml_detach_from_parent(int32_t node_id)
{
    if (node_id < 0 || (size_t)node_id >= g_state.xml_nodes.size()) return;
    int32_t pid = g_state.xml_nodes[(size_t)node_id].parent_id;
    if (pid >= 0 && (size_t)pid < g_state.xml_nodes.size()) {
        auto &ch = g_state.xml_nodes[(size_t)pid].children;
        ch.erase(std::remove(ch.begin(), ch.end(), node_id), ch.end());
    }
    g_state.xml_nodes[(size_t)node_id].parent_id = -1;
}

bool avm1_get_native_property(const AVM1Value &object_value, const std::string &name,
                              AVM1Value *value, bool *handled)
{
    *handled = false;
    const AVM1Object &obj = g_state.avm1_objects[object_value.object_id];
    const std::string &cls = obj.native_class;
    if (cls == "Sound") {
        if (name == "position") {
            *handled = true;
            auto pl = obj.properties.find("__playing");
            auto st = obj.properties.find("__start_ms");
            auto off = obj.properties.find("__offset_ms");
            double pos = (off != obj.properties.end()) ? avm1_to_number(off->second) : 0.0;
            if (pl != obj.properties.end() && avm1_to_boolean(pl->second) &&
                st != obj.properties.end()) {
                const double now = avm1_now_ms();
                const double started = avm1_to_number(st->second);
                if (isfinite(now) && isfinite(started) && now >= started) {
                    pos += (now - started);
                }
            }
            auto dur = obj.properties.find("__duration");
            if (dur != obj.properties.end()) {
                const double d = avm1_to_number(dur->second);
                if (isfinite(d) && d > 0.0 && pos > d) pos = d;
            }
            *value = avm1_number(pos);
            return true;
        }
        if (name == "duration") {
            *handled = true;
            auto dur = obj.properties.find("__duration");
            *value = avm1_number(dur != obj.properties.end() ? avm1_to_number(dur->second) : 0.0);
            return true;
        }
    }
    if (cls == "Point" && name == "length") {
        *handled = true;
        AVM1Value xv, yv;
        auto xit = obj.properties.find("x"), yit = obj.properties.find("y");
        double x = xit != obj.properties.end() ? avm1_to_number(xit->second) : 0.0;
        double y = yit != obj.properties.end() ? avm1_to_number(yit->second) : 0.0;
        *value = avm1_number(hypot(x, y));
        return true;
    }
    if (cls == "Rectangle") {
        auto prop_num = [&](const char *k) {
            auto it = obj.properties.find(k);
            return it != obj.properties.end() ? avm1_to_number(it->second) : 0.0;
        };
        if (name == "left" || name == "right" || name == "top" || name == "bottom" ||
            name == "topLeft" || name == "bottomRight" || name == "size") {
            *handled = true;
            double x = prop_num("x"), y = prop_num("y");
            double w = prop_num("width"), h = prop_num("height");
            if (name == "left") *value = avm1_number(x);
            else if (name == "right") *value = avm1_number(x + w);
            else if (name == "top") *value = avm1_number(y);
            else if (name == "bottom") *value = avm1_number(y + h);
            else {
                if (!avm1_make_native_object("Point", value)) return false;
                if (name == "topLeft") {
                    avm1_set_member(*value, "x", avm1_number(x));
                    avm1_set_member(*value, "y", avm1_number(y));
                } else if (name == "bottomRight") {
                    avm1_set_member(*value, "x", avm1_number(x + w));
                    avm1_set_member(*value, "y", avm1_number(y + h));
                } else {
                    avm1_set_member(*value, "x", avm1_number(w));
                    avm1_set_member(*value, "y", avm1_number(h));
                }
            }
            return true;
        }
    }
    if (cls == "ColorTransform" && name == "rgb") {
        *handled = true;
        auto prop_int = [&](const char *k) -> uint32_t {
            auto it = obj.properties.find(k);
            return it != obj.properties.end() ? ((uint32_t)(int64_t)avm1_to_number(it->second) & 0xFFu) : 0u;
        };
        *value = avm1_number((double)((prop_int("redOffset") << 16) |
                                      (prop_int("greenOffset") << 8) |
                                      prop_int("blueOffset")));
        return true;
    }
    if (cls == "Transform" && obj.native_int >= 0 &&
        (size_t)obj.native_int < g_state.avm1_movieclips.size()) {
        const AVM1MovieClip &clip = g_state.avm1_movieclips[(size_t)obj.native_int];
        if (name == "colorTransform") {
            *handled = true;
            if (!avm1_make_native_object("ColorTransform", value)) return false;
            const F3DColorTransform &c = clip.placement_cxform;
            avm1_set_member(*value, "redMultiplier", avm1_number(c.mr / 256.0));
            avm1_set_member(*value, "greenMultiplier", avm1_number(c.mg / 256.0));
            avm1_set_member(*value, "blueMultiplier", avm1_number(c.mb / 256.0));
            avm1_set_member(*value, "alphaMultiplier", avm1_number(c.ma / 256.0));
            avm1_set_member(*value, "redOffset", avm1_number(c.ar));
            avm1_set_member(*value, "greenOffset", avm1_number(c.ag));
            avm1_set_member(*value, "blueOffset", avm1_number(c.ab));
            avm1_set_member(*value, "alphaOffset", avm1_number(c.aa));
            return true;
        }
        if (name == "matrix" || name == "concatenatedMatrix") {
            *handled = true;
            F3DMatrix2D m = (name == "concatenatedMatrix")
                ? v14_clip_world_matrix((uint32_t)obj.native_int)
                : v14_clip_local_matrix(clip);
            if (!avm1_make_native_object("Matrix", value)) return false;
            avm1_set_member(*value, "a", avm1_number(m.a));
            avm1_set_member(*value, "b", avm1_number(m.b));
            avm1_set_member(*value, "c", avm1_number(m.c));
            avm1_set_member(*value, "d", avm1_number(m.d));
            avm1_set_member(*value, "tx", avm1_number(m.tx));
            avm1_set_member(*value, "ty", avm1_number(m.ty));
            return true;
        }
        if (name == "pixelBounds") {
            *handled = true;
            double l = 0, t = 0, r = 0, b = 0;
            v14_compute_clip_bounds((uint32_t)obj.native_int, true, false, &l, &t, &r, &b);
            if (!avm1_make_native_object("Rectangle", value)) return false;
            avm1_set_member(*value, "x", avm1_number(l));
            avm1_set_member(*value, "y", avm1_number(t));
            avm1_set_member(*value, "width", avm1_number(std::max(0.0, r - l)));
            avm1_set_member(*value, "height", avm1_number(std::max(0.0, b - t)));
            return true;
        }
    }
    if (cls == "BitmapData" && obj.native_int >= 0 &&
        (size_t)obj.native_int < g_state.bitmap_datas.size()) {
        const AVM1BitmapData &bmp = g_state.bitmap_datas[(size_t)obj.native_int];
        if (name == "width") { *handled = true; *value = avm1_number(bmp.disposed ? 0 : bmp.width); return true; }
        if (name == "height") { *handled = true; *value = avm1_number(bmp.disposed ? 0 : bmp.height); return true; }
        if (name == "transparent") { *handled = true; *value = avm1_boolean(!bmp.disposed && bmp.transparent); return true; }
        if (name == "rectangle") {
            *handled = true;
            if (!avm1_make_native_object("Rectangle", value)) return false;
            avm1_set_member(*value, "x", avm1_number(0));
            avm1_set_member(*value, "y", avm1_number(0));
            avm1_set_member(*value, "width", avm1_number(bmp.disposed ? 0 : bmp.width));
            avm1_set_member(*value, "height", avm1_number(bmp.disposed ? 0 : bmp.height));
            return true;
        }
    }
    if ((cls == "XML" || cls == "XMLNode") && obj.native_int >= 0 &&
        (size_t)obj.native_int < g_state.xml_nodes.size()) {
        AVM1XMLNode &node = g_state.xml_nodes[(size_t)obj.native_int];
        if (name == "nodeType") { *handled = true; *value = avm1_number(node.node_type); return true; }
        if (name == "nodeName") {
            *handled = true;
            *value = node.node_name.empty() ? avm1_null() : avm1_string(node.node_name);
            return true;
        }
        if (name == "nodeValue") {
            *handled = true;
            *value = node.node_type == 3 ? avm1_string(node.node_value) : avm1_null();
            return true;
        }
        if (name == "ignoreWhite") { *handled = true; *value = avm1_boolean(node.ignore_white); return true; }
        if (name == "status") { *handled = true; *value = avm1_number(node.status); return true; }
        if (name == "loaded") { *handled = true; *value = avm1_boolean(node.loaded); return true; }
        if (name == "xmlDecl") { *handled = true; *value = avm1_string(node.xml_decl); return true; }
        if (name == "docTypeDecl") { *handled = true; *value = avm1_string(node.doc_type_decl); return true; }
        if (name == "firstChild") {
            *handled = true;
            *value = node.children.empty() ? avm1_null() : avm1_xml_wrap_node(node.children.front());
            return true;
        }
        if (name == "lastChild") {
            *handled = true;
            *value = node.children.empty() ? avm1_null() : avm1_xml_wrap_node(node.children.back());
            return true;
        }
        if (name == "parentNode") {
            *handled = true;
            *value = node.parent_id < 0 ? avm1_null() : avm1_xml_wrap_node(node.parent_id);
            return true;
        }
        if (name == "nextSibling" || name == "previousSibling") {
            *handled = true;
            *value = avm1_null();
            if (node.parent_id >= 0 && (size_t)node.parent_id < g_state.xml_nodes.size()) {
                const auto &sibs = g_state.xml_nodes[(size_t)node.parent_id].children;
                for (size_t idx = 0; idx < sibs.size(); ++idx) {
                    if (sibs[idx] == obj.native_int) {
                        if (name == "nextSibling" && idx + 1 < sibs.size()) {
                            *value = avm1_xml_wrap_node(sibs[idx + 1]);
                        } else if (name == "previousSibling" && idx > 0) {
                            *value = avm1_xml_wrap_node(sibs[idx - 1]);
                        }
                        break;
                    }
                }
            }
            return true;
        }
        if (name == "childNodes") {
            *handled = true;
            if (!avm1_create_object(true, value)) return false;
            for (size_t idx = 0; idx < node.children.size(); ++idx) {
                avm1_set_member(*value, std::to_string(idx), avm1_xml_wrap_node(node.children[idx]));
            }
            return true;
        }
        if (name == "attributes") {
            *handled = true;
            if (node.attributes_obj_id >= g_state.avm1_objects.size()) {
                AVM1Value attr_obj;
                if (!avm1_create_object(false, &attr_obj)) return false;
                node.attributes_obj_id = attr_obj.object_id;
                for (const auto &kv : node.attributes) {
                    avm1_set_member(attr_obj, kv.first, avm1_string(kv.second));
                }
            }
            *value = avm1_object_ref(node.attributes_obj_id);
            return true;
        }
    }
    return true;
}

bool avm1_set_native_property(const AVM1Value &object_value, const std::string &name,
                              const AVM1Value &value, bool *handled)
{
    *handled = false;
    AVM1Object &obj = g_state.avm1_objects[object_value.object_id];
    const std::string &cls = obj.native_class;
    if (cls == "Rectangle") {
        auto prop_num = [&](const char *k) {
            auto it = obj.properties.find(k);
            return it != obj.properties.end() ? avm1_to_number(it->second) : 0.0;
        };
        if (name == "left") {
            *handled = true;
            double old_r = prop_num("x") + prop_num("width"), nl = avm1_to_number(value);
            avm1_set_member(object_value, "x", avm1_number(nl));
            avm1_set_member(object_value, "width", avm1_number(old_r - nl));
        } else if (name == "right") {
            *handled = true;
            avm1_set_member(object_value, "width", avm1_number(avm1_to_number(value) - prop_num("x")));
        } else if (name == "top") {
            *handled = true;
            double old_b = prop_num("y") + prop_num("height"), nt = avm1_to_number(value);
            avm1_set_member(object_value, "y", avm1_number(nt));
            avm1_set_member(object_value, "height", avm1_number(old_b - nt));
        } else if (name == "bottom") {
            *handled = true;
            avm1_set_member(object_value, "height", avm1_number(avm1_to_number(value) - prop_num("y")));
        } else if ((name == "topLeft" || name == "bottomRight" || name == "size") &&
                   value.type == AVM1ValueType::Object) {
            *handled = true;
            AVM1Value xv, yv;
            avm1_get_member(value, "x", &xv); avm1_get_member(value, "y", &yv);
            double px = avm1_to_number(xv), py = avm1_to_number(yv);
            if (name == "topLeft") {
                double old_r = prop_num("x") + prop_num("width");
                double old_b = prop_num("y") + prop_num("height");
                avm1_set_member(object_value, "x", avm1_number(px));
                avm1_set_member(object_value, "y", avm1_number(py));
                avm1_set_member(object_value, "width", avm1_number(old_r - px));
                avm1_set_member(object_value, "height", avm1_number(old_b - py));
            } else if (name == "bottomRight") {
                avm1_set_member(object_value, "width", avm1_number(px - prop_num("x")));
                avm1_set_member(object_value, "height", avm1_number(py - prop_num("y")));
            } else {
                avm1_set_member(object_value, "width", avm1_number(px));
                avm1_set_member(object_value, "height", avm1_number(py));
            }
        }
        return true;
    }
    if (cls == "ColorTransform" && name == "rgb") {
        *handled = true;
        uint32_t rgb = (uint32_t)(int64_t)avm1_to_number(value) & 0xFFFFFFu;
        avm1_set_member(object_value, "redMultiplier", avm1_number(0));
        avm1_set_member(object_value, "greenMultiplier", avm1_number(0));
        avm1_set_member(object_value, "blueMultiplier", avm1_number(0));
        avm1_set_member(object_value, "redOffset", avm1_number((double)((rgb >> 16) & 0xFFu)));
        avm1_set_member(object_value, "greenOffset", avm1_number((double)((rgb >> 8) & 0xFFu)));
        avm1_set_member(object_value, "blueOffset", avm1_number((double)(rgb & 0xFFu)));
        return true;
    }
    if (cls == "Transform" && obj.native_int >= 0 &&
        (size_t)obj.native_int < g_state.avm1_movieclips.size() &&
        value.type == AVM1ValueType::Object) {
        AVM1MovieClip &clip = g_state.avm1_movieclips[(size_t)obj.native_int];
        if (name == "colorTransform") {
            *handled = true;
            auto rd = [&](const char *k, double def) {
                AVM1Value v;
                return (avm1_get_member(value, k, &v) && v.type != AVM1ValueType::Undefined)
                    ? avm1_to_number(v) : def;
            };
            auto c16 = [](double v) -> int16_t {
                return (int16_t)std::max(-32768.0, std::min(32767.0, round(v)));
            };
            clip.placement_cxform.mr = c16(rd("redMultiplier", 1.0) * 256.0);
            clip.placement_cxform.mg = c16(rd("greenMultiplier", 1.0) * 256.0);
            clip.placement_cxform.mb = c16(rd("blueMultiplier", 1.0) * 256.0);
            clip.placement_cxform.ma = c16(rd("alphaMultiplier", 1.0) * 256.0);
            clip.placement_cxform.ar = c16(rd("redOffset", 0.0));
            clip.placement_cxform.ag = c16(rd("greenOffset", 0.0));
            clip.placement_cxform.ab = c16(rd("blueOffset", 0.0));
            clip.placement_cxform.aa = c16(rd("alphaOffset", 0.0));
            clip.cxform_override = true;
            return true;
        }
        if (name == "matrix") {
            *handled = true;
            auto rd = [&](const char *k, double def) {
                AVM1Value v;
                return (avm1_get_member(value, k, &v) && v.type != AVM1ValueType::Undefined)
                    ? avm1_to_number(v) : def;
            };
            clip.placement_matrix.a = (float)rd("a", 1.0);
            clip.placement_matrix.b = (float)rd("b", 0.0);
            clip.placement_matrix.c = (float)rd("c", 0.0);
            clip.placement_matrix.d = (float)rd("d", 1.0);
            clip.placement_matrix.tx = (float)rd("tx", 0.0);
            clip.placement_matrix.ty = (float)rd("ty", 0.0);
            clip.matrix_override = true;
            clip.x = clip.placement_matrix.tx;
            clip.y = clip.placement_matrix.ty;
            clip.x_override = true;
            clip.y_override = true;
            return true;
        }
    }
    if ((cls == "XML" || cls == "XMLNode") && obj.native_int >= 0 &&
        (size_t)obj.native_int < g_state.xml_nodes.size()) {
        AVM1XMLNode &node = g_state.xml_nodes[(size_t)obj.native_int];
        if (name == "ignoreWhite") { *handled = true; node.ignore_white = avm1_to_boolean(value); return true; }
        if (name == "nodeName") { *handled = true; return avm1_to_string(value, &node.node_name); }
        if (name == "nodeValue") { *handled = true; return avm1_to_string(value, &node.node_value); }
        if (name == "xmlDecl") { *handled = true; return avm1_to_string(value, &node.xml_decl); }
        if (name == "docTypeDecl") { *handled = true; return avm1_to_string(value, &node.doc_type_decl); }
    }
    return true;
}

bool avm1_get_textfield_property(const AVM1Value &clip_value, const std::string &name,
                                 AVM1Value *value, bool *handled)
{
    *handled = false;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_value.object_id];
    const F3DEditTextDef *def = v14_find_edit_text(clip.character_id);
    if (name == "text") {
        *handled = true;
        *value = avm1_string(v14_evaluate_edittext(clip));
        return true;
    }
    if (name == "htmlText") {
        *handled = true;
        *value = avm1_string(clip.has_html_text_override
            ? clip.html_text_override
            : avm1_xml_escape(v14_evaluate_edittext(clip)));
        return true;
    }
    if (name == "length") {
        *handled = true;
        *value = avm1_number((double)v14_evaluate_edittext(clip).size());
        return true;
    }
    if (name == "textColor") {
        *handled = true;
        uint32_t c = clip.text_props.is_dynamic ? clip.text_props.color : (def ? def->color : 0x000000FFu);
        *value = avm1_number((double)(c >> 8));
        return true;
    }
    if (name == "border") {
        *handled = true;
        *value = avm1_boolean(clip.text_props.is_dynamic ? clip.text_props.border : (def && (def->flags & 1)));
        return true;
    }
    if (name == "borderColor") { *handled = true; *value = avm1_number((double)(clip.text_props.border_color >> 8)); return true; }
    if (name == "background") { *handled = true; *value = avm1_boolean(clip.text_props.background); return true; }
    if (name == "backgroundColor") { *handled = true; *value = avm1_number((double)(clip.text_props.background_color >> 8)); return true; }
    if (name == "multiline") { *handled = true; *value = avm1_boolean(clip.text_props.multiline); return true; }
    if (name == "wordWrap") { *handled = true; *value = avm1_boolean(clip.text_props.word_wrap); return true; }
    if (name == "selectable") { *handled = true; *value = avm1_boolean(clip.text_props.selectable); return true; }
    if (name == "type") { *handled = true; *value = avm1_string(clip.text_props.type); return true; }
    if (name == "autoSize") { *handled = true; *value = avm1_string(clip.text_props.auto_size); return true; }
    if (name == "maxChars") { *handled = true; *value = avm1_number(clip.text_props.max_chars); return true; }
    if (name == "maxscroll") {
        *handled = true;
        *value = avm1_number((double)avm1_textfield_max_scroll(clip));
        return true;
    }
    if (name == "scroll" || name == "scrollV") {
        *handled = true;
        const size_t max_scroll = avm1_textfield_max_scroll(clip);
        *value = avm1_number((double)std::min<size_t>(
            max_scroll, std::max<int32_t>(1, clip.text_props.scroll_v)));
        return true;
    }
    if (name == "bottomScroll" || name == "bottomScrollV") {
        *handled = true;
        const size_t max_scroll = avm1_textfield_max_scroll(clip);
        const size_t scroll = std::min<size_t>(
            max_scroll, std::max<int32_t>(1, clip.text_props.scroll_v));
        const AVM1TextProps metrics = avm1_textfield_metrics(clip);
        const size_t last_line = avm1_textfield_total_lines(clip);
        *value = avm1_number((double)std::min(
            last_line, scroll + avm1_textfield_visible_lines(metrics) - 1));
        return true;
    }
    if (name == "textWidth" || name == "textHeight") {
        *handled = true;
        const AVM1TextProps metrics = avm1_textfield_metrics(clip);
        const std::string text = v14_evaluate_edittext(clip);
        if (name == "textHeight") {
            const size_t lines = avm1_textfield_total_lines(clip);
            *value = avm1_number((double)lines * std::max(1.0f, metrics.font_height * 1.2f + metrics.leading));
        } else {
            size_t max_len = 0, cur_len = 0;
            for (size_t i = 0; i < text.size(); ++i) {
                const unsigned char c = (unsigned char)text[i];
                if (c == '\r' || c == '\n') {
                    if (cur_len > max_len) max_len = cur_len;
                    cur_len = 0;
                } else if ((c & 0xC0u) != 0x80u) {
                    ++cur_len;
                }
            }
            if (cur_len > max_len) max_len = cur_len;
            *value = avm1_number((double)max_len * std::max(1.0f, metrics.font_height * 0.55f));
        }
        return true;
    }
    if (name == "hscroll" || name == "maxhscroll") {
        *handled = true;
        if (name == "hscroll") {
            auto it = clip.properties.find("hscroll");
            *value = avm1_number(it != clip.properties.end() ? std::max(0.0, avm1_to_number(it->second)) : 0.0);
        } else {
            const AVM1TextProps metrics = avm1_textfield_metrics(clip);
            const std::string text = v14_evaluate_edittext(clip);
            double tw = (double)text.size() * std::max(1.0f, metrics.font_height * 0.55f);
            *value = avm1_number(metrics.word_wrap ? 0.0 : std::max(0.0, tw - metrics.width));
        }
        return true;
    }
    if (name == "embedFonts" || name == "condenseWhite" || name == "password") {
        *handled = true;
        auto it = clip.properties.find(name);
        *value = avm1_boolean(it != clip.properties.end() && avm1_to_boolean(it->second));
        return true;
    }
    if (name == "restrict") {
        *handled = true;
        auto it = clip.properties.find("restrict");
        *value = it != clip.properties.end() ? it->second : avm1_null();
        return true;
    }
    if (name == "variable") { *handled = true; *value = avm1_string(clip.text_props.variable); return true; }
    return true;
}

std::string avm1_strip_basic_html(const std::string &html)
{
    std::string out;
    out.reserve(html.size());
    auto newline = [&]() {
        if (!out.empty() && out.back() != '\n') out += '\n';
    };
    for (size_t i = 0; i < html.size();) {
        if (html[i] == '<') {
            const size_t end = html.find('>', i + 1);
            if (end == std::string::npos) {
                out.append(html, i, std::string::npos);
                break;
            }
            size_t begin = i + 1;
            while (begin < end && isspace((unsigned char)html[begin])) ++begin;
            const bool closing = begin < end && html[begin] == '/';
            if (closing) ++begin;
            size_t name_end = begin;
            while (name_end < end && (isalnum((unsigned char)html[name_end]) || html[name_end] == '-')) ++name_end;
            std::string tag = html.substr(begin, name_end - begin);
            std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c) {
                return (char)tolower(c);
            });
            if (tag == "br" || tag == "hr" ||
                (closing && (tag == "p" || tag == "div" || tag == "li"))) {
                newline();
            } else if (!closing && !out.empty() && out.back() != '\n' &&
                       (tag == "p" || tag == "div" || tag == "li")) {
                newline();
            }
            i = end + 1;
            continue;
        }
        if (html.compare(i, 6, "&nbsp;") == 0) {
            out += ' ';
            i += 6;
            continue;
        }
        out += html[i++];
    }
    return avm1_xml_unescape(out);
}

size_t avm1_textfield_line_count(const std::string &text, double width,
                                 float font_height, bool multiline, bool wrap)
{
    const size_t max_chars = wrap
        ? std::max<size_t>(1, (size_t)floor(std::max(1.0, width) /
                                           std::max(1.0f, font_height * 0.55f)))
        : std::numeric_limits<size_t>::max();
    size_t lines = 1;
    size_t line_chars = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            if (multiline) {
                ++lines;
                line_chars = 0;
            } else {
                ++line_chars;
            }
        } else if ((c & 0xC0u) != 0x80u) {
            if (line_chars >= max_chars) {
                ++lines;
                line_chars = 0;
            }
            ++line_chars;
        }
    }
    return lines;
}

size_t avm1_textfield_visible_lines(const AVM1TextProps &props)
{
    return std::max<size_t>(1, (size_t)floor(std::max(1.0, props.height) /
        std::max(1.0f, props.font_height * 1.2f + props.leading)));
}

AVM1TextProps avm1_textfield_metrics(const AVM1MovieClip &clip)
{
    AVM1TextProps metrics = clip.text_props;
    if (!metrics.is_dynamic) {
        const F3DEditTextDef *def = v14_find_edit_text(clip.character_id);
        if (def) {
            metrics.width = std::max(1.0, (def->x_max - def->x_min) / 20.0);
            metrics.height = std::max(1.0, (def->y_max - def->y_min) / 20.0);
            if (!metrics.font_height_is_set) metrics.font_height = def->font_height;
            if (!metrics.leading_is_set) metrics.leading = def->leading;
            if (!metrics.font_is_set) metrics.font = def->font_face;
            metrics.multiline = (def->flags & 2) != 0;
            metrics.word_wrap = (def->flags & 4) != 0;
        }
    }
    return metrics;
}

size_t avm1_textfield_total_lines(const AVM1MovieClip &clip)
{
    const AVM1TextProps metrics = avm1_textfield_metrics(clip);
    return avm1_textfield_line_count(
        v14_evaluate_edittext(clip), metrics.width,
        metrics.font_height, metrics.multiline || metrics.word_wrap,
        metrics.word_wrap);
}

size_t avm1_textfield_max_scroll(const AVM1MovieClip &clip)
{
    const AVM1TextProps metrics = avm1_textfield_metrics(clip);
    const size_t lines = avm1_textfield_total_lines(clip);
    const size_t visible = avm1_textfield_visible_lines(metrics);
    return std::max<size_t>(1, lines > visible ? lines - visible + 1 : 1);
}

bool avm1_set_textfield_property(const AVM1Value &clip_value, const std::string &name,
                                 const AVM1Value &value, bool *handled)
{
    *handled = false;
    AVM1MovieClip &clip = g_state.avm1_movieclips[clip_value.object_id];
    if (name == "text" || name == "htmlText") {
        *handled = true;
        std::string str;
        if (!avm1_to_string(value, &str)) return false;
        if (name == "htmlText") {
            clip.html_text_override = str;
            clip.has_html_text_override = true;
            str = avm1_strip_basic_html(str);
        } else {
            clip.has_html_text_override = false;
            clip.html_text_override.clear();
        }
        if (clip.text_props.max_chars > 0 && (int32_t)str.size() > clip.text_props.max_chars) {
            str.resize((size_t)clip.text_props.max_chars);
        }
        clip.text_override = str;
        clip.has_text_override = true;
        return true;
    }
    if (name == "textColor") {
        *handled = true;
        uint32_t rgb = (uint32_t)(int64_t)avm1_to_number(value) & 0xFFFFFFu;
        clip.text_props.color = (rgb << 8) | 0xFFu;
        return true;
    }
    if (name == "scroll" || name == "scrollV") {
        *handled = true;
        const int32_t prev_scroll = clip.text_props.scroll_v;
        const size_t max_scroll = avm1_textfield_max_scroll(clip);
        double requested = avm1_to_number(value);
        if (!isfinite(requested) || requested < 1.0) requested = 1.0;
        clip.text_props.scroll_v = (int32_t)std::min<double>(
            (double)max_scroll, floor(requested));
        if (clip.text_props.scroll_v != prev_scroll) {
            if (!avm1_call_member(clip_value, "onScroller", {clip_value})) return false;
        }
        return true;
    }
    if (name == "hscroll") {
        *handled = true;
        double requested = avm1_to_number(value);
        if (!isfinite(requested) || requested < 0.0) requested = 0.0;
        clip.properties["hscroll"] = avm1_number(floor(requested));
        return true;
    }
    if (name == "embedFonts" || name == "condenseWhite" || name == "password") {
        *handled = true;
        clip.properties[name] = avm1_boolean(avm1_to_boolean(value));
        return true;
    }
    if (name == "restrict") {
        *handled = true;
        clip.properties["restrict"] = value;
        return true;
    }
    if (name == "border") { *handled = true; clip.text_props.border = avm1_to_boolean(value); return true; }
    if (name == "borderColor") {
        *handled = true;
        clip.text_props.border_color = (((uint32_t)(int64_t)avm1_to_number(value) & 0xFFFFFFu) << 8) | 0xFFu;
        return true;
    }
    if (name == "background") { *handled = true; clip.text_props.background = avm1_to_boolean(value); return true; }
    if (name == "backgroundColor") {
        *handled = true;
        clip.text_props.background_color = (((uint32_t)(int64_t)avm1_to_number(value) & 0xFFFFFFu) << 8) | 0xFFu;
        return true;
    }
    if (name == "multiline") { *handled = true; clip.text_props.multiline = avm1_to_boolean(value); return true; }
    if (name == "wordWrap") { *handled = true; clip.text_props.word_wrap = avm1_to_boolean(value); return true; }
    if (name == "selectable") { *handled = true; clip.text_props.selectable = avm1_to_boolean(value); return true; }
    if (name == "type") { *handled = true; return avm1_to_string(value, &clip.text_props.type); }
    if (name == "autoSize") { *handled = true; return avm1_to_string(value, &clip.text_props.auto_size); }
    if (name == "maxChars") { *handled = true; clip.text_props.max_chars = std::max<int32_t>(0, (int32_t)avm1_to_number(value)); return true; }
    if (name == "variable") { *handled = true; return avm1_to_string(value, &clip.text_props.variable); }
    return true;
}

bool avm1_construct_native(const std::string &class_name, const std::vector<AVM1Value> &args,
                           AVM1Value *created, bool *handled)
{
    *handled = true;
    if (class_name == "ContextMenu") {
        if (!avm1_make_native_object("ContextMenu", created)) return false;
        AVM1Value custom_items, built_in_items;
        if (!avm1_make_array({}, &custom_items) ||
            !avm1_create_object(false, &built_in_items)) return false;
        static const char *const item_names[] = {
            "forwardAndBack", "loop", "play", "print", "quality",
            "rewind", "save", "zoom",
        };
        for (const char *name : item_names) {
            if (!avm1_set_member(built_in_items, name, avm1_boolean(true)))
                return false;
        }
        return avm1_set_member(*created, "customItems", custom_items) &&
            avm1_set_member(*created, "builtInItems", built_in_items);
    } else if (class_name == "ContextMenuItem") {
        if (!avm1_make_native_object("ContextMenuItem", created)) return false;
        std::string caption;
        if (!args.empty() && !avm1_to_string(args[0], &caption)) return false;
        return avm1_set_member(*created, "caption", avm1_string(caption)) &&
            avm1_set_member(*created, "onSelect", args.size() > 1 ? args[1] : avm1_undefined()) &&
            avm1_set_member(*created, "separatorBefore", avm1_boolean(args.size() > 2 && avm1_to_boolean(args[2]))) &&
            avm1_set_member(*created, "enabled", avm1_boolean(args.size() <= 3 || avm1_to_boolean(args[3]))) &&
            avm1_set_member(*created, "visible", avm1_boolean(args.size() <= 4 || avm1_to_boolean(args[4])));
    } else if (class_name == "Transform") {
        if (!avm1_make_native_object("Transform", created)) return false;
        int32_t clip_id = -1;
        if (!args.empty()) {
            AVM1Value target = args[0];
            if (target.type != AVM1ValueType::MovieClip) {
                std::string path;
                if (avm1_to_string(target, &path)) target = avm1_resolve_movieclip(path);
            }
            if (target.type == AVM1ValueType::MovieClip &&
                target.object_id < g_state.avm1_movieclips.size()) {
                clip_id = (int32_t)target.object_id;
            }
        }
        g_state.avm1_objects[created->object_id].native_int = clip_id;
    } else if (class_name == "LocalConnection") {
        if (!avm1_make_native_object("LocalConnection", created)) return false;
        return avm1_set_member(*created, "domain", avm1_string("local")) &&
            avm1_set_member(*created, "isPerUser", avm1_boolean(false));
    } else if (class_name == "XMLSocket") {
        if (!avm1_make_native_object("XMLSocket", created)) return false;
        return avm1_set_member(*created, "connected", avm1_boolean(false)) &&
            avm1_set_member(*created, "buffer", avm1_string(""));
    } else if (class_name == "NetConnection") {
        if (!avm1_make_native_object("NetConnection", created)) return false;
        return avm1_set_member(*created, "connected", avm1_boolean(false)) &&
            avm1_set_member(*created, "uri", avm1_null());
    } else if (class_name == "NetStream") {
        if (!avm1_make_native_object("NetStream", created)) return false;
        return avm1_set_member(*created, "connection",
                args.empty() ? avm1_undefined() : args[0]) &&
            avm1_set_member(*created, "bufferTime", avm1_number(0)) &&
            avm1_set_member(*created, "time", avm1_number(0));
    } else if (class_name == "Video") {
        if (!avm1_make_native_object("Video", created)) return false;
        return avm1_set_member(*created, "width", avm1_number(0)) &&
            avm1_set_member(*created, "height", avm1_number(0)) &&
            avm1_set_member(*created, "smoothing", avm1_boolean(false)) &&
            avm1_set_member(*created, "deblocking", avm1_number(0));
    } else if (class_name == "BitmapFilter" || class_name == "BlurFilter" ||
               class_name == "GlowFilter" ||
               class_name == "DropShadowFilter" || class_name == "BevelFilter" ||
               class_name == "GradientGlowFilter" ||
               class_name == "GradientBevelFilter" ||
               class_name == "ColorMatrixFilter" ||
               class_name == "ConvolutionFilter" ||
               class_name == "DisplacementMapFilter") {
        if (!avm1_make_native_object(class_name.c_str(), created)) return false;
        avm1_note_gap(class_name + ": filter rendering unavailable");
    } else if (class_name == "MovieClipLoader") {
        return avm1_make_native_object("MovieClipLoader", created);
    } else if (class_name == "Color") {
        if (!avm1_make_native_object("Color", created)) return false;
        int32_t target_id = -1;
        if (!args.empty()) {
            if (args[0].type == AVM1ValueType::MovieClip) {
                target_id = (int32_t)args[0].object_id;
            } else {
                std::string path;
                if (avm1_to_string(args[0], &path)) {
                    AVM1Value resolved = avm1_resolve_movieclip(path);
                    if (resolved.type == AVM1ValueType::MovieClip) target_id = (int32_t)resolved.object_id;
                }
            }
        }
        g_state.avm1_objects[created->object_id].native_int = target_id;
    } else if (class_name == "ColorTransform") {
        if (!avm1_make_native_object("ColorTransform", created)) return false;
        auto arg_def = [&](size_t idx, double def) {
            return idx < args.size() && args[idx].type != AVM1ValueType::Undefined
                ? avm1_to_number(args[idx]) : def;
        };
        avm1_set_member(*created, "redMultiplier", avm1_number(arg_def(0, 1.0)));
        avm1_set_member(*created, "greenMultiplier", avm1_number(arg_def(1, 1.0)));
        avm1_set_member(*created, "blueMultiplier", avm1_number(arg_def(2, 1.0)));
        avm1_set_member(*created, "alphaMultiplier", avm1_number(arg_def(3, 1.0)));
        avm1_set_member(*created, "redOffset", avm1_number(arg_def(4, 0.0)));
        avm1_set_member(*created, "greenOffset", avm1_number(arg_def(5, 0.0)));
        avm1_set_member(*created, "blueOffset", avm1_number(arg_def(6, 0.0)));
        avm1_set_member(*created, "alphaOffset", avm1_number(arg_def(7, 0.0)));
    } else if (class_name == "Matrix") {
        if (!avm1_make_native_object("Matrix", created)) return false;
        auto arg_def = [&](size_t idx, double def) {
            return idx < args.size() && args[idx].type != AVM1ValueType::Undefined
                ? avm1_to_number(args[idx]) : def;
        };
        avm1_set_member(*created, "a", avm1_number(arg_def(0, 1.0)));
        avm1_set_member(*created, "b", avm1_number(arg_def(1, 0.0)));
        avm1_set_member(*created, "c", avm1_number(arg_def(2, 0.0)));
        avm1_set_member(*created, "d", avm1_number(arg_def(3, 1.0)));
        avm1_set_member(*created, "tx", avm1_number(arg_def(4, 0.0)));
        avm1_set_member(*created, "ty", avm1_number(arg_def(5, 0.0)));
    } else if (class_name == "Point") {
        if (!avm1_make_native_object("Point", created)) return false;
        double x = args.size() > 0 && args[0].type != AVM1ValueType::Undefined ? avm1_to_number(args[0]) : 0.0;
        double y = args.size() > 1 && args[1].type != AVM1ValueType::Undefined ? avm1_to_number(args[1]) : 0.0;
        avm1_set_member(*created, "x", avm1_number(x));
        avm1_set_member(*created, "y", avm1_number(y));
    } else if (class_name == "Rectangle") {
        if (!avm1_make_native_object("Rectangle", created)) return false;
        auto arg_def = [&](size_t idx, double def) {
            return idx < args.size() && args[idx].type != AVM1ValueType::Undefined
                ? avm1_to_number(args[idx]) : def;
        };
        avm1_set_member(*created, "x", avm1_number(arg_def(0, 0.0)));
        avm1_set_member(*created, "y", avm1_number(arg_def(1, 0.0)));
        avm1_set_member(*created, "width", avm1_number(arg_def(2, 0.0)));
        avm1_set_member(*created, "height", avm1_number(arg_def(3, 0.0)));
    } else if (class_name == "TextFormat") {
        if (!avm1_make_native_object("TextFormat", created)) return false;
        static const char *const tf_fields[13] = {
            "font", "size", "color", "bold", "italic", "underline",
            "url", "target", "align", "leftMargin", "rightMargin", "indent", "leading"
        };
        for (size_t i = 0; i < 13; ++i) {
            avm1_set_member(*created, tf_fields[i], i < args.size() ? args[i] : avm1_null());
        }
    } else if (class_name == "StyleSheet") {
        if (!avm1_make_native_object("StyleSheet", created)) return false;
        AVM1Value styles_val;
        if (avm1_create_object(false, &styles_val)) {
            g_state.avm1_objects[created->object_id].properties["__styles"] = styles_val;
        }
    } else if (class_name == "Error") {
        if (!avm1_make_native_object("Error", created)) return false;
        std::string msg;
        if (!args.empty() && args[0].type != AVM1ValueType::Undefined) {
            if (!avm1_to_string(args[0], &msg)) return false;
        }
        avm1_set_member(*created, "name", avm1_string("Error"));
        avm1_set_member(*created, "message", avm1_string(msg));
    } else if (class_name == "LoadVars") {
        if (!avm1_make_native_object("LoadVars", created)) return false;
        avm1_set_member(*created, "loaded", avm1_boolean(false));
        avm1_set_member(*created, "contentType", avm1_string("application/x-www-form-urlencoded"));
    } else if (class_name == "XML") {
        int32_t root_id = avm1_xml_alloc_node(1, "", "");
        *created = avm1_xml_wrap_node(root_id, "XML");
        if (root_id >= 0 && !args.empty() && args[0].type != AVM1ValueType::Undefined) {
            std::string src;
            if (!avm1_to_string(args[0], &src)) return false;
            avm1_xml_parse_into(root_id, src, false);
        }
    } else if (class_name == "XMLNode") {
        int type = !args.empty() ? (int)avm1_to_number(args[0]) : 1;
        std::string val;
        if (args.size() > 1 && !avm1_to_string(args[1], &val)) return false;
        int32_t nid = avm1_xml_alloc_node(type, type == 1 ? val : "", type == 3 ? val : "");
        *created = avm1_xml_wrap_node(nid, "XMLNode");
    } else if (class_name == "BitmapData") {
        int32_t w = args.size() > 0 ? (int32_t)avm1_to_number(args[0]) : 0;
        int32_t h = args.size() > 1 ? (int32_t)avm1_to_number(args[1]) : 0;
        bool transp = args.size() < 3 || avm1_to_boolean(args[2]);
        uint32_t fill = args.size() > 3 ? (uint32_t)(int64_t)avm1_to_number(args[3]) : 0xFFFFFFFFu;
        if (!transp) fill = 0xFF000000u | (fill & 0xFFFFFFu);
        if (w <= 0 || h <= 0 || w > 2048 || h > 2048 ||
            (int64_t)w * (int64_t)h > 2048LL * 2048LL ||
            g_state.bitmap_datas.size() >= 256) {
            *created = avm1_undefined();
            return true;
        }
        AVM1BitmapData bmp;
        bmp.width = w;
        bmp.height = h;
        bmp.transparent = transp;
        bmp.pixels.assign((size_t)w * (size_t)h, fill);
        g_state.bitmap_datas.push_back(std::move(bmp));
        if (!avm1_make_native_object("BitmapData", created)) return false;
        g_state.avm1_objects[created->object_id].native_int = (int32_t)g_state.bitmap_datas.size() - 1;
    } else {
        *handled = false;
    }
    return true;
}

void avm1_unload_movie(const AVM1Value &target)
{
    if (target.type != AVM1ValueType::MovieClip ||
        target.object_id >= g_state.avm1_movieclips.size()) return;
    uint32_t tid = target.object_id;
    for (uint32_t child_id : avm1_dynamic_child_ids(tid)) {
        if (child_id < g_state.avm1_movieclips.size() &&
            !g_state.avm1_movieclips[child_id].removed) {
            v14_remove_clip_recursive(child_id);
        }
    }
    AVM1MovieClip &clip = g_state.avm1_movieclips[tid];
    for (uint16_t sound_id : clip.loaded_sound_ids) {
        f3d_platform_stop_sound(sound_id);
        g_state.sound_asset_roots.erase(sound_id);
        g_state.sound_asset_file_ids.erase(sound_id);
    }
    for (uint16_t bitmap_id : clip.loaded_bitmap_ids) {
        g_state.bitmap_asset_roots.erase(bitmap_id);
        g_state.bitmap_asset_file_ids.erase(bitmap_id);
    }
    for (uint16_t character_id : clip.loaded_character_ids) {
        g_state.v14_graphics.erase(character_id);
        g_state.v14_edit_texts.erase(character_id);
        g_state.v14_buttons.erase(character_id);
        g_state.v14_sprites.erase(character_id);
        g_state.v14_init_done.erase(character_id);
        g_state.symbols.erase(
            std::remove_if(g_state.symbols.begin(), g_state.symbols.end(),
                [character_id](const F3DSymbol &symbol) {
                    return symbol.character_id == character_id;
                }),
            g_state.symbols.end());
    }
    rebuild_symbol_index();
    g_state.symbol_linkages.erase(
        std::remove_if(g_state.symbol_linkages.begin(), g_state.symbol_linkages.end(),
            [&clip](const F3DLinkage &linkage) {
                return std::find(clip.loaded_character_ids.begin(),
                                 clip.loaded_character_ids.end(),
                                 linkage.character_id) != clip.loaded_character_ids.end() ||
                       std::find(clip.loaded_sound_ids.begin(),
                                 clip.loaded_sound_ids.end(),
                                 linkage.character_id) != clip.loaded_sound_ids.end();
            }),
        g_state.symbol_linkages.end());
    clip.loaded_character_ids.clear();
    clip.loaded_bitmap_ids.clear();
    clip.loaded_sound_ids.clear();
    clip.timeline_children.clear();
    clip.draw_state = AVM1DrawState{};
    clip.attached_bitmap = avm1_undefined();
    clip.playing = false;
    clip.last_synced_frame = -1;
    clip.is_v14_node = false;
    clip.standalone_symbol = false;
    g_state.has_v14_tree = !g_state.v14_sprites.empty();
    if (tid > 0 && clip.dynamic) {
        clip.character_id = 0;
        clip.total_frames = 1;
        clip.current_frame = 0;
    }
}

static bool avm1_local_movie_paths(
    const std::string &url, std::string *timeline_path, std::string *asset_root)
{
    if (!timeline_path || !asset_root || url.empty() || url.size() > 240 ||
        url.find_first_of("\\:?%#") != std::string::npos) {
        return false;
    }
    std::string relative = url;
    if (relative.compare(0, 7, "movies/") == 0) relative.erase(0, 7);
    const std::string suffix = "/timeline.bin";
    if (relative.size() > suffix.size() &&
        relative.compare(relative.size() - suffix.size(), suffix.size(), suffix) == 0) {
        relative.resize(relative.size() - suffix.size());
    }
    if (relative.empty() || relative.front() == '/' || relative.back() == '/') return false;
    size_t segment_start = 0;
    for (size_t i = 0; i <= relative.size(); ++i) {
        if (i != relative.size() && relative[i] != '/') {
            const unsigned char ch = (unsigned char)relative[i];
            if (!(isalnum(ch) || ch == '_' || ch == '-' || ch == '.')) return false;
            continue;
        }
        const std::string segment = relative.substr(segment_start, i - segment_start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        segment_start = i + 1;
    }
    *asset_root = "romfs:/movies/" + relative;
    *timeline_path = *asset_root + "/timeline.bin";
    return true;
}

static uint16_t allocate_dynamic_id(
    uint32_t *next_id, const std::set<uint16_t> &used_ids)
{
    while (*next_id > 0) {
        const uint16_t candidate = (uint16_t)*next_id;
        --*next_id;
        if (used_ids.find(candidate) == used_ids.end()) return candidate;
    }
    return 0;
}

bool avm1_load_movie_into(const std::string &url, const AVM1Value &target)
{
    if (url.empty()) {
        avm1_unload_movie(target);
        return true;
    }
    std::string timeline_path, asset_root;
    if (target.type != AVM1ValueType::MovieClip ||
        target.object_id == 0 ||
        target.object_id >= g_state.avm1_movieclips.size() ||
        !avm1_local_movie_paths(url, &timeline_path, &asset_root)) {
        avm1_note_gap("loadMovie: invalid target or non-local F3DT path");
        if (target.type == AVM1ValueType::MovieClip)
            avm1_call_member(target, "onLoad", {avm1_boolean(false)});
        return false;
    }

    RuntimeState saved_state = std::move(g_state);
    g_state = RuntimeState{};
    g_state.initialized = saved_state.initialized;
    g_state.config = saved_state.config;
    g_state.hooks = saved_state.hooks;
    const int load_result = load_movie_impl(timeline_path.c_str());
    RuntimeState loaded_state = std::move(g_state);
    g_state = std::move(saved_state);
    f3d_platform_set_stage_size(g_state.stage_width, g_state.stage_height);
    if (load_result != 0 || !loaded_state.has_v14_tree ||
        loaded_state.v14_sprites.find(0) == loaded_state.v14_sprites.end()) {
        avm1_note_gap("loadMovie: local F3DT load failed");
        avm1_call_member(target, "onLoad", {avm1_boolean(false)});
        return false;
    }

    std::set<uint16_t> used_characters;
    std::set<uint16_t> used_sounds;
    for (const auto &entry : g_state.v14_graphics) used_characters.insert(entry.first);
    for (const auto &entry : g_state.v14_edit_texts) used_characters.insert(entry.first);
    for (const auto &entry : g_state.v14_buttons) used_characters.insert(entry.first);
    for (const auto &entry : g_state.v14_sprites) used_characters.insert(entry.first);
    for (const F3DSymbol &symbol : g_state.symbols)
        used_characters.insert(symbol.character_id);
    for (const F3DLinkage &linkage : g_state.symbol_linkages)
        used_characters.insert(linkage.character_id);
    for (const AVM1MovieClip &clip : g_state.avm1_movieclips)
        if (clip.character_id) used_characters.insert(clip.character_id);
    for (const auto &entry : g_state.sound_asset_file_ids)
        used_sounds.insert(entry.first);
    for (const F3DFrame &frame : g_state.frames)
        for (const F3DFrame::SoundEvent &event : frame.sounds)
            used_sounds.insert(event.id);
    for (const auto &entry : g_state.v14_sprites)
        for (const F3DSpriteFrameDef &frame : entry.second.frames)
            for (const F3DFrame::SoundEvent &event : frame.sounds)
                used_sounds.insert(event.id);

    std::map<uint16_t, uint16_t> character_ids;
    std::map<uint16_t, uint16_t> sound_ids;
    std::set<uint16_t> source_bitmap_ids;
    std::vector<uint16_t> imported_character_ids;
    std::vector<uint16_t> imported_bitmap_ids;
    std::vector<uint16_t> imported_sound_ids;
    bool ids_valid = true;
    auto character_id = [&](uint16_t source_id) -> uint16_t {
        auto found = character_ids.find(source_id);
        if (found != character_ids.end()) return found->second;
        uint16_t allocated = allocate_dynamic_id(
            &g_next_dynamic_character_id, used_characters);
        if (!allocated) {
            ids_valid = false;
            return 0;
        }
        used_characters.insert(allocated);
        character_ids[source_id] = allocated;
        imported_character_ids.push_back(allocated);
        return allocated;
    };
    auto sound_id = [&](uint16_t source_id) -> uint16_t {
        if (!source_id) return 0;
        auto found = sound_ids.find(source_id);
        if (found != sound_ids.end()) return found->second;
        uint16_t allocated = allocate_dynamic_id(&g_next_dynamic_sound_id, used_sounds);
        if (!allocated) {
            ids_valid = false;
            return 0;
        }
        used_sounds.insert(allocated);
        sound_ids[source_id] = allocated;
        imported_sound_ids.push_back(allocated);
        return allocated;
    };

    for (const auto &entry : loaded_state.v14_graphics) {
        character_id(entry.first);
        if (entry.second.is_bitmap) {
            character_id(entry.second.bitmap_id);
            source_bitmap_ids.insert(entry.second.bitmap_id);
        }
    }
    for (const auto &entry : loaded_state.v14_edit_texts) character_id(entry.first);
    for (const auto &entry : loaded_state.v14_buttons) {
        character_id(entry.first);
        for (const F3DButtonRecordDef &record : entry.second.records)
            character_id(record.character_id);
    }
    for (const auto &entry : loaded_state.v14_sprites) {
        character_id(entry.first);
        for (const F3DSpriteFrameDef &frame : entry.second.frames) {
            for (const F3DFrame::SoundEvent &event : frame.sounds)
                sound_id(event.id);
            for (const F3DPlacementDef &placement : frame.placements)
                character_id(placement.character_id);
        }
    }
    for (const F3DSymbol &symbol : loaded_state.symbols) {
        character_id(symbol.character_id);
        for (const F3DSymbolFrame &frame : symbol.frames)
            for (const F3DRect &rect : frame.rectangles) {
                if (rect.is_bitmap) {
                    character_id(rect.bitmap_id);
                    source_bitmap_ids.insert(rect.bitmap_id);
                }
            }
    }
    for (const F3DFrame &frame : loaded_state.frames) {
        for (const F3DRect &rect : frame.rectangles) {
            if (rect.is_bitmap) {
                character_id(rect.bitmap_id);
                source_bitmap_ids.insert(rect.bitmap_id);
            }
        }
        for (const F3DFrame::SoundEvent &event : frame.sounds)
            sound_id(event.id);
    }
    const auto source_root = loaded_state.v14_sprites.find(0);
    const F3DSpriteDef &root_sprite = source_root->second;
    if (root_sprite.frames.empty()) ids_valid = false;

    for (const F3DLinkage &linkage : loaded_state.symbol_linkages) {
        char sound_path[512];
        const int length = snprintf(sound_path, sizeof(sound_path),
            "%s/sounds/%u.wav", asset_root.c_str(), (unsigned)linkage.character_id);
        FILE *sound_file = length > 0 && (size_t)length < sizeof(sound_path)
            ? f3d_platform_open(sound_path, "rb") : NULL;
        if (sound_file) {
            fclose(sound_file);
            sound_id(linkage.character_id);
        } else {
            character_id(linkage.character_id);
        }
    }
    if (!ids_valid) {
        avm1_note_gap("loadMovie: local F3DT exceeds available symbol IDs");
        avm1_call_member(target, "onLoad", {avm1_boolean(false)});
        return false;
    }

    std::map<uint16_t, F3DGraphicDef> graphics_to_add;
    for (const auto &entry : loaded_state.v14_graphics) {
        F3DGraphicDef graphic = entry.second;
        graphic.character_id = character_id(entry.first);
        if (graphic.is_bitmap) graphic.bitmap_id = character_id(graphic.bitmap_id);
        graphics_to_add[graphic.character_id] = graphic;
    }
    std::map<uint16_t, F3DEditTextDef> edit_texts_to_add;
    for (const auto &entry : loaded_state.v14_edit_texts) {
        F3DEditTextDef definition = entry.second;
        definition.character_id = character_id(entry.first);
        edit_texts_to_add[definition.character_id] = std::move(definition);
    }
    std::map<uint16_t, F3DButtonDef> buttons_to_add;
    for (const auto &entry : loaded_state.v14_buttons) {
        F3DButtonDef definition = entry.second;
        definition.character_id = character_id(entry.first);
        for (F3DButtonRecordDef &record : definition.records)
            record.character_id = character_id(record.character_id);
        buttons_to_add[definition.character_id] = std::move(definition);
    }
    std::map<uint16_t, F3DSpriteDef> sprites_to_add;
    for (const auto &entry : loaded_state.v14_sprites) {
        F3DSpriteDef definition = entry.second;
        definition.character_id = character_id(entry.first);
        for (F3DSpriteFrameDef &frame : definition.frames) {
            for (F3DFrame::SoundEvent &event : frame.sounds)
                event.id = sound_id(event.id);
            for (F3DPlacementDef &placement : frame.placements)
                placement.character_id = character_id(placement.character_id);
        }
        sprites_to_add[definition.character_id] = std::move(definition);
    }
    std::vector<F3DSymbol> symbols_to_add;
    for (const F3DSymbol &source_symbol : loaded_state.symbols) {
        F3DSymbol symbol = source_symbol;
        symbol.character_id = character_id(source_symbol.character_id);
        for (F3DSymbolFrame &frame : symbol.frames) {
            for (F3DRect &rect : frame.rectangles) {
                if (rect.is_bitmap) rect.bitmap_id = character_id(rect.bitmap_id);
            }
        }
        symbols_to_add.push_back(std::move(symbol));
    }
    F3DSymbol root_symbol = {};
    root_symbol.character_id = character_id(0);
    root_symbol.init_actions = root_sprite.init_actions;
    for (const F3DFrame &source_frame : loaded_state.frames) {
        F3DSymbolFrame frame = {};
        for (const F3DRect &source_rect : source_frame.rectangles) {
            F3DRect rect = source_rect;
            if (rect.is_bitmap) rect.bitmap_id = character_id(rect.bitmap_id);
            rect.context_id = 0;
            frame.rectangles.push_back(rect);
        }
        for (const F3DFrame::ActionScript &action : source_frame.action_scripts)
            frame.action_scripts.push_back({(uint8_t)(action.flags & 1), action.bytecode});
        root_symbol.frames.push_back(std::move(frame));
    }
    symbols_to_add.push_back(std::move(root_symbol));
    std::vector<F3DLinkage> linkages_to_add;
    for (const F3DLinkage &linkage : loaded_state.symbol_linkages) {
        F3DLinkage copy = linkage;
        auto sound = sound_ids.find(linkage.character_id);
        copy.character_id = sound != sound_ids.end()
            ? sound->second : character_id(linkage.character_id);
        linkages_to_add.push_back(std::move(copy));
    }

    AVM1Value target_value = target;
    avm1_unload_movie(target_value);
    g_state.v14_graphics.insert(graphics_to_add.begin(), graphics_to_add.end());
    g_state.v14_edit_texts.insert(edit_texts_to_add.begin(), edit_texts_to_add.end());
    g_state.v14_buttons.insert(buttons_to_add.begin(), buttons_to_add.end());
    g_state.v14_sprites.insert(sprites_to_add.begin(), sprites_to_add.end());
    g_state.has_v14_tree = !g_state.v14_sprites.empty();
    g_state.symbols.insert(g_state.symbols.end(), symbols_to_add.begin(), symbols_to_add.end());
    rebuild_symbol_index();
    for (const F3DLinkage &linkage : linkages_to_add) {
        const bool duplicate_name = std::any_of(
            g_state.symbol_linkages.begin(), g_state.symbol_linkages.end(),
            [&linkage](const F3DLinkage &existing) {
                return existing.name == linkage.name;
            });
        if (!duplicate_name) g_state.symbol_linkages.push_back(linkage);
    }
    for (uint16_t source_id : source_bitmap_ids) {
        const uint16_t imported_id = character_id(source_id);
        g_state.bitmap_asset_roots[imported_id] = asset_root;
        g_state.bitmap_asset_file_ids[imported_id] = source_id;
        imported_bitmap_ids.push_back(imported_id);
    }
    for (const auto &entry : sound_ids) {
        g_state.sound_asset_roots[entry.second] = asset_root;
        g_state.sound_asset_file_ids[entry.second] = entry.first;
    }

    avm1_unindex_dynamic_clip(target.object_id);
    AVM1MovieClip &clip = g_state.avm1_movieclips[target.object_id];
    clip.character_id = character_id(0);
    clip.kind = 1;
    clip.dynamic = true;
    clip.is_v14_node = g_state.has_v14_tree;
    clip.standalone_symbol = !g_state.has_v14_tree;
    clip.current_frame = 0;
    clip.total_frames = (uint32_t)root_sprite.frames.size();
    clip.labels = root_sprite.labels;
    clip.playing = true;
    clip.removed = false;
    clip.last_synced_frame = -1;
    clip.loaded_character_ids = std::move(imported_character_ids);
    clip.loaded_bitmap_ids = std::move(imported_bitmap_ids);
    clip.loaded_sound_ids = std::move(imported_sound_ids);
    avm1_index_dynamic_clip(target.object_id);
    if (clip.is_v14_node) v14_sync_clip_frame(target.object_id, 0, true);
    avm1_call_member(target, "onLoad", {avm1_boolean(true)});
    return true;
}

static uint32_t avm1_lerp_rgba(uint32_t c0, uint32_t c1, double t)
{
    t = std::max(0.0, std::min(1.0, t));
    uint32_t r = (uint32_t)llround(((c0 >> 24) & 0xFF) * (1.0 - t) + ((c1 >> 24) & 0xFF) * t);
    uint32_t g = (uint32_t)llround(((c0 >> 16) & 0xFF) * (1.0 - t) + ((c1 >> 16) & 0xFF) * t);
    uint32_t b = (uint32_t)llround(((c0 >> 8) & 0xFF) * (1.0 - t) + ((c1 >> 8) & 0xFF) * t);
    uint32_t a = (uint32_t)llround((c0 & 0xFF) * (1.0 - t) + (c1 & 0xFF) * t);
    return (r << 24) | (g << 16) | (b << 8) | a;
}

static uint32_t avm1_eval_gradient_color(const AVM1DrawGradient &grad, double x, double y,
                                         double min_x, double min_y, double max_x, double max_y)
{
    if (grad.colors.empty()) return 0x000000FFu;
    if (grad.colors.size() == 1) return grad.colors[0];
    double gx = 0.0, gy = 0.0;
    if (grad.has_matrix) {
        const double det = (double)grad.matrix.a * grad.matrix.d - (double)grad.matrix.b * grad.matrix.c;
        if (fabs(det) > 1e-9) {
            const double dx = x - grad.matrix.tx;
            const double dy = y - grad.matrix.ty;
            gx = ((double)grad.matrix.d * dx - (double)grad.matrix.c * dy) / (det * 819.2);
            gy = (-(double)grad.matrix.b * dx + (double)grad.matrix.a * dy) / (det * 819.2);
        }
    } else {
        const double w = std::max(1.0, max_x - min_x);
        const double h = std::max(1.0, max_y - min_y);
        gx = ((x - min_x) / w) * 2.0 - 1.0;
        gy = ((y - min_y) / h) * 2.0 - 1.0;
    }
    double t = grad.radial
        ? std::max(0.0, std::min(1.0, hypot(gx - grad.focal, gy)))
        : std::max(0.0, std::min(1.0, (gx + 1.0) * 0.5));
    const uint8_t pos = (uint8_t)llround(t * 255.0);
    if (pos <= grad.ratios.front()) return grad.colors.front();
    if (pos >= grad.ratios.back()) return grad.colors.back();
    for (size_t i = 0; i + 1 < grad.colors.size(); ++i) {
        const uint8_t r0 = grad.ratios[i];
        const uint8_t r1 = grad.ratios[i + 1];
        if (pos <= r1) {
            const double span = (double)(r1 - r0);
            const double local_t = span > 0.0 ? (double)(pos - r0) / span : 0.0;
            return avm1_lerp_rgba(grad.colors[i], grad.colors[i + 1], local_t);
        }
    }
    return grad.colors.back();
}

void avm1_draw_line_seg(AVM1DrawState *ds, double x0, double y0, double x1, double y1)
{
    if (!ds->has_line || ds->quads.size() >= 8192) return;
    double dx = x1 - x0, dy = y1 - y0;
    double len = hypot(dx, dy);
    if (len < 1e-6) return;
    double half_w = std::max(0.5, (double)ds->line_thickness * 0.5);
    double nx = -dy / len * half_w;
    double ny = dx / len * half_w;
    if (ds->line_grad.active && ds->line_grad.colors.size() >= 2) {
        const int segs = 8;
        const double min_x = std::min(x0, x1), max_x = std::max(x0, x1);
        const double min_y = std::min(y0, y1), max_y = std::max(y0, y1);
        for (int s = 0; s < segs && ds->quads.size() < 8192; ++s) {
            double t0 = (double)s / segs;
            double t1 = (double)(s + 1) / segs;
            double sx0 = x0 + dx * t0, sy0 = y0 + dy * t0;
            double sx1 = x0 + dx * t1, sy1 = y0 + dy * t1;
            AVM1DrawQuad q = {};
            q.x[0] = (float)(sx0 + nx); q.y[0] = (float)(sy0 + ny);
            q.x[1] = (float)(sx1 + nx); q.y[1] = (float)(sy1 + ny);
            q.x[2] = (float)(sx1 - nx); q.y[2] = (float)(sy1 - ny);
            q.x[3] = (float)(sx0 - nx); q.y[3] = (float)(sy0 - ny);
            q.color = avm1_eval_gradient_color(ds->line_grad, (sx0 + sx1) * 0.5, (sy0 + sy1) * 0.5,
                                               min_x, min_y, max_x, max_y);
            ds->quads.push_back(q);
        }
        return;
    }
    AVM1DrawQuad q = {};
    q.x[0] = (float)(x0 + nx); q.y[0] = (float)(y0 + ny);
    q.x[1] = (float)(x1 + nx); q.y[1] = (float)(y1 + ny);
    q.x[2] = (float)(x1 - nx); q.y[2] = (float)(y1 - ny);
    q.x[3] = (float)(x0 - nx); q.y[3] = (float)(y0 - ny);
    q.color = ds->line_color;
    ds->quads.push_back(q);
}

void avm1_draw_flush_fill(AVM1DrawState *ds)
{
    std::vector<std::pair<double, double>> pts;
    pts.reserve(ds->fill_points.size());
    for (const auto &p : ds->fill_points) {
        if (pts.empty() || fabs(p.first - pts.back().first) > 1e-6 ||
            fabs(p.second - pts.back().second) > 1e-6) {
            pts.push_back(p);
        }
    }
    if (pts.size() >= 2 && fabs(pts.front().first - pts.back().first) < 1e-6 &&
        fabs(pts.front().second - pts.back().second) < 1e-6) {
        pts.pop_back();
    }
    ds->fill_points.clear();
    if (!ds->has_fill || pts.size() < 3) return;

    double area = 0.0;
    for (size_t i = 0; i < pts.size(); ++i) {
        size_t j = (i + 1) % pts.size();
        area += pts[i].first * pts[j].second - pts[j].first * pts[i].second;
    }
    const double sign = area >= 0.0 ? 1.0 : -1.0;

    auto cross = [](const std::pair<double, double> &a,
                    const std::pair<double, double> &b,
                    const std::pair<double, double> &c) {
        return (b.first - a.first) * (c.second - a.second) -
               (b.second - a.second) * (c.first - a.first);
    };
    auto in_tri = [&](const std::pair<double, double> &p,
                      const std::pair<double, double> &a,
                      const std::pair<double, double> &b,
                      const std::pair<double, double> &c) {
        double c1 = cross(a, b, p) * sign;
        double c2 = cross(b, c, p) * sign;
        double c3 = cross(c, a, p) * sign;
        return c1 >= -1e-9 && c2 >= -1e-9 && c3 >= -1e-9;
    };

    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();
    for (const auto &p : pts) {
        min_x = std::min(min_x, p.first);
        min_y = std::min(min_y, p.second);
        max_x = std::max(max_x, p.first);
        max_y = std::max(max_y, p.second);
    }

    struct Tri { double x0, y0, x1, y1, x2, y2; };
    std::vector<Tri> tris;
    std::vector<size_t> idx(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) idx[i] = i;

    while (idx.size() >= 3 && tris.size() < 4096) {
        bool clipped = false;
        const size_t m = idx.size();
        for (size_t i = 0; i < m; ++i) {
            size_t ip = idx[(i + m - 1) % m];
            size_t ic = idx[i];
            size_t in = idx[(i + 1) % m];
            if (cross(pts[ip], pts[ic], pts[in]) * sign <= 1e-9) continue;
            bool empty = true;
            for (size_t k = 0; k < m; ++k) {
                size_t ik = idx[k];
                if (ik == ip || ik == ic || ik == in) continue;
                if (in_tri(pts[ik], pts[ip], pts[ic], pts[in])) { empty = false; break; }
            }
            if (!empty) continue;
            tris.push_back({pts[ip].first, pts[ip].second,
                            pts[ic].first, pts[ic].second,
                            pts[in].first, pts[in].second});
            idx.erase(idx.begin() + (ptrdiff_t)i);
            clipped = true;
            break;
        }
        if (!clipped) {
            for (size_t i = 1; i + 1 < idx.size() && tris.size() < 4096; ++i) {
                tris.push_back({pts[idx[0]].first, pts[idx[0]].second,
                                pts[idx[i]].first, pts[idx[i]].second,
                                pts[idx[i + 1]].first, pts[idx[i + 1]].second});
            }
            break;
        }
    }

    if (ds->fill_is_bitmap && ds->fill_bitmap_id >= 0 &&
        (size_t)ds->fill_bitmap_id < g_state.bitmap_datas.size() &&
        !g_state.bitmap_datas[(size_t)ds->fill_bitmap_id].disposed &&
        !g_state.bitmap_datas[(size_t)ds->fill_bitmap_id].pixels.empty()) {
        const AVM1BitmapData &bmp = g_state.bitmap_datas[(size_t)ds->fill_bitmap_id];
        const int32_t bw = bmp.width, bh = bmp.height;
        const double det = (double)ds->fill_bitmap_matrix.a * ds->fill_bitmap_matrix.d -
                           (double)ds->fill_bitmap_matrix.b * ds->fill_bitmap_matrix.c;
        const double w = std::max(1.0, max_x - min_x);
        const double h = std::max(1.0, max_y - min_y);
        const double step = std::max(1.0, ceil(std::max(w, h) / 48.0));
        auto sample_bmp = [&](double sx, double sy) -> uint32_t {
            double u = sx, v = sy;
            if (fabs(det) > 1e-9) {
                double dx = sx - ds->fill_bitmap_matrix.tx;
                double dy = sy - ds->fill_bitmap_matrix.ty;
                u = ((double)ds->fill_bitmap_matrix.d * dx - (double)ds->fill_bitmap_matrix.c * dy) / det;
                v = (-(double)ds->fill_bitmap_matrix.b * dx + (double)ds->fill_bitmap_matrix.a * dy) / det;
            }
            int32_t ix = (int32_t)floor(u);
            int32_t iy = (int32_t)floor(v);
            if (ds->fill_bitmap_repeat) {
                ix = ((ix % bw) + bw) % bw;
                iy = ((iy % bh) + bh) % bh;
            } else {
                ix = std::max<int32_t>(0, std::min(bw - 1, ix));
                iy = std::max<int32_t>(0, std::min(bh - 1, iy));
            }
            uint32_t argb = bmp.pixels[(size_t)iy * (size_t)bw + (size_t)ix];
            return ((argb & 0xFFFFFFu) << 8) | ((argb >> 24) & 0xFFu);
        };
        auto point_in_tris = [&](double px, double py) -> bool {
            std::pair<double, double> p = {px, py};
            for (const Tri &t : tris) {
                double a_s = cross({t.x0, t.y0}, {t.x1, t.y1}, {t.x2, t.y2}) >= 0.0 ? 1.0 : -1.0;
                double c1 = cross({t.x0, t.y0}, {t.x1, t.y1}, p) * a_s;
                double c2 = cross({t.x1, t.y1}, {t.x2, t.y2}, p) * a_s;
                double c3 = cross({t.x2, t.y2}, {t.x0, t.y0}, p) * a_s;
                if (c1 >= -1e-6 && c2 >= -1e-6 && c3 >= -1e-6) return true;
            }
            return false;
        };
        for (double py = min_y; py < max_y && ds->quads.size() < 8192; py += step) {
            double cy = py + step * 0.5;
            bool in_run = false;
            double run_x0 = 0.0;
            uint32_t run_col = 0;
            for (double px = min_x; px < max_x && ds->quads.size() < 8192; px += step) {
                double cx = px + step * 0.5;
                bool inside = point_in_tris(cx, cy);
                uint32_t col = inside ? sample_bmp(cx, cy) : 0u;
                if (inside && (col & 0xFFu) != 0) {
                    if (!in_run) {
                        in_run = true;
                        run_x0 = px;
                        run_col = col;
                    } else if (col != run_col) {
                        AVM1DrawQuad q = {};
                        q.x[0] = (float)run_x0; q.y[0] = (float)py;
                        q.x[1] = (float)px;     q.y[1] = (float)py;
                        q.x[2] = (float)px;     q.y[2] = (float)std::min(max_y, py + step);
                        q.x[3] = (float)run_x0; q.y[3] = q.y[2];
                        q.color = run_col;
                        ds->quads.push_back(q);
                        run_x0 = px;
                        run_col = col;
                    }
                } else if (in_run) {
                    AVM1DrawQuad q = {};
                    q.x[0] = (float)run_x0; q.y[0] = (float)py;
                    q.x[1] = (float)px;     q.y[1] = (float)py;
                    q.x[2] = (float)px;     q.y[2] = (float)std::min(max_y, py + step);
                    q.x[3] = (float)run_x0; q.y[3] = q.y[2];
                    q.color = run_col;
                    ds->quads.push_back(q);
                    in_run = false;
                }
            }
            if (in_run && ds->quads.size() < 8192) {
                AVM1DrawQuad q = {};
                q.x[0] = (float)run_x0; q.y[0] = (float)py;
                q.x[1] = (float)max_x;  q.y[1] = (float)py;
                q.x[2] = (float)max_x;  q.y[2] = (float)std::min(max_y, py + step);
                q.x[3] = (float)run_x0; q.y[3] = q.y[2];
                q.color = run_col;
                ds->quads.push_back(q);
            }
        }
        return;
    }

    if (ds->fill_grad.active && ds->fill_grad.colors.size() >= 2) {
        const int N = 4;
        auto bary = [](const Tri &t, double u, double v) -> std::pair<double, double> {
            double w = 1.0 - u - v;
            return {w * t.x0 + u * t.x1 + v * t.x2, w * t.y0 + u * t.y1 + v * t.y2};
        };
        auto emit_tri = [&](std::pair<double, double> a, std::pair<double, double> b, std::pair<double, double> c) {
            if (ds->quads.size() >= 8192) return;
            AVM1DrawQuad q = {};
            q.x[0] = (float)a.first; q.y[0] = (float)a.second;
            q.x[1] = (float)b.first; q.y[1] = (float)b.second;
            q.x[2] = (float)c.first; q.y[2] = (float)c.second;
            q.x[3] = q.x[0];         q.y[3] = q.y[0];
            q.color = avm1_eval_gradient_color(
                ds->fill_grad,
                (a.first + b.first + c.first) / 3.0,
                (a.second + b.second + c.second) / 3.0,
                min_x, min_y, max_x, max_y);
            ds->quads.push_back(q);
        };
        for (const Tri &t : tris) {
            for (int i = 0; i < N; ++i) {
                for (int j = 0; j < N - i; ++j) {
                    double u0 = (double)i / N, v0 = (double)j / N;
                    double u1 = (double)(i + 1) / N, v1 = (double)j / N;
                    double u2 = (double)i / N, v2 = (double)(j + 1) / N;
                    emit_tri(bary(t, u0, v0), bary(t, u1, v1), bary(t, u2, v2));
                    if (i + j + 1 < N) {
                        double u3 = (double)(i + 1) / N, v3 = (double)(j + 1) / N;
                        emit_tri(bary(t, u1, v1), bary(t, u3, v3), bary(t, u2, v2));
                    }
                }
            }
        }
        return;
    }

    for (const Tri &t : tris) {
        if (ds->quads.size() >= 8192) break;
        AVM1DrawQuad q = {};
        q.x[0] = (float)t.x0; q.y[0] = (float)t.y0;
        q.x[1] = (float)t.x1; q.y[1] = (float)t.y1;
        q.x[2] = (float)t.x2; q.y[2] = (float)t.y2;
        q.x[3] = q.x[0];      q.y[3] = q.y[0];
        q.color = ds->fill_color;
        ds->quads.push_back(q);
    }
}

// Minuteries setInterval / clearInterval.
uint32_t avm1_add_timer(const std::vector<AVM1Value> &args, bool repeat)
{
    if (args.size() < 2 || g_state.timers.size() >= 64) return 0;
    AVM1Timer timer;
    size_t first_extra = 2;
    double interval = 0;
    if (args[0].type == AVM1ValueType::Function) {
        timer.function = args[0];
        interval = avm1_to_number(args[1]);
        timer.target = avm1_undefined();
    } else if (args.size() >= 3 && avm1_to_string(args[1], &timer.method)) {
        timer.target = args[0];
        interval = avm1_to_number(args[2]);
        first_extra = 3;
    } else {
        return 0;
    }
    timer.interval = isfinite(interval) && interval > 1 ? (uint32_t)std::min(interval, 3600000.0) : 1;
    timer.due = f3d_platform_milliseconds() + timer.interval;
    timer.repeat = repeat;
    timer.id = ++g_state.next_timer_id;
    for (size_t i = first_extra; i < args.size(); ++i) timer.arguments.push_back(args[i]);
    g_state.timers.push_back(timer);
    return timer.id;
}

void avm1_clear_timer(uint32_t id)
{
    for (auto it = g_state.timers.begin(); it != g_state.timers.end(); ++it) {
        if (it->id == id) { g_state.timers.erase(it); return; }
    }
}

bool avm1_fire_due_timers()
{
    const double now_ms = avm1_now_ms();
    std::vector<uint32_t> completed_sounds;
    for (size_t oi = 0; oi < g_state.avm1_objects.size(); ++oi) {
        const AVM1Object &obj = g_state.avm1_objects[oi];
        if (obj.native_class != "Sound") continue;
        auto pl = obj.properties.find("__playing");
        if (pl == obj.properties.end() || !avm1_to_boolean(pl->second)) continue;
        auto dur = obj.properties.find("__duration");
        if (dur == obj.properties.end()) continue;
        const double d = avm1_to_number(dur->second);
        if (!isfinite(d) || d <= 0.0) continue;
        auto lp = obj.properties.find("__loops");
        const double loops = (lp != obj.properties.end() && isfinite(avm1_to_number(lp->second)))
            ? std::max(1.0, avm1_to_number(lp->second)) : 1.0;
        auto st = obj.properties.find("__start_ms");
        auto off = obj.properties.find("__offset_ms");
        const double started = (st != obj.properties.end()) ? avm1_to_number(st->second) : now_ms;
        const double offset = (off != obj.properties.end()) ? avm1_to_number(off->second) : 0.0;
        if (now_ms >= started && (now_ms - started) + offset >= d * loops) {
            completed_sounds.push_back((uint32_t)oi);
        }
    }
    for (uint32_t oi : completed_sounds) {
        if (oi >= g_state.avm1_objects.size()) continue;
        g_state.avm1_objects[oi].properties["__playing"] = avm1_boolean(false);
        g_state.avm1_objects[oi].properties["__offset_ms"] = avm1_number(0.0);
        if (!avm1_call_member(avm1_object_ref(oi), "onSoundComplete", {})) return false;
    }

    if (g_state.timers.empty()) return true;
    const uint32_t now = f3d_platform_milliseconds();
    std::vector<uint32_t> due_ids;
    for (const AVM1Timer &timer : g_state.timers) {
        if ((int32_t)(now - timer.due) >= 0) due_ids.push_back(timer.id);
    }
    for (uint32_t id : due_ids) {
        AVM1Timer timer;
        bool found = false;
        for (AVM1Timer &candidate : g_state.timers) {
            if (candidate.id != id) continue;
            timer = candidate;
            if (candidate.repeat) {
                candidate.due += candidate.interval;
                if ((int32_t)(now - candidate.due) >= 0) candidate.due = now + candidate.interval;
            }
            found = true;
            break;
        }
        if (!found) continue;
        if (!timer.repeat) avm1_clear_timer(id);
        AVM1Value callable = timer.function;
        if (timer.function.type != AVM1ValueType::Function) {
            if (!avm1_get_member(timer.target, timer.method, &callable)) return false;
        }
        AVM1Value ignored;
        if (!avm1_call_value(callable, timer.target, timer.arguments, &ignored)) return false;
    }
    return true;
}

// Télémétrie : une méthode absente de ces listes est consignée dans le rapport de compatibilité.
bool avm1_name_in(const std::string &name, const char *const *list, size_t count)
{
    for (size_t i = 0; i < count; ++i) if (name == list[i]) return true;
    return false;
}
#define F3D_NAME_IN(name, ...) \
    ([&]() { static const char *const list[] = {__VA_ARGS__}; \
             return avm1_name_in(name, list, sizeof(list) / sizeof(list[0])); }())

std::string avm1_describe(const AVM1Value &object)
{
    switch (object.type) {
    case AVM1ValueType::String: return "String";
    case AVM1ValueType::Number: return "Number";
    case AVM1ValueType::Boolean: return "Boolean";
    case AVM1ValueType::Function: return "Function";
    case AVM1ValueType::MovieClip: return "MovieClip";
    case AVM1ValueType::Object:
        if (object.object_id < g_state.avm1_objects.size()) {
            const AVM1Object &o = g_state.avm1_objects[object.object_id];
            if (!o.native_class.empty()) return o.native_class;
            if (o.is_array) return "Array";
            if (o.is_math) return "Math";
        }
        return "Object";
    default: return "undefined";
    }
}

bool avm1_method_known(const AVM1Value &object, const std::string &method)
{
    const std::string kind = avm1_describe(object);
    if (method == "toString" || method == "valueOf" || method == "hasOwnProperty" ||
        method == "addProperty" || method == "watch" || method == "unwatch") return true;
    if (kind == "String") return F3D_NAME_IN(method, "toLowerCase", "toUpperCase", "indexOf",
        "lastIndexOf", "charAt", "charCodeAt", "substring", "substr", "slice", "split", "concat");
    if (kind == "Array") return F3D_NAME_IN(method, "push", "pop", "join", "shift", "unshift",
        "reverse", "slice", "concat", "indexOf", "lastIndexOf", "sort", "sortOn", "splice");
    if (kind == "Math") return F3D_NAME_IN(method, "abs", "acos", "asin", "atan", "atan2", "ceil",
        "cos", "exp", "floor", "log", "max", "min", "pow", "random", "round", "sin", "sqrt", "tan");
    if (kind == "MovieClip") return F3D_NAME_IN(method, "play", "stop", "nextFrame", "prevFrame",
        "gotoAndPlay", "gotoAndStop", "getNextHighestDepth", "getDepth", "createEmptyMovieClip",
        "duplicateMovieClip", "removeMovieClip", "attachMovie", "swapDepths", "getBounds", "getRect",
        "hitTest", "addListener", "removeListener", "broadcastMessage",
        "localToGlobal", "globalToLocal", "startDrag", "stopDrag", "getBytesLoaded", "getBytesTotal",
        "getSWFVersion", "getInstanceAtDepth", "addProperty", "createTextField", "removeTextField",
        "setTextFormat", "getTextFormat", "setNewTextFormat", "getNewTextFormat", "replaceSel",
        "replaceText", "clear", "lineStyle", "lineGradientStyle", "beginFill", "beginGradientFill",
        "beginBitmapFill", "moveTo", "lineTo", "curveTo",
        "endFill", "attachBitmap", "loadMovie", "unloadMovie", "getURL", "setMask", "getTextSnapshot");
    if (kind == "Function") return method == "call" || method == "apply";
    if (kind == "Number") return F3D_NAME_IN(method, "toString", "toLocaleString",
        "valueOf", "toFixed", "toExponential", "toPrecision");
    if (kind == "Boolean") return F3D_NAME_IN(method, "toString", "toLocaleString",
        "valueOf");
    // Objets natifs : leurs méthodes sont connues si avm1_call_native_method les a traitées.
    return kind == "Object";
}

bool avm1_context_belongs_to(uint16_t candidate, uint32_t root)
{
    if (root == 0) return true;
    if (root < g_state.avm1_movieclips.size() &&
        g_state.avm1_movieclips[root].dynamic) {
        root = g_state.avm1_movieclips[root].source_context_id;
    }
    for (size_t guard = 0; guard < g_state.avm1_movieclips.size(); ++guard) {
        if (candidate == root) return true;
        if (candidate >= g_state.avm1_movieclips.size()) return false;
        uint16_t parent = (uint16_t)g_state.avm1_movieclips[candidate].parent_id;
        if (parent == candidate || parent == 0) return false;
        candidate = parent;
    }
    return false;
}

bool avm1_movieclip_bounds(uint32_t context_id, double *left, double *top, double *right, double *bottom)
{
    if (g_state.has_v14_tree) {
        return v14_compute_clip_bounds(context_id, true, false, left, top, right, bottom);
    }
    if (g_state.frames.empty() || g_state.current_frame >= g_state.frames.size()) return false;
    if (context_id >= g_state.avm1_movieclips.size() ||
        g_state.avm1_movieclips[context_id].removed ||
        !g_state.avm1_movieclips[context_id].visible) return false;
    const AVM1MovieClip &requested_clip = g_state.avm1_movieclips[context_id];
    if (requested_clip.standalone_symbol) {
        const F3DSymbol *symbol = find_symbol(requested_clip.character_id);
        if (!symbol || symbol->frames.empty()) return false;
        double origin_x = 0, origin_y = 0, parent_xscale = 100, parent_yscale = 100;
        if (requested_clip.parent_id < g_state.avm1_movieclips.size() &&
            requested_clip.parent_id < g_state.clip_contexts.size()) {
            const F3DFrame &frame = g_state.frames[g_state.current_frame];
            for (const F3DFrame::ActiveClip &active : frame.active_clips) {
                if (active.context_id != requested_clip.parent_id) continue;
                origin_x = active.origin_x + active.local_x * active.parent_xscale / 100.0;
                origin_y = active.origin_y + active.local_y * active.parent_yscale / 100.0;
                parent_xscale = active.parent_xscale * active.local_xscale / 100.0;
                parent_yscale = active.parent_yscale * active.local_yscale / 100.0;
                break;
            }
        }
        *left = *top = std::numeric_limits<double>::infinity();
        *right = *bottom = -std::numeric_limits<double>::infinity();
        const auto &symbol_frame = symbol->frames[
            requested_clip.current_frame % symbol->frames.size()];
        for (const F3DRect &rect : symbol_frame.rectangles) {
            const double x0 = origin_x +
                (requested_clip.x + rect.x * requested_clip.xscale / 100.0) * parent_xscale / 100.0;
            const double x1 = origin_x +
                (requested_clip.x + (rect.x + rect.width) * requested_clip.xscale / 100.0) * parent_xscale / 100.0;
            const double y0 = origin_y +
                (requested_clip.y + rect.y * requested_clip.yscale / 100.0) * parent_yscale / 100.0;
            const double y1 = origin_y +
                (requested_clip.y + (rect.y + rect.height) * requested_clip.yscale / 100.0) * parent_yscale / 100.0;
            *left = std::min(*left, std::min(x0, x1));
            *right = std::max(*right, std::max(x0, x1));
            *top = std::min(*top, std::min(y0, y1));
            *bottom = std::max(*bottom, std::max(y0, y1));
        }
        return *left <= *right && *top <= *bottom;
    }
    const AVM1MovieClip *dynamic_clip = g_state.avm1_movieclips[context_id].dynamic
        ? &g_state.avm1_movieclips[context_id] : NULL;
    const F3DFrame &frame = g_state.frames[g_state.current_frame];
    *left = *top = std::numeric_limits<double>::infinity();
    *right = *bottom = -std::numeric_limits<double>::infinity();
    bool found = false;
    for (const F3DRect &rect : frame.rectangles) {
        if (!avm1_context_belongs_to(rect.context_id, context_id)) continue;
        bool visible = true;
        uint16_t visibility_context = rect.context_id;
        for (size_t guard = 0; visibility_context != 0 &&
             guard < g_state.avm1_movieclips.size(); ++guard) {
            if (visibility_context >= g_state.avm1_movieclips.size()) {
                visible = false;
                break;
            }
            const AVM1MovieClip &clip = g_state.avm1_movieclips[visibility_context];
            if (!clip.visible || clip.removed) {
                visible = false;
                break;
            }
            visibility_context = (uint16_t)clip.parent_id;
        }
        if (!visible) continue;
        double x0 = rect.x, y0 = rect.y, x1 = x0 + rect.width, y1 = y0 + rect.height;
        uint16_t current = rect.context_id;
        for (size_t guard = 0; current != 0 && guard < g_state.avm1_movieclips.size(); ++guard) {
            if (current >= g_state.avm1_movieclips.size()) break;
            const AVM1MovieClip &clip = g_state.avm1_movieclips[current];
            for (const F3DFrame::ActiveClip &active : frame.active_clips) {
                if (active.context_id != current) continue;
                double dx = clip.x_override ? (clip.x - active.local_x) * active.parent_xscale / 100.0 : 0.0;
                double dy = clip.y_override ? (clip.y - active.local_y) * active.parent_yscale / 100.0 : 0.0;
                x0 += dx; x1 += dx; y0 += dy; y1 += dy;
                break;
            }
            current = (uint16_t)clip.parent_id;
        }
        if (dynamic_clip && dynamic_clip->source_context_id < g_state.avm1_movieclips.size()) {
            const AVM1MovieClip &source_clip =
                g_state.avm1_movieclips[dynamic_clip->source_context_id];
            for (const F3DFrame::ActiveClip &active : frame.active_clips) {
                if (active.context_id != dynamic_clip->source_context_id) continue;
                const double base_x = source_clip.x_override ? source_clip.x : active.local_x;
                const double base_y = source_clip.y_override ? source_clip.y : active.local_y;
                const double dx = dynamic_clip->x_override
                    ? (dynamic_clip->x - base_x) * active.parent_xscale / 100.0 : 0.0;
                const double dy = dynamic_clip->y_override
                    ? (dynamic_clip->y - base_y) * active.parent_yscale / 100.0 : 0.0;
                x0 += dx; x1 += dx; y0 += dy; y1 += dy;
                break;
            }
        }
        *left = std::min(*left, x0); *right = std::max(*right, x1);
        *top = std::min(*top, y0); *bottom = std::max(*bottom, y1);
        found = true;
    }
    return found;
}

void avm1_set_movieclip_frame(uint32_t context_id, uint32_t target_frame)
{
    if (context_id >= g_state.avm1_movieclips.size()) return;
    AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
    if (!clip.total_frames) return;
    target_frame %= clip.total_frames;
    const bool frame_changed = (target_frame != clip.current_frame);
    clip.current_frame = target_frame;
    if (g_state.has_v14_tree) {
        if (!frame_changed && clip.last_synced_frame == (int32_t)target_frame) {
            return;
        }
        if (context_id == 0) {
            if (!g_state.frames.empty()) {
                g_state.current_frame = target_frame % (uint32_t)g_state.frames.size();
                g_state.root_frame_actions_pending = true;
            }
        } else {
            clip.frame_action_pending = true;
        }
        v14_sync_clip_frame(context_id, target_frame, true);
        g_state.frame_actions_pending = true;
        return;
    }
    if (context_id == 0) {
        if (g_state.frames.empty()) return;
        g_state.current_frame = target_frame % (uint32_t)g_state.frames.size();
        g_state.root_frame_actions_pending = true;
    } else {
        uint32_t base_frame = 0;
        if (!g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
            for (const F3DFrame::ActiveClip &active :
                 g_state.frames[g_state.current_frame].active_clips) {
                if (active.context_id == context_id) {
                    base_frame = active.frame_index;
                    break;
                }
            }
        }
        clip.timeline_offset = (int32_t)target_frame - (int32_t)base_frame;
        clip.frame_action_pending = true;
    }
    g_state.frame_actions_pending = true;
}

bool avm1_is_instance_of(const AVM1Value &instance, const AVM1Value &constructor)
{
    const AVM1Object *inst = instance.type == AVM1ValueType::Object &&
        instance.object_id < g_state.avm1_objects.size()
        ? &g_state.avm1_objects[instance.object_id] : NULL;
    if (constructor.type == AVM1ValueType::Object &&
        constructor.object_id < g_state.avm1_objects.size()) {
        const AVM1Object &ctor_obj = g_state.avm1_objects[constructor.object_id];
        if (ctor_obj.native_class == "Object" &&
            (instance.type == AVM1ValueType::Object ||
             instance.type == AVM1ValueType::MovieClip)) return true;
        if (instance.type == AVM1ValueType::MovieClip &&
            ctor_obj.native_class == "NativeClass" &&
            ctor_obj.native_name == "MovieClip") return true;
        if (!inst) return false;
        if (ctor_obj.native_class == "Array" && inst->is_array) return true;
        std::string expected_class;
        if (ctor_obj.native_class == "NativeClass") {
            expected_class = ctor_obj.native_name;
        } else {
            expected_class = ctor_obj.native_class;
        }
        if (!expected_class.empty() && !inst->native_class.empty()) {
            std::string current_class = inst->native_class;
            for (size_t depth = 0; !current_class.empty() && depth < 8; ++depth) {
                if (current_class == expected_class) return true;
                if (current_class == "BlurFilter" || current_class == "GlowFilter" ||
                    current_class == "DropShadowFilter" || current_class == "BevelFilter" ||
                    current_class == "GradientGlowFilter" ||
                    current_class == "GradientBevelFilter" ||
                    current_class == "ColorMatrixFilter" ||
                    current_class == "ConvolutionFilter" ||
                    current_class == "DisplacementMapFilter") {
                    current_class = "BitmapFilter";
                } else {
                    current_class.clear();
                }
            }
        }
        return false;
    }
    if (constructor.type != AVM1ValueType::Function ||
        constructor.object_id >= g_state.avm1_functions.size()) return false;
    if (!inst) return false;
    if (inst->constructor_id < g_state.avm1_functions.size()) {
        const auto &ifaces = g_state.avm1_functions[inst->constructor_id].implemented_interfaces;
        if (std::find(ifaces.begin(), ifaces.end(), constructor.object_id) != ifaces.end()) {
            return true;
        }
    }
    uint32_t target = g_state.avm1_functions[constructor.object_id].prototype_id;
    if (target == UINT32_MAX) return false;
    uint32_t current = inst->prototype_id;
    for (size_t depth = 0; current != UINT32_MAX && depth <= g_state.avm1_objects.size(); ++depth) {
        if (current == target) return true;
        if (current >= g_state.avm1_objects.size()) break;
        uint32_t next = g_state.avm1_objects[current].prototype_id;
        if (next == current) break;
        current = next;
    }
    return false;
}

AVM1Value avm1_duplicate_clip(uint32_t clip_id, const std::string &duplicate_name, double raw_depth)
{
    AVM1Value result = avm1_undefined();
    if (clip_id == 0 || clip_id >= g_state.avm1_movieclips.size()) return result;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (duplicate_name.empty() || duplicate_name.size() > kMaxAVM1StringBytes ||
        !isfinite(raw_depth) || raw_depth != floor(raw_depth) ||
        raw_depth < -16384 || raw_depth > 2147483647.0 ||
        g_state.avm1_movieclips.size() >= 65535 ||
        v14_active_dynamic_count() >= kMaxDynamicClipInstances) {
        return result;
    }
    const uint32_t source_id = clip.dynamic ? clip.source_context_id : clip_id;
    if (source_id >= g_state.clip_contexts.size()) return result;
    const int32_t depth = (int32_t)raw_depth;
    auto siblings = g_state.avm1_dynamic_clip_children.find(clip.parent_id);
    if (siblings != g_state.avm1_dynamic_clip_children.end()) {
        const std::vector<uint32_t> sibling_ids = siblings->second;
        for (uint32_t sibling_id : sibling_ids) {
            if (sibling_id >= g_state.avm1_movieclips.size()) continue;
            AVM1MovieClip &sibling = g_state.avm1_movieclips[sibling_id];
            if (!sibling.removed && sibling.depth == depth) {
                avm1_unindex_dynamic_clip(sibling_id);
                sibling.removed = true;
                sibling.visible = false;
            }
        }
    }
    AVM1MovieClip duplicate = g_state.avm1_movieclips[clip_id];
    duplicate.name = duplicate_name;
    duplicate.depth = depth;
    duplicate.depth_override = true;
    duplicate.removed = false;
    duplicate.visible = true;
    duplicate.dynamic = true;
    duplicate.source_context_id = (uint16_t)source_id;
    duplicate.dynamic_events = g_state.clip_contexts[source_id].event_scripts;
    duplicate.was_active = false;
    duplicate.load_event_fired = false;
    duplicate.initialize_event_fired = false;
    duplicate.frame_action_pending = true;
    g_state.avm1_movieclips.push_back(std::move(duplicate));
    avm1_index_dynamic_clip((uint32_t)g_state.avm1_movieclips.size() - 1);
    result.type = AVM1ValueType::MovieClip;
    result.object_id = (uint32_t)g_state.avm1_movieclips.size() - 1;
    return result;
}

size_t avm1_utf8_length(const std::string &s)
{
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

std::string avm1_utf8_extract(const std::string &s, int start_cp, int count_cp)
{
    if (count_cp <= 0) return "";
    if (start_cp < 0) start_cp = 0;
    size_t i = 0, n = s.size();
    int cp = 0;
    size_t byte_start = n, byte_end = n;
    while (i < n) {
        if (cp == start_cp) byte_start = i;
        if (cp == start_cp + count_cp) { byte_end = i; break; }
        unsigned char c = (unsigned char)s[i];
        size_t adv = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        i = std::min(n, i + adv);
        ++cp;
    }
    if (byte_start >= n) return "";
    return s.substr(byte_start, byte_end - byte_start);
}

uint32_t avm1_utf8_first_cp(const std::string &s)
{
    if (s.empty()) return 0;
    unsigned char c0 = (unsigned char)s[0];
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && s.size() >= 2) {
        return ((uint32_t)(c0 & 0x1F) << 6) | ((uint32_t)s[1] & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && s.size() >= 3) {
        return ((uint32_t)(c0 & 0x0F) << 12) | (((uint32_t)s[1] & 0x3F) << 6) | ((uint32_t)s[2] & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && s.size() >= 4) {
        return ((uint32_t)(c0 & 0x07) << 18) | (((uint32_t)s[1] & 0x3F) << 12) |
               (((uint32_t)s[2] & 0x3F) << 6) | ((uint32_t)s[3] & 0x3F);
    }
    return c0;
}

std::string avm1_utf8_from_cp(uint32_t cp)
{
    std::string out;
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0x10FFFF) {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
    return out;
}

std::vector<uint16_t> avm1_utf16_units(const std::string &text)
{
    std::vector<uint16_t> units;
    for (size_t offset = 0; offset < text.size();) {
        const unsigned char lead = (unsigned char)text[offset];
        size_t length = lead < 0x80 ? 1 :
            ((lead & 0xE0) == 0xC0 ? 2 : ((lead & 0xF0) == 0xE0 ? 3 : 4));
        length = std::min(length, text.size() - offset);
        const uint32_t codepoint = avm1_utf8_first_cp(text.substr(offset, length));
        offset += length;
        if (codepoint > 0xFFFF && codepoint <= 0x10FFFF) {
            const uint32_t adjusted = codepoint - 0x10000;
            units.push_back((uint16_t)(0xD800 + (adjusted >> 10)));
            units.push_back((uint16_t)(0xDC00 + (adjusted & 0x3FF)));
        } else {
            units.push_back((uint16_t)(codepoint <= 0xFFFF ? codepoint : 0xFFFD));
        }
    }
    return units;
}

std::string avm1_utf16_extract(
    const std::vector<uint16_t> &units, size_t start, size_t count)
{
    std::string result;
    if (start >= units.size() || count == 0) return result;
    const size_t end = std::min(units.size(), start + count);
    for (size_t index = start; index < end; ++index) {
        uint32_t codepoint = units[index];
        if (codepoint >= 0xD800 && codepoint <= 0xDBFF &&
            index + 1 < end && units[index + 1] >= 0xDC00 &&
            units[index + 1] <= 0xDFFF) {
            codepoint = 0x10000 + ((codepoint - 0xD800) << 10) +
                (units[++index] - 0xDC00);
        } else if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
            codepoint = 0xFFFD;
        }
        result += avm1_utf8_from_cp(codepoint);
    }
    return result;
}

uint32_t avm1_bytecode_hash(const std::vector<uint8_t> &bytecode)
{
    uint32_t hash = 2166136261u;
    for (uint8_t value : bytecode) {
        hash = (hash ^ value) * 16777619u;
    }
    return hash;
}

int execute_avm1_action_script(
    const F3DFrame::ActionScript &script,
    const AVM1Function *function = NULL,
    const std::vector<AVM1Value> *arguments = NULL,
    AVM1Value *return_value = NULL,
    const AVM1Value *this_value = NULL,
    bool allow_missing_action_end = false,
    std::vector<AVM1Value> *shared_registers = NULL,
    const std::vector<std::string> *shared_constants = NULL)
{
    const std::shared_ptr<AVM1Program> function_program =
        function ? function->program : std::shared_ptr<AVM1Program>();
    if (function && !function_program) {
        set_error("Programme AVM1 introuvable pour une fonction");
        return -1;
    }
    const std::vector<uint8_t> &action_bytecode =
        function_program ? function_program->bytecode :
        (script.bytecode_ref ? *script.bytecode_ref : script.bytecode);
    if (g_state.avm1_execution_depth == 0 &&
        (g_state.avm1_live_object_count >= kMaxAVM1Objects * 3 / 4 ||
         g_state.avm1_object_property_count >= kMaxAVM1ObjectProperties * 3 / 4 ||
         g_state.avm1_object_bytes >= kMaxAVM1ObjectBytes * 3 / 4)) {
        avm1_collect_garbage(arguments, this_value, function, shared_registers);
    }
    ++g_state.avm1_execution_depth;
    struct ExecutionGuard {
        ~ExecutionGuard() { --g_state.avm1_execution_depth; }
    } execution_guard;
    struct TraceGuard {
        bool active;
        size_t offset;
        uint8_t opcode;
        ~TraceGuard()
        {
            g_state.avm1_trace_active = active;
            g_state.avm1_trace_offset = offset;
            g_state.avm1_trace_opcode = opcode;
        }
    } trace_guard = {
        g_state.avm1_trace_active,
        g_state.avm1_trace_offset,
        g_state.avm1_trace_opcode
    };
    g_state.avm1_trace_active = true;
    AVM1Value previous_this = g_state.current_this;
    if (this_value) g_state.current_this = *this_value;
    struct ThisGuard {
        AVM1Value previous;
        ~ThisGuard() { g_state.current_this = previous; }
    } this_guard = {previous_this};
    std::vector<AVM1ActionRecord> decoded_actions;
    const std::vector<AVM1ActionRecord> *actions_ptr = NULL;
    std::shared_ptr<AVM1Program> script_program;
    uint32_t script_hash = 0;
    size_t script_cache_slot = 0;
    const bool cache_script = !function && !allow_missing_action_end &&
        !action_bytecode.empty();
    size_t failure_offset = 0;
    uint8_t failure_opcode = 0;
    if (function_program && function_program->decoded) {
        actions_ptr = &function_program->decoded_actions;
    } else if (cache_script) {
        script_hash = avm1_bytecode_hash(action_bytecode);
        script_cache_slot = script_hash % g_state.avm1_script_cache.size();
        const AVM1ScriptCacheEntry &entry =
            g_state.avm1_script_cache[script_cache_slot];
        if (entry.program && entry.hash == script_hash &&
            entry.program->bytecode.size() == action_bytecode.size() &&
            std::equal(action_bytecode.begin(), action_bytecode.end(),
                       entry.program->bytecode.begin())) {
            script_program = entry.program;
            actions_ptr = &script_program->decoded_actions;
        }
    }
    if (!actions_ptr && !decode_avm1_action_script(
            action_bytecode, &decoded_actions,
            function == NULL && !allow_missing_action_end,
            &failure_offset, &failure_opcode)) {
        if (function && !function->name.empty()) {
            char error[256];
            snprintf(error, sizeof(error),
                "Bloc AVM1 exécutable invalide dans %.120s, offset %lu (opcode 0x%02X)",
                function->name.c_str(), (unsigned long)failure_offset, failure_opcode);
            set_error(error);
        } else {
            char error[160];
            snprintf(error, sizeof(error),
                "Bloc AVM1 déclaré exécutable invalide dans timeline.bin, offset %lu (opcode 0x%02X)",
                (unsigned long)failure_offset, failure_opcode);
            set_error(error);
        }
        return -1;
    } else if (!actions_ptr) {
        if (function_program) {
            const size_t cache_bytes =
                decoded_actions.capacity() * sizeof(AVM1ActionRecord);
            if (g_state.avm1_decoded_action_cache_bytes <=
                    kMaxAVM1DecodedActionCacheBytes &&
                cache_bytes <= kMaxAVM1DecodedActionCacheBytes -
                                   g_state.avm1_decoded_action_cache_bytes) {
                function_program->decoded_actions = std::move(decoded_actions);
                function_program->decoded = true;
                g_state.avm1_decoded_action_cache_bytes += cache_bytes;
                actions_ptr = &function_program->decoded_actions;
            }
        } else if (cache_script) {
            AVM1ScriptCacheEntry &entry =
                g_state.avm1_script_cache[script_cache_slot];
            const bool can_replace = !entry.program || entry.program.use_count() == 1;
            const size_t old_cache_bytes = can_replace && entry.program
                ? entry.program->cache_bytes : 0;
            const size_t cache_bytes_without_old =
                g_state.avm1_script_cache_bytes - old_cache_bytes;
            const size_t estimated_cache_bytes = action_bytecode.size() +
                decoded_actions.capacity() * sizeof(AVM1ActionRecord);
            if (can_replace &&
                cache_bytes_without_old <= kMaxAVM1DecodedActionCacheBytes &&
                estimated_cache_bytes <=
                    kMaxAVM1DecodedActionCacheBytes - cache_bytes_without_old) {
                auto program = std::make_shared<AVM1Program>();
                program->bytecode = action_bytecode;
                program->decoded_actions = std::move(decoded_actions);
                program->decoded = true;
                program->cache_bytes = program->bytecode.capacity() +
                    program->decoded_actions.capacity() * sizeof(AVM1ActionRecord);
                if (program->cache_bytes <=
                    kMaxAVM1DecodedActionCacheBytes - cache_bytes_without_old) {
                    entry.hash = script_hash;
                    entry.program = program;
                    g_state.avm1_script_cache_bytes =
                        cache_bytes_without_old + program->cache_bytes;
                    script_program = std::move(program);
                    actions_ptr = &script_program->decoded_actions;
                } else {
                    decoded_actions = std::move(program->decoded_actions);
                }
            }
        }
        if (!actions_ptr) actions_ptr = &decoded_actions;
    }
    const std::vector<AVM1ActionRecord> &actions = *actions_ptr;

    struct ScopeGuard {
        bool active;
        uint32_t previous_defining_clip;
        std::vector<std::shared_ptr<AVM1Scope>> previous_scopes;
        ~ScopeGuard() {
            if (active) g_state.avm1_local_scopes = std::move(previous_scopes);
            g_state.active_defining_clip_id = previous_defining_clip;
        }
    } scope_guard = {false, g_state.active_defining_clip_id, {}};
    struct CallStackGuard {
        bool active;
        ~CallStackGuard() {
            if (active && !g_state.avm1_call_stack.empty())
                g_state.avm1_call_stack.pop_back();
        }
    } call_stack_guard = {false};
    bool suppress_arguments = false;
    bool suppress_this = false;
    AVM1Value arguments_object = avm1_undefined();
    if (function) {
        if (g_state.avm1_call_stack.size() >= 64) {
            set_error("Profondeur d'appels de fonctions AVM1 dépassée");
            return -1;
        }
        uint32_t function_id = function->id;
        if (function_id >= g_state.avm1_functions.size() ||
            &g_state.avm1_functions[function_id] != function) {
            function_id = UINT32_MAX;
            for (size_t index = 0; index < g_state.avm1_functions.size(); ++index) {
                if (&g_state.avm1_functions[index] == function) {
                    function_id = (uint32_t)index;
                    break;
                }
            }
        }
        if (function_id != UINT32_MAX) {
            g_state.avm1_call_stack.push_back(function_id);
            call_stack_guard.active = true;
        }
        scope_guard.previous_scopes = std::move(g_state.avm1_local_scopes);
        g_state.avm1_local_scopes = function->captured_scopes;
        scope_guard.active = true;
        if (g_state.avm1_local_scopes.size() >= 64) {
            set_error("Profondeur de portée lexicale AVM1 dépassée");
            return -1;
        }
        g_state.avm1_local_scopes.push_back(std::make_shared<AVM1Scope>());
        g_state.active_defining_clip_id = function->defining_clip_id;
        for (size_t i = 0; i < function->parameters.size(); ++i) {
            AVM1Value argument = arguments && i < arguments->size()
                ? (*arguments)[i] : avm1_undefined();
            if (!function->parameters[i].empty() &&
                !avm1_define_local(function->parameters[i], argument)) return -1;
        }
        suppress_arguments = function->is_function2 && (function->flags & 0x0008);
        suppress_this = function->is_function2 && (function->flags & 0x0002);
        if (!suppress_arguments) {
            if (!avm1_create_object(true, &arguments_object)) return -1;
            if (arguments) {
                for (size_t index = 0; index < arguments->size(); ++index) {
                    if (!avm1_set_member(arguments_object, std::to_string(index),
                                         (*arguments)[index])) return -1;
                }
            }
            if (function_id != UINT32_MAX) {
                AVM1Value callee;
                callee.type = AVM1ValueType::Function;
                callee.object_id = function_id;
                if (!avm1_set_member(arguments_object, "callee", callee)) return -1;
                AVM1Value caller = avm1_undefined();
                if (g_state.avm1_call_stack.size() > 1) {
                    caller.type = AVM1ValueType::Function;
                    caller.object_id = g_state.avm1_call_stack[
                        g_state.avm1_call_stack.size() - 2];
                }
                if (!avm1_set_member(arguments_object, "caller", caller)) return -1;
            }
        }
        if (!avm1_define_local("arguments", arguments_object)) return -1;
        if (this_value &&
            !avm1_define_local("this", suppress_this ? avm1_undefined() : *this_value))
            return -1;
    } else if (this_value && this_value->type == AVM1ValueType::MovieClip) {
        g_state.active_defining_clip_id = this_value->object_id;
    }

    std::vector<AVM1Value> stack;
    stack.reserve(64);
    std::vector<std::string> local_constants = function
        ? function->constants
        : (shared_constants ? *shared_constants : std::vector<std::string>());
    std::vector<std::string> &constants = local_constants;
    std::vector<AVM1Value> local_registers(function ? (size_t)function->register_count + 1 : 0);
    std::vector<AVM1Value> &registers = shared_registers ? *shared_registers : local_registers;
    if (function) {
        uint8_t next_reg = 1;
        auto push_reg = [&](const AVM1Value &v) {
            if (next_reg < registers.size()) registers[next_reg] = v;
            ++next_reg;
        };
        if (function->flags & 0x0001) { // PreloadThis
            push_reg(this_value ? *this_value : avm1_undefined());
        }
        if (function->flags & 0x0004) { // PreloadArguments
            AVM1Value args_arr = arguments_object;
            if (suppress_arguments && avm1_create_object(true, &args_arr)) {
                if (arguments) {
                    for (size_t i = 0; i < arguments->size(); ++i) {
                        avm1_set_member(args_arr, std::to_string(i), (*arguments)[i]);
                    }
                }
            }
            push_reg(args_arr);
        }
        const bool preload_super = function->is_function2 &&
            (function->flags & 0x0010);
        const bool expose_super = function->is_function2 &&
            !(function->flags & 0x0020);
        if (preload_super || expose_super) {
            AVM1Value super_value = avm1_undefined();
            if (this_value && this_value->type == AVM1ValueType::Object &&
                this_value->object_id < g_state.avm1_objects.size()) {
                const AVM1Object &instance = g_state.avm1_objects[this_value->object_id];
                if (instance.prototype_id < g_state.avm1_objects.size()) {
                    const uint32_t base_prototype =
                        g_state.avm1_objects[instance.prototype_id].prototype_id;
                    if (base_prototype < g_state.avm1_objects.size() &&
                        avm1_make_native_object("SuperProxy", &super_value)) {
                        AVM1Object &proxy = g_state.avm1_objects[super_value.object_id];
                        proxy.prototype_id = base_prototype;
                        proxy.native_target = *this_value;
                        AVM1Value base_constructor;
                        if (avm1_get_member(avm1_object_ref(base_prototype),
                                            "constructor", &base_constructor) &&
                            base_constructor.type == AVM1ValueType::Function) {
                            proxy.native_int = (int32_t)base_constructor.object_id;
                        }
                    }
                }
            }
            if (preload_super) push_reg(super_value);
            if (expose_super && !avm1_define_local("super", super_value)) return -1;
        }
        if (function->flags & 0x0040) { // PreloadRoot
            push_reg(avm1_root_clip_value());
        }
        if (function->flags & 0x0080) { // PreloadParent
            AVM1Value parent_val = avm1_undefined();
            if (this_value && this_value->type == AVM1ValueType::MovieClip &&
                this_value->object_id != 0 &&
                this_value->object_id < g_state.avm1_movieclips.size()) {
                parent_val.type = AVM1ValueType::MovieClip;
                parent_val.object_id = g_state.avm1_movieclips[this_value->object_id].parent_id;
            }
            push_reg(parent_val);
        }
        if (function->flags & 0x0100) { // PreloadGlobal
            push_reg(g_state.avm1_global_object_id < g_state.avm1_objects.size()
                ? avm1_object_ref(g_state.avm1_global_object_id)
                : avm1_undefined());
        }
        if (arguments) {
            for (size_t i = 0; i < function->parameter_registers.size() && i < arguments->size(); ++i) {
                uint8_t index = function->parameter_registers[i];
                if (index && index < registers.size()) registers[index] = (*arguments)[i];
            }
        }
    }
    stack.reserve(64);
    constants.reserve(16);
    size_t pc = 0;
    uint32_t instructions_executed = 0;
    const uint32_t script_start_ms = f3d_platform_milliseconds();
    uint32_t profile_context_id = script.context_id;
    uint32_t profile_frame = (uint32_t)script.context_frame + 1;
    if (g_state.current_this.type == AVM1ValueType::MovieClip) {
        profile_context_id = g_state.current_this.object_id;
        if (profile_context_id < g_state.avm1_movieclips.size()) {
            profile_frame =
                g_state.avm1_movieclips[profile_context_id].current_frame + 1;
        }
    }
    struct InstructionStatsGuard {
        uint32_t &instructions;
        uint32_t context_id;
        uint32_t frame;
        uint32_t started_ms;
        ~InstructionStatsGuard()
        {
            RuntimeState &state = g_state;
            const uint32_t elapsed_ms =
                f3d_platform_milliseconds() - started_ms;
            if (elapsed_ms > UINT32_MAX - state.avm1_frame_vm_time_ms)
                state.avm1_frame_vm_time_ms = UINT32_MAX;
            else
                state.avm1_frame_vm_time_ms += elapsed_ms;
            if (instructions > UINT32_MAX - state.avm1_frame_instruction_count)
                state.avm1_frame_instruction_count = UINT32_MAX;
            else
                state.avm1_frame_instruction_count += instructions;
            if (state.avm1_frame_script_call_count < UINT32_MAX)
                ++state.avm1_frame_script_call_count;
            if (instructions > state.avm1_frame_max_script_instructions) {
                state.avm1_frame_max_script_instructions = instructions;
                state.avm1_frame_max_script_context = context_id;
                state.avm1_frame_max_script_frame = frame;
            }
        }
    } instruction_stats_guard = {
        instructions_executed, profile_context_id, profile_frame,
        script_start_ms
    };
    while (pc < actions.size()) {
        if (++instructions_executed > kMaxAVM1Instructions) {
            avm1_note_gap("Script AVM1 interrompu (budget d'instructions, ctx=" +
                          std::to_string(profile_context_id) + ", frame=" +
                          std::to_string(profile_frame) + ")");
            if (return_value) *return_value = avm1_undefined();
            return 0;
        }
        const AVM1ActionRecord &action = actions[pc++];
        g_state.avm1_trace_offset = action.offset;
        g_state.avm1_trace_opcode = action.opcode;
        const uint8_t *bytecode = action_bytecode.data();
        const uint8_t *operands = bytecode + action.payload_offset;
        AVM1Value first;
        AVM1Value second;
        switch (action.opcode) {
        case 0:
        {
            bool has_following_actions = false;
            for (size_t tail = action.next_offset; tail < action_bytecode.size(); ++tail) {
                if (action_bytecode[tail] != 0) { has_following_actions = true; break; }
            }
            if (has_following_actions) break;
            if (return_value) *return_value = avm1_undefined();
            return 0;
        }
        case 0x04:
            if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[g_state.current_this.object_id];
                if (clip.total_frames)
                    avm1_set_movieclip_frame(g_state.current_this.object_id,
                        (clip.current_frame + 1) % clip.total_frames);
            }
            break;
        case 0x05:
            if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[g_state.current_this.object_id];
                if (clip.total_frames)
                    avm1_set_movieclip_frame(g_state.current_this.object_id,
                        (clip.current_frame + clip.total_frames - 1) % clip.total_frames);
            }
            break;
        case 0x06:
            if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip =
                    g_state.avm1_movieclips[g_state.current_this.object_id];
                if (g_state.current_this.object_id != 0 && clip.total_frames &&
                    !g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
                    for (const F3DFrame::ActiveClip &active :
                         g_state.frames[g_state.current_frame].active_clips) {
                        if (active.context_id == g_state.current_this.object_id) {
                            clip.timeline_offset = (int32_t)clip.current_frame -
                                (int32_t)active.frame_index;
                            break;
                        }
                    }
                }
                clip.playing = true;
                if (g_state.current_this.object_id == 0) {
                    g_state.playing = true;
                    g_state.root_frame_held = false;
                }
            }
            break;
        case 0x07:
            if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                g_state.avm1_movieclips[g_state.current_this.object_id].playing = false;
                if (g_state.current_this.object_id == 0) g_state.playing = false;
            }
            break;
        case 0x09:
            f3d_platform_stop_sounds();
            break;
        case 0x26:
            if (!avm1_pop(&stack, &first)) return -1; // Trace has no host console.
            break;
        case 0x27: {
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            AVM1Value target = first.type == AVM1ValueType::MovieClip
                ? first : avm1_resolve_movieclip(first.string);
            if (target.type != AVM1ValueType::MovieClip || target.object_id >= g_state.avm1_movieclips.size()) break;
            AVM1MovieClip &clip = g_state.avm1_movieclips[target.object_id];
            if (!clip.x_override || !clip.y_override) {
                for (const F3DFrame::ActiveClip &active : g_state.frames[g_state.current_frame].active_clips) {
                    if (active.context_id == target.object_id) {
                        if (!clip.x_override) clip.x = active.local_x;
                        if (!clip.y_override) clip.y = active.local_y;
                        break;
                    }
                }
            }
            g_state.drag_clip_id = (int32_t)target.object_id;
            g_state.drag_offset_x = avm1_to_boolean(second) ? 0.0 : clip.x - g_state.input.pointer_x;
            g_state.drag_offset_y = avm1_to_boolean(second) ? 0.0 : clip.y - g_state.input.pointer_y;
            g_state.drag_has_bounds = false;
            AVM1Value constrain;
            if (!avm1_pop(&stack, &constrain)) return -1;
            if (avm1_to_boolean(constrain)) {
                AVM1Value y2, x2, y1, x1;
                if (!avm1_pop(&stack, &y2) || !avm1_pop(&stack, &x2) || !avm1_pop(&stack, &y1) || !avm1_pop(&stack, &x1)) return -1;
                g_state.drag_min_x = avm1_to_number(x1); g_state.drag_min_y = avm1_to_number(y1);
                g_state.drag_max_x = avm1_to_number(x2); g_state.drag_max_y = avm1_to_number(y2);
                g_state.drag_has_bounds = true;
            }
            break;
        }
        case 0x28:
            g_state.drag_clip_id = -1;
            break;
        case 0x31:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                std::string text;
                if (!avm1_to_string(first, &text) ||
                    !avm1_push(&stack, avm1_number((double)avm1_utf8_length(text)))) return -1;
            }
            break;
        case 0x32:
            if (!avm1_pop(&stack, &first)) return -1;
            if (!avm1_to_string(first, &second.string)) return -1;
            if (!avm1_push(&stack, avm1_number(second.string.empty() ? 0 : (unsigned char)second.string[0]))) return -1;
            break;
        case 0x33:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                double number = avm1_to_number(first);
                char character = isfinite(number) ? (char)(uint8_t)(int32_t)number : 0;
                if (!avm1_push(&stack, avm1_string(std::string(1, character)))) return -1;
            }
            break;
        case 0x35: {
            AVM1Value count_val, index_val, str_val;
            if (!avm1_pop(&stack, &count_val) || !avm1_pop(&stack, &index_val) ||
                !avm1_pop(&stack, &str_val)) return -1;
            std::string text;
            if (!avm1_to_string(str_val, &text)) return -1;
            int idx = (int)avm1_to_number(index_val);
            int cnt = (int)avm1_to_number(count_val);
            if (idx < 1) idx = 1;
            if (!avm1_push(&stack, avm1_string(avm1_utf8_extract(text, idx - 1, cnt)))) return -1;
            break;
        }
        case 0x36:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                std::string text;
                if (!avm1_to_string(first, &text) ||
                    !avm1_push(&stack, avm1_number((double)avm1_utf8_first_cp(text)))) return -1;
            }
            break;
        case 0x37:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                double raw = avm1_to_number(first);
                uint32_t cp = (isfinite(raw) && raw > 0 && raw <= 0x10FFFF) ? (uint32_t)raw : 0u;
                if (!avm1_push(&stack, avm1_string(avm1_utf8_from_cp(cp)))) return -1;
            }
            break;
        case 0x3A: {
            std::string name;
            if (!avm1_pop(&stack, &first) || !avm1_to_string(first, &name) ||
                !avm1_pop(&stack, &second)) return -1;
            bool deleted = false;
            if (second.type == AVM1ValueType::Object && second.object_id < g_state.avm1_objects.size()) {
                AVM1Object &object = g_state.avm1_objects[second.object_id];
                auto it = object.properties.find(name);
                auto flags = object.property_flags.find(name);
                if (it != object.properties.end() &&
                    (flags == object.property_flags.end() || !(flags->second & 4))) {
                    avm1_erase_property(&object, it);
                    deleted = true;
                }
            } else if (second.type == AVM1ValueType::MovieClip && second.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[second.object_id];
                auto &properties = clip.properties;
                auto it = properties.find(name);
                auto flags = clip.property_flags.find(name);
                if (it != properties.end() &&
                    (flags == clip.property_flags.end() || !(flags->second & 4))) {
                    properties.erase(it);
                    --g_state.avm1_clip_property_count;
                    clip.property_flags.erase(name);
                    clip.accessors.erase(name);
                    clip.watchers.erase(name);
                    clip.active_watches.erase(name);
                    deleted = true;
                }
            }
            if (!avm1_push(&stack, avm1_boolean(deleted))) return -1;
            break;
        }
        case 0x3B: {
            std::string name;
            if (!avm1_pop(&stack, &first) || !avm1_to_string(first, &name)) return -1;
            bool removed = false;
            for (auto scope = g_state.avm1_local_scopes.rbegin(); scope != g_state.avm1_local_scopes.rend() && !removed; ++scope) {
                auto &variables = (*scope)->variables;
                auto it = std::find_if(variables.begin(), variables.end(), [&](const AVM1Variable &v) { return v.name == name; });
                if (it != variables.end()) {
                    if ((*scope)->captured && g_state.avm1_captured_variable_count)
                        --g_state.avm1_captured_variable_count;
                    variables.erase(it);
                    removed = true;
                }
            }
            for (auto scope = g_state.avm1_with_scopes.rbegin(); scope != g_state.avm1_with_scopes.rend() && !removed; ++scope) {
                AVM1Value current;
                if (!avm1_get_member(*scope, name, &current) || current.type == AVM1ValueType::Undefined) continue;
                if (scope->type == AVM1ValueType::Object && scope->object_id < g_state.avm1_objects.size()) {
                    AVM1Object &object = g_state.avm1_objects[scope->object_id];
                    auto it = object.properties.find(name);
                    auto flags = object.property_flags.find(name);
                    if (it != object.properties.end() &&
                        (flags == object.property_flags.end() || !(flags->second & 4))) {
                        avm1_erase_property(&object, it);
                        removed = true;
                    }
                }
            }
            if (!removed && g_state.current_this.type == AVM1ValueType::MovieClip && g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[g_state.current_this.object_id];
                auto &properties = clip.properties;
                auto it = properties.find(name);
                auto flags = clip.property_flags.find(name);
                if (it != properties.end() &&
                    (flags == clip.property_flags.end() || !(flags->second & 4))) {
                    properties.erase(it);
                    --g_state.avm1_clip_property_count;
                    clip.property_flags.erase(name);
                    clip.accessors.erase(name);
                    clip.watchers.erase(name);
                    clip.active_watches.erase(name);
                    removed = true;
                }
            }
            if (!removed) {
                g_state.avm1_variables.erase(name);
            }
            break;
        }
        case 0x18:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                double number = avm1_to_number(first);
                if (!avm1_push(&stack, avm1_number(isfinite(number) ? trunc(number) : 0))) return -1;
            }
            break;
        case 0x24: {
            AVM1Value source_val, target_val, depth_val;
            if (!avm1_pop(&stack, &depth_val) || !avm1_pop(&stack, &target_val) ||
                !avm1_pop(&stack, &source_val)) return -1;
            std::string target_name;
            if (!avm1_to_string(target_val, &target_name)) return -1;
            AVM1Value src = source_val;
            if (src.type != AVM1ValueType::MovieClip) {
                std::string src_path;
                if (avm1_to_string(source_val, &src_path)) src = avm1_resolve_movieclip(src_path);
            }
            if (src.type == AVM1ValueType::MovieClip) {
                avm1_duplicate_clip(src.object_id, target_name, avm1_to_number(depth_val));
            }
            break;
        }
        case 0x25:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                AVM1Value target = first.type == AVM1ValueType::MovieClip
                    ? first : avm1_resolve_movieclip(first.string);
                if (target.type == AVM1ValueType::MovieClip &&
                    target.object_id > 0 &&
                    target.object_id < g_state.avm1_movieclips.size()) {
                    v14_remove_clip_recursive(target.object_id);
                }
            }
            break;
        case 0x2A:
            if (!avm1_pop(&stack, &first)) return -1;
            if (g_state.try_depth > 0) {
                g_state.exception_pending = true;
                g_state.pending_exception = first;
            }
            return 0;
        case 0x2B: {
            AVM1Value obj_val, ctor_val;
            if (!avm1_pop(&stack, &obj_val) || !avm1_pop(&stack, &ctor_val)) return -1;
            AVM1Value out = avm1_is_instance_of(obj_val, ctor_val) ? obj_val : avm1_null();
            if (!avm1_push(&stack, out)) return -1;
            break;
        }
        case 0x2C: {
            AVM1Value ctor_val, count_val;
            if (!avm1_pop(&stack, &ctor_val) || !avm1_pop(&stack, &count_val)) return -1;
            double raw_count = avm1_to_number(count_val);
            if (!isfinite(raw_count) || raw_count < 0 ||
                raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count) ||
                stack.size() < (size_t)raw_count) {
                set_error("Nombre d'interfaces ImplementsOp AVM1 invalide");
                return -1;
            }
            for (size_t i = 0; i < (size_t)raw_count; ++i) {
                AVM1Value iface;
                if (!avm1_pop(&stack, &iface)) return -1;
                if (ctor_val.type == AVM1ValueType::Function &&
                    ctor_val.object_id < g_state.avm1_functions.size() &&
                    iface.type == AVM1ValueType::Function &&
                    iface.object_id < g_state.avm1_functions.size()) {
                    g_state.avm1_functions[ctor_val.object_id].implemented_interfaces.push_back(
                        iface.object_id);
                }
            }
            break;
        }
        case 0x2D: {
            AVM1Value argc_val, cmd_val;
            if (!avm1_pop(&stack, &argc_val) || !avm1_pop(&stack, &cmd_val)) return -1;
            std::string cmd;
            if (!avm1_to_string(cmd_val, &cmd)) return -1;
            double raw_count = avm1_to_number(argc_val);
            if (!isfinite(raw_count) || raw_count < 0 ||
                raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count) ||
                stack.size() < (size_t)raw_count) {
                set_error("Nombre d'arguments FSCommand2 AVM1 invalide");
                return -1;
            }
            for (size_t i = 0; i < (size_t)raw_count; ++i) {
                AVM1Value ignored;
                if (!avm1_pop(&stack, &ignored)) return -1;
            }
            AVM1Value res = avm1_number(0);
            if (cmd == "GetDevice") res = avm1_string("Nintendo3DS");
            else if (cmd == "GetPlatform") res = avm1_string("3DS");
            else if (cmd == "GetLanguage") res = avm1_string("en");
            else if (cmd == "GetTimeZoneOffset") res = avm1_number(0);
            else if (cmd == "GetMaxBatteryLevel" || cmd == "GetBatteryLevel" ||
                     cmd == "GetSignalLevel" || cmd == "GetMaxSignalLevel") res = avm1_number(100);
            else if (cmd == "GetPowerSource") res = avm1_number(1);
            else if (cmd == "GetTotalPlayerMemory" || cmd == "GetFreePlayerMemory") res = avm1_number(16777216);
            else if (cmd == "GetLocaleLongDate" || cmd == "GetLocaleShortDate" || cmd == "GetLocaleTime") {
                res = avm1_string("2026-12-01");
            } else if (cmd != "SetQuality" && cmd != "SetFullScreen" && cmd != "SetSoftKeys" &&
                       cmd != "ExtendBacklightDuration" && cmd != "StartVibrate" && cmd != "StopVibrate") {
                avm1_note_gap("FSCommand2(" + cmd + ")");
            }
            if (!avm1_push(&stack, res)) return -1;
            break;
        }
        case 0x08: // ToggleQuality: rendering quality is fixed per backend.
        case 0x89: // StrictMode is a compile-time hint with no runtime effect.
            break;
        case 0x45:
            if (!avm1_pop(&stack, &first)) return -1;
            if (first.type == AVM1ValueType::MovieClip) {
                if (!avm1_push(&stack, avm1_string(
                        avm1_movieclip_target_path(first.object_id)))) return -1;
            } else if (!avm1_push(&stack, avm1_undefined())) return -1;
            break;
        case 0x29:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            {
                std::string left, right;
                if (!avm1_to_string(second, &left) || !avm1_to_string(first, &right) ||
                    !avm1_push(&stack, avm1_boolean(left < right))) return -1;
            }
            break;
        case 0x68:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            {
                std::string left, right;
                if (!avm1_to_string(second, &left) || !avm1_to_string(first, &right) ||
                    !avm1_push(&stack, avm1_boolean(left > right))) return -1;
            }
            break;
        case 0x60:
        case 0x61:
        case 0x62:
        case 0x63:
        case 0x64:
        case 0x65: {
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            uint32_t left = avm1_to_uint32(second);
            uint32_t right = avm1_to_uint32(first);
            double result = 0.0;
            if (action.opcode == 0x60) {
                result = avm1_to_int32(avm1_number((double)(left & right)));
            } else if (action.opcode == 0x61) {
                result = avm1_to_int32(avm1_number((double)(left | right)));
            } else if (action.opcode == 0x62) {
                result = avm1_to_int32(avm1_number((double)(left ^ right)));
            } else {
                uint32_t shift = right & 31;
                if (action.opcode == 0x63) {
                    result = avm1_to_int32(avm1_number((double)(left << shift)));
                } else if (action.opcode == 0x64) {
                    result = avm1_to_int32(avm1_number((double)(avm1_to_int32(second) >> shift)));
                } else {
                    result = (double)(left >> shift);
                }
            }
            if (!avm1_push(&stack, avm1_number(result))) return -1;
            break;
        }
        case 0x0A:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second) ||
                !avm1_push(&stack, avm1_number(
                    avm1_to_number(second) + avm1_to_number(first)))) return -1;
            break;
        case 0x0E:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second) ||
                !avm1_push(&stack, avm1_boolean(
                    avm1_abstract_equal(second, first)))) return -1;
            break;
        case 0x0F:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second) ||
                !avm1_push(&stack, avm1_boolean(
                    avm1_to_number(second) < avm1_to_number(first)))) return -1;
            break;
        case 0x10:
        case 0x11:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second) ||
                !avm1_push(&stack, avm1_boolean(action.opcode == 0x10
                    ? avm1_to_boolean(second) && avm1_to_boolean(first)
                    : avm1_to_boolean(second) || avm1_to_boolean(first)))) return -1;
            break;
        case 0x0B:
        case 0x0C:
        case 0x0D:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) {
                return -1;
            }
            if (action.opcode == 0x0B) {
                if (!avm1_push(&stack, avm1_number(
                    avm1_to_number(second) - avm1_to_number(first)))) return -1;
            } else if (action.opcode == 0x0C) {
                if (!avm1_push(&stack, avm1_number(
                    avm1_to_number(second) * avm1_to_number(first)))) return -1;
            } else if (!avm1_push(&stack, avm1_number(
                avm1_to_number(second) / avm1_to_number(first)))) return -1;
            break;
        case 0x12:
            if (!avm1_pop(&stack, &first) ||
                !avm1_push(&stack, avm1_boolean(!avm1_to_boolean(first)))) {
                return -1;
            }
            break;
        case 0x17:
            if (!avm1_pop(&stack, &first)) return -1;
            break;
        case 0x42:
        case 0x43: {
            if (!avm1_pop(&stack, &first)) return -1;
            double count_value = avm1_to_number(first);
            const uint32_t max_count = action.opcode == 0x42
                ? kMaxAVM1ArrayLength
                : (uint32_t)(kMaxAVM1ObjectProperties / 2);
            if (!isfinite(count_value) || count_value < 0 ||
                count_value > max_count) {
                if (!avm1_push(&stack, avm1_undefined())) return -1;
                break;
            }
            size_t count = (size_t)count_value;
            size_t values_per_entry = action.opcode == 0x42 ? 1 : 2;
            if (stack.size() < count * values_per_entry) {
                set_error("Sous-dépassement de pile dans InitObject/InitArray AVM1");
                return -1;
            }

            AVM1Value object_value;
            if (!avm1_create_object(action.opcode == 0x42, &object_value)) {
                return -1;
            }
            if (action.opcode == 0x42) {
                for (size_t index = 0; index < count; ++index) {
                    if (!avm1_pop(&stack, &first)) return -1;
                    std::string name = std::to_string(index);
                    if (!avm1_set_member(object_value, name, first)) return -1;
                }
            } else {
                for (size_t index = 0; index < count; ++index) {
                    if (!avm1_pop(&stack, &first) ||
                        !avm1_pop(&stack, &second)) {
                        return -1;
                    }
                    std::string name;
                    if (!avm1_to_string(second, &name)) {
                        set_error("Nom de propriété AVM1 invalide");
                        return -1;
                    }
                    if (!avm1_set_member(object_value, name, first)) return -1;
                }
            }
            if (!avm1_push(&stack, object_value)) return -1;
            break;
        }
        case 0x1C: {
            std::string name;
            if (!avm1_pop(&stack, &first)) {
                return -1;
            }
            if (!avm1_to_string(first, &name)) {
                set_error("Nom de variable AVM1 invalide");
                return -1;
            }
            if (!avm1_push(&stack, avm1_get_variable(name))) return -1;
            break;
        }
        case 0x1D: {
            std::string name;
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) {
                return -1;
            }
            if (!avm1_to_string(second, &name)) {
                set_error("Nom de variable AVM1 invalide");
                return -1;
            }
            if (!avm1_set_variable(name, first)) {
                return -1;
            }
            break;
        }
        case 0x3C:
        case 0x41: {
            std::string name;
            AVM1Value value = avm1_undefined();
            if (!avm1_pop(&stack, &first)) return -1;
            if (action.opcode == 0x3C) {
                if (!avm1_pop(&stack, &second) || !avm1_to_string(second, &name)) return -1;
                value = first;
            } else if (!avm1_to_string(first, &name)) return -1;
            if (!avm1_define_local(name, value)) {
                if (g_last_error[0] == '\0') set_error("Nom DefineLocal AVM1 invalide");
                return -1;
            }
            break;
        }
        case 0x3D: {
            if (!avm1_pop(&stack, &first)) return -1;
            std::string name;
            if (!avm1_to_string(first, &name)) return -1;
            if (!avm1_pop(&stack, &second)) return -1;
            double raw_count = avm1_to_number(second);
            if (!isfinite(raw_count) || raw_count < 0 ||
                raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count) ||
                stack.size() < (size_t)raw_count) {
                set_error("Nombre d'arguments CallFunction AVM1 invalide");
                return -1;
            }
            std::vector<AVM1Value> args((size_t)raw_count);
            for (size_t i = 0; i < args.size(); ++i) {
                if (!avm1_pop(&stack, &args[i])) return -1;
            }
            AVM1Value callable = avm1_get_variable(name);
            AVM1Value result = avm1_undefined();
            if (callable.type == AVM1ValueType::Function &&
                callable.object_id < g_state.avm1_functions.size()) {
                const AVM1Function &target = g_state.avm1_functions[callable.object_id];
                F3DFrame::ActionScript function_script = {};
                function_script.flags = 1;
                AVM1Value this_context = g_state.current_this;
                if (execute_avm1_action_script(
                    function_script, &target, &args, &result, &this_context) != 0) {
                    return -1;
                }
                if (g_state.exception_pending) return 0;
            } else if (name == "Array") {
                if (!avm1_create_object(true, &result)) return -1;
                if (args.size() == 1 && args[0].type == AVM1ValueType::Number) {
                    double length = args[0].number;
                    if (isfinite(length) && length >= 0 && length <= kMaxAVM1ArrayLength &&
                        length == floor(length)) {
                        g_state.avm1_objects[result.object_id].array_length = (uint32_t)length;
                    }
                } else {
                    for (size_t i = 0; i < args.size(); ++i) {
                        if (!avm1_set_member(result, std::to_string(i), args[i])) return -1;
                    }
                }
            } else if (name == "Object") {
                if (args.size() == 1 && args[0].type == AVM1ValueType::Object) result = args[0];
                else if (!avm1_create_object(false, &result)) return -1;
            } else if (name == "trace") {
                result = avm1_undefined();
            } else if (name == "getBytesLoaded" || name == "getBytesTotal") {
                // Preconverted F3DT movies are fully loaded before scripts run.
                result = avm1_number(100);
            } else if (name == "loadMovie" && args.size() >= 2) {
                std::string url;
                if (!avm1_to_string(args[0], &url)) return -1;
                AVM1Value target = args[1];
                if (target.type != AVM1ValueType::MovieClip) {
                    std::string path;
                    if (avm1_to_string(args[1], &path)) target = avm1_resolve_movieclip(path);
                }
                avm1_load_movie_into(url, target);
            } else if (name == "loadMovieNum" && !args.empty()) {
                std::string url;
                if (!avm1_to_string(args[0], &url)) return -1;
                int level_num = args.size() >= 2 ? (int)avm1_to_number(args[1]) : 0;
                if (level_num < 0) level_num = 0;
                AVM1Value target = avm1_get_or_create_level(level_num);
                avm1_load_movie_into(url, target);
            } else if (name == "unloadMovieNum" && !args.empty()) {
                int level_num = -1;
                if (args[0].type == AVM1ValueType::Number) {
                    level_num = (int)avm1_to_number(args[0]);
                } else {
                    std::string path;
                    if (avm1_to_string(args[0], &path)) {
                        if (!avm1_parse_level_name(path, &level_num)) level_num = atoi(path.c_str());
                    }
                }
                if (level_num >= 0) {
                    AVM1Value target = avm1_find_level(level_num);
                    if (target.type == AVM1ValueType::MovieClip) {
                        avm1_unload_movie(target);
                        if (level_num > 0) {
                            v14_remove_clip_recursive(target.object_id);
                            g_state.avm1_levels.erase(level_num);
                        }
                    }
                }
            } else if (name == "unloadMovie" && !args.empty()) {
                AVM1Value target = args[0];
                if (target.type != AVM1ValueType::MovieClip) {
                    std::string path;
                    if (avm1_to_string(args[0], &path)) target = avm1_resolve_movieclip(path);
                }
                avm1_unload_movie(target);
            } else if (name == "eval") {
                std::string expression;
                if (!args.empty() && avm1_to_string(args[0], &expression))
                    result = avm1_eval_expression(expression);
            } else if (name == "Number") {
                result = avm1_number(args.empty() ? 0.0 : avm1_to_number(args[0]));
            } else if (name == "String") {
                std::string converted = args.empty() ? "" : std::string();
                if (!args.empty() && !avm1_to_string(args[0], &converted)) return -1;
                result = avm1_string(converted);
            } else if (name == "Boolean") {
                result = avm1_boolean(!args.empty() && avm1_to_boolean(args[0]));
            } else if (name == "isNaN") {
                result = avm1_boolean(args.empty() || isnan(avm1_to_number(args[0])));
            } else if (name == "isFinite") {
                result = avm1_boolean(!args.empty() && isfinite(avm1_to_number(args[0])));
            } else if (name == "parseInt" || name == "parseFloat") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                char *end = NULL;
                double parsed = std::numeric_limits<double>::quiet_NaN();
                if (name == "parseFloat") {
                    parsed = strtod(text.c_str(), &end);
                } else {
                    long radix = args.size() > 1 ? (long)avm1_to_number(args[1]) : 0;
                    if (radix == 0 || (radix >= 2 && radix <= 36)) {
                        parsed = (double)strtol(text.c_str(), &end, (int)radix);
                    }
                }
                if (end == text.c_str()) parsed = std::numeric_limits<double>::quiet_NaN();
                result = avm1_number(parsed);
            } else if (name == "setInterval" || name == "setTimeout") {
                result = avm1_number(avm1_add_timer(args, name == "setInterval"));
            } else if (name == "clearInterval" || name == "clearTimeout") {
                if (!args.empty()) avm1_clear_timer((uint32_t)avm1_to_number(args[0]));
            } else if (name == "int") {
                const double value = args.empty() ? 0.0 : avm1_to_number(args[0]);
                result = avm1_number(isfinite(value) ? trunc(value) : 0.0);
            } else if (name == "getVersion") {
                result = avm1_string("WIN 8,0,0,0");
            } else if (name == "getTimer") {
                result = avm1_number((double)f3d_platform_milliseconds());
            } else if (name == "random") {
                const double range = args.empty() ? 0.0 : avm1_to_number(args[0]);
                const int limit = isfinite(range) && range > 0.0
                    ? (int)floor(std::min(range, 2147483647.0)) : 0;
                result = avm1_number(limit > 0 ? (double)(rand() % limit) : 0.0);
            } else if (name == "stopAllSounds") {
                f3d_platform_stop_sounds();
            } else if (name == "escape") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                std::string out;
                out.reserve(text.size());
                static const char hex[] = "0123456789ABCDEF";
                for (unsigned char ch : text) {
                    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= '0' && ch <= '9') || ch == '@' || ch == '*' ||
                        ch == '_' || ch == '+' || ch == '-' || ch == '.' || ch == '/') {
                        out += (char)ch;
                    } else {
                        out += '%';
                        out += hex[(ch >> 4) & 0xF];
                        out += hex[ch & 0xF];
                    }
                }
                result = avm1_string(out);
            } else if (name == "unescape") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                result = avm1_string(avm1_url_decode(text));
            } else if (name == "ASSetPropFlags") {
                if (!avm1_set_property_flags(args)) return -1;
            } else if (name == "updateAfterEvent" || name == "fscommand" ||
                       name == "print" || name == "printAsBitmap" ||
                       name == "printNum" || name == "printAsBitmapNum" ||
                       name == "showRedrawRegions") {
                // sans effet sur cette plateforme
            } else if (name == "chr" || name == "mbchr") {
                const double raw = args.empty() ? 0.0 : avm1_to_number(args[0]);
                const uint32_t cp = isfinite(raw) && raw > 0.0 ? (uint32_t)floor(raw) : 0u;
                result = avm1_string(cp ? avm1_utf8_from_cp(name == "chr" ? (cp & 0xFFu) : cp) : "");
            } else if (name == "ord" || name == "mbord") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                result = avm1_number(text.empty() ? 0.0 : (double)avm1_utf8_first_cp(text));
            } else if (name == "length" || name == "mblength") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                result = avm1_number((double)avm1_utf8_length(text));
            } else if (name == "substring" || name == "mbsubstring") {
                std::string text;
                if (!args.empty() && !avm1_to_string(args[0], &text)) return -1;
                const int start_1 = args.size() > 1 ? (int)floor(avm1_to_number(args[1])) : 1;
                const int count = args.size() > 2 ? (int)floor(avm1_to_number(args[2])) : -1;
                const int start_0 = start_1 > 0 ? start_1 - 1 : 0;
                result = avm1_string(avm1_utf8_extract(text, start_0, count));
            } else if (name == "targetPath") {
                AVM1Value clip = args.empty() ? g_state.current_this : args[0];
                if (clip.type == AVM1ValueType::MovieClip &&
                    clip.object_id < g_state.avm1_movieclips.size()) {
                    result = avm1_string(avm1_movieclip_target_path(clip.object_id));
                } else {
                    result = avm1_undefined();
                }
            } else if (name == "loadVariables" && args.size() >= 2) {
                std::string url, body;
                if (!avm1_to_string(args[0], &url)) return -1;
                AVM1Value target = args[1];
                if (target.type != AVM1ValueType::MovieClip && target.type != AVM1ValueType::Object) {
                    std::string path;
                    if (avm1_to_string(args[1], &path)) target = avm1_resolve_movieclip(path);
                }
                if ((target.type == AVM1ValueType::MovieClip || target.type == AVM1ValueType::Object) &&
                    avm1_read_local_text(url, &body)) {
                    avm1_loadvars_decode(target, body);
                }
            } else if (name == "loadVariablesNum" && !args.empty()) {
                std::string url, body;
                if (!avm1_to_string(args[0], &url)) return -1;
                int level_num = args.size() >= 2 ? (int)avm1_to_number(args[1]) : 0;
                if (level_num < 0) level_num = 0;
                AVM1Value target = avm1_get_or_create_level(level_num);
                if (target.type == AVM1ValueType::MovieClip && avm1_read_local_text(url, &body)) {
                    avm1_loadvars_decode(target, body);
                }
            } else if ((name == "nextScene" || name == "prevScene") &&
                       g_state.current_this.type == AVM1ValueType::MovieClip) {
                const uint32_t cur = g_state.avm1_movieclips[g_state.current_this.object_id].current_frame;
                const uint32_t next = name == "nextScene" ? cur + 1 : (cur > 0 ? cur - 1 : 0);
                avm1_set_movieclip_frame(g_state.current_this.object_id, next);
            } else if (name == "duplicateMovieClip" && args.size() >= 3) {
                AVM1Value target = args[0];
                if (target.type != AVM1ValueType::MovieClip) {
                    std::string path;
                    if (avm1_to_string(args[0], &path)) target = avm1_resolve_movieclip(path);
                }
                if (target.type == AVM1ValueType::MovieClip) {
                    if (!avm1_push(&stack, args[2]) || !avm1_push(&stack, args[1]) ||
                        !avm1_push(&stack, avm1_number(2.0)) ||
                        !avm1_push(&stack, target) ||
                        !avm1_push(&stack, avm1_string("duplicateMovieClip"))) return -1;
                    goto dispatch_call_method;
                }
            } else if (name == "removeMovieClip" && args.size() >= 1) {
                AVM1Value target = args[0];
                if (target.type != AVM1ValueType::MovieClip) {
                    std::string path;
                    if (avm1_to_string(args[0], &path)) target = avm1_resolve_movieclip(path);
                }
                if (target.type == AVM1ValueType::MovieClip) {
                    if (!avm1_push(&stack, avm1_number(0.0)) ||
                        !avm1_push(&stack, target) ||
                        !avm1_push(&stack, avm1_string("removeMovieClip"))) return -1;
                    goto dispatch_call_method;
                }
            } else if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                       (name == "attachMovie" || name == "createEmptyMovieClip" ||
                        name == "createTextField" || name == "duplicateMovieClip" ||
                        name == "removeMovieClip" || name == "getNextHighestDepth" ||
                        name == "getInstanceAtDepth" || name == "getDepth" ||
                        name == "swapDepths" || name == "hitTest" ||
                        name == "play" || name == "stop" ||
                        name == "gotoAndPlay" || name == "gotoAndStop" ||
                        name == "nextFrame" || name == "prevFrame" ||
                        name == "startDrag" || name == "stopDrag" ||
                        name == "setMask" || name == "getBounds" ||
                        name == "getRect" || name == "localToGlobal" ||
                        name == "globalToLocal" || name == "clear" ||
                        name == "beginFill" || name == "beginGradientFill" ||
                        name == "beginBitmapFill" || name == "endFill" ||
                        name == "lineStyle" || name == "moveTo" ||
                        name == "lineTo" || name == "curveTo" ||
                        name == "attachBitmap" || name == "attachAudio")) {
                for (auto rit = args.rbegin(); rit != args.rend(); ++rit) {
                    if (!avm1_push(&stack, *rit)) return -1;
                }
                if (!avm1_push(&stack, avm1_number((double)args.size())) ||
                    !avm1_push(&stack, g_state.current_this) ||
                    !avm1_push(&stack, avm1_string(name))) return -1;
                goto dispatch_call_method;
            } else {
                avm1_note_gap("fonction globale : " + name + "()");
            }
            if (!avm1_push(&stack, result)) return -1;
            break;
        }
        case 0x3E:
            if (!avm1_pop(&stack, &first)) return -1;
            if (return_value) *return_value = first;
            return 0;
        case 0x13:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            {
                std::string left, right;
                if (!avm1_to_string(second, &left) || !avm1_to_string(first, &right) ||
                    !avm1_push(&stack, avm1_boolean(left == right))) return -1;
            }
            break;
        case 0x14:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                std::string converted;
                if (!avm1_to_string(first, &converted) ||
                    !avm1_push(&stack, avm1_number(
                        (double)avm1_utf16_units(converted).size()))) return -1;
            }
            break;
        case 0x15: {
            AVM1Value count_val, index_val, str_val;
            if (!avm1_pop(&stack, &count_val) || !avm1_pop(&stack, &index_val) ||
                !avm1_pop(&stack, &str_val)) return -1;
            std::string text;
            if (!avm1_to_string(str_val, &text)) return -1;
            const std::vector<uint16_t> units = avm1_utf16_units(text);
            int idx = (int)avm1_to_number(index_val);
            int cnt = (int)avm1_to_number(count_val);
            if (idx < 1) idx = 1;
            const size_t start = (size_t)(idx - 1);
            const size_t length = cnt > 0 && start < units.size()
                ? std::min((size_t)cnt, units.size() - start) : 0;
            std::string out = avm1_utf16_extract(units, start, length);
            if (!avm1_push(&stack, avm1_string(out))) return -1;
            break;
        }
        case 0x21:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            {
                std::string left;
                std::string right;
                if (!avm1_to_string(second, &left) || !avm1_to_string(first, &right) ||
                    left.size() + right.size() > kMaxAVM1StringBytes) {
                    set_error("Résultat StringAdd AVM1 trop long"); return -1;
                }
                left += right;
                if (!avm1_push(&stack, avm1_string(left))) return -1;
            }
            break;
        case 0x22: {
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            std::string target_path;
            double raw_property = avm1_to_number(first);
            if (!avm1_to_string(second, &target_path)) return -1;
            if (!isfinite(raw_property) || raw_property < 0 || raw_property > 21) {
                if (!avm1_push(&stack, avm1_undefined())) return -1;
                break;
            }
            AVM1Value clip = avm1_resolve_movieclip(target_path);
            if (!avm1_get_movieclip_property(clip, (int)raw_property, &first) ||
                !avm1_push(&stack, first)) return -1;
            break;
        }
        case 0x23: {
            AVM1Value target;
            if (!avm1_pop(&stack, &first) ||
                !avm1_pop(&stack, &second) ||
                !avm1_pop(&stack, &target)) return -1;
            std::string target_path;
            double raw_property = avm1_to_number(second);
            if (!avm1_to_string(target, &target_path)) return -1;
            if (!isfinite(raw_property) || raw_property < 0 || raw_property > 21) break;
            AVM1Value clip = avm1_resolve_movieclip(target_path);
            if (!avm1_set_movieclip_property(clip, (int)raw_property, first)) return -1;
            break;
        }
        case 0x50:
        case 0x51:
            if (!avm1_pop(&stack, &first) || !avm1_push(&stack,
                avm1_number(avm1_to_number(first) + (action.opcode == 0x50 ? 1 : -1)))) return -1;
            break;
        case 0x3F:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            if (!avm1_push(&stack, avm1_number(
                fmod(avm1_to_number(second), avm1_to_number(first))))) return -1;
            break;
        case 0x30:
            if (!avm1_pop(&stack, &first)) return -1;
            {
                double range = avm1_to_number(first);
                int limit = isfinite(range) && range > 0
                    ? (int)floor(std::min(range, 2147483647.0)) : 0;
                double value = limit > 0 ? (double)(rand() % limit) : 0.0;
                if (!avm1_push(&stack, avm1_number(value))) return -1;
            }
            break;
        case 0x34:
            if (!avm1_push(&stack, avm1_number(f3d_platform_milliseconds()))) return -1;
            break;
        case 0x40: {
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) return -1;
            std::string class_name;
            if (!avm1_to_string(first, &class_name)) return -1;
            double raw_count = avm1_to_number(second);
            if (!isfinite(raw_count) || raw_count < 0 ||
                raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count) ||
                stack.size() < (size_t)raw_count) {
                set_error("Nombre d'arguments NewObject AVM1 invalide"); return -1;
            }
            std::vector<AVM1Value> args((size_t)raw_count);
            for (size_t i = 0; i < args.size(); ++i) if (!avm1_pop(&stack, &args[i])) return -1;
            AVM1Value created = avm1_undefined();
            if (class_name == "Array") {
                if (!avm1_create_object(true, &created)) return -1;
                if (args.size() == 1 && args[0].type == AVM1ValueType::Number) {
                    double length = args[0].number;
                    if (!isfinite(length) || length < 0 || length > kMaxAVM1ArrayLength ||
                        length != floor(length)) {
                        set_error("Longueur Array AVM1 invalide"); return -1;
                    }
                    g_state.avm1_objects[created.object_id].array_length = (uint32_t)length;
                } else {
                    for (size_t i = 0; i < args.size(); ++i) {
                        if (!avm1_set_member(created, std::to_string(i), args[i])) return -1;
                    }
                }
            } else if (class_name == "Object") {
                if (args.size() == 1 && args[0].type == AVM1ValueType::Object) created = args[0];
                else if (!avm1_create_object(false, &created)) return -1;
            } else if (class_name == "String") {
                std::string converted = args.empty() ? "" : std::string();
                if (!args.empty() && !avm1_to_string(args[0], &converted)) return -1;
                created = avm1_string(converted);
            } else if (class_name == "Number") {
                created = avm1_number(args.empty() ? 0.0 : avm1_to_number(args[0]));
            } else if (class_name == "Boolean") {
                created = avm1_boolean(!args.empty() && avm1_to_boolean(args[0]));
            } else if (class_name == "Date") {
                if (!avm1_make_native_object("Date", &created)) return -1;
                AVM1Object &date = g_state.avm1_objects[created.object_id];
                if (args.size() == 1) {
                    date.native_number = avm1_to_number(args[0]);
                } else if (args.size() >= 2) {
                    struct tm parts = {};
                    parts.tm_year = (int)avm1_to_number(args[0]) - 1900;
                    parts.tm_mon = (int)avm1_to_number(args[1]);
                    parts.tm_mday = args.size() > 2 ? (int)avm1_to_number(args[2]) : 1;
                    parts.tm_hour = args.size() > 3 ? (int)avm1_to_number(args[3]) : 0;
                    parts.tm_min = args.size() > 4 ? (int)avm1_to_number(args[4]) : 0;
                    parts.tm_sec = args.size() > 5 ? (int)avm1_to_number(args[5]) : 0;
                    parts.tm_isdst = -1;
                    const time_t seconds = mktime(&parts);
                    date.native_number = seconds == (time_t)-1 ? NAN
                        : (double)seconds * 1000.0 + (args.size() > 6 ? avm1_to_number(args[6]) : 0.0);
                } else {
                    date.native_number = avm1_now_ms();
                }
            } else if (class_name == "Sound") {
                if (!avm1_make_native_object("Sound", &created)) return -1;
                AVM1Object &sound_obj = g_state.avm1_objects[created.object_id];
                sound_obj.native_number = 100;  // volume
                sound_obj.native_int = -1;
                if (!args.empty()) {
                    AVM1Value target = args[0];
                    if (target.type != AVM1ValueType::MovieClip) {
                        std::string path;
                        if (avm1_to_string(args[0], &path)) target = avm1_resolve_movieclip(path);
                    }
                    if (target.type == AVM1ValueType::MovieClip) {
                        sound_obj.native_target = target;
                    }
                }
            } else {
                bool native_constructed = false;
                if (!avm1_construct_native(class_name, args, &created, &native_constructed)) return -1;
                if (!native_constructed) {
                    AVM1Value constructor = avm1_get_variable(class_name);
                    if (constructor.type != AVM1ValueType::Function) avm1_note_gap("new " + class_name + "()");
                    if (constructor.type == AVM1ValueType::Function &&
                        constructor.object_id < g_state.avm1_functions.size()) {
                        if (!avm1_create_object(false, &created)) return -1;
                        g_state.avm1_objects[created.object_id].constructor_id = constructor.object_id;
                        g_state.avm1_objects[created.object_id].prototype_id =
                            g_state.avm1_functions[constructor.object_id].prototype_id;
                        const AVM1Function &target = g_state.avm1_functions[constructor.object_id];
                        F3DFrame::ActionScript function_script = {};
                        function_script.flags = 1;
                        AVM1Value ctor_result = avm1_undefined();
                        if (execute_avm1_action_script(
                            function_script, &target, &args, &ctor_result, &created) != 0) return -1;
                        if (g_state.exception_pending) return 0;
                        if (ctor_result.type == AVM1ValueType::Object ||
                            ctor_result.type == AVM1ValueType::Function ||
                            ctor_result.type == AVM1ValueType::MovieClip) {
                            created = ctor_result;
                        }
                    }
                }
            }
            if (!avm1_push(&stack, created)) return -1;
            break;
        }
        case 0x44:
            if (!avm1_pop(&stack, &first)) return -1;
            switch (first.type) {
            case AVM1ValueType::Undefined: if (!avm1_push(&stack, avm1_string("undefined"))) return -1; break;
            case AVM1ValueType::Null: if (!avm1_push(&stack, avm1_string("null"))) return -1; break;
            case AVM1ValueType::Boolean: if (!avm1_push(&stack, avm1_string("boolean"))) return -1; break;
            case AVM1ValueType::Number: if (!avm1_push(&stack, avm1_string("number"))) return -1; break;
            case AVM1ValueType::String: if (!avm1_push(&stack, avm1_string("string"))) return -1; break;
            case AVM1ValueType::Object: if (!avm1_push(&stack, avm1_string("object"))) return -1; break;
            case AVM1ValueType::Function: if (!avm1_push(&stack, avm1_string("function"))) return -1; break;
            case AVM1ValueType::MovieClip: if (!avm1_push(&stack, avm1_string("movieclip"))) return -1; break;
            }
            break;
        case 0x8E:
        case 0x9B: {
            const size_t end = action.payload_offset + action.payload_length;
            size_t offset = action.payload_offset;
            auto read_string = [&](std::string *out) -> bool {
                size_t string_end = offset;
                while (string_end < end && bytecode[string_end] != 0) ++string_end;
                if (string_end == end || string_end - offset > kMaxAVM1StringBytes) return false;
                *out = avm1_decode_swf_string(bytecode + offset, string_end - offset);
                offset = string_end + 1;
                return true;
            };
            AVM1Function definition;
            if (!read_string(&definition.name) || offset + 2 > end) {
                set_error("Définition de fonction AVM1 tronquée"); return -1;
            }
            uint16_t parameter_count = (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
            offset += 2;
            if (parameter_count > 256) {
                set_error("Trop de paramètres dans une fonction AVM1"); return -1;
            }
            if (action.opcode == 0x8E) {
                if (offset + 3 > end) { set_error("En-tête DefineFunction2 AVM1 tronqué"); return -1; }
                definition.register_count = bytecode[offset++];
                definition.flags = (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
                offset += 2;
                definition.is_function2 = true;
                if (definition.flags & ~0x01FF) {
                    set_error("Indicateurs DefineFunction2 AVM1 invalides");
                    return -1;
                }
            }
            definition.defining_clip_id = g_state.current_this.type == AVM1ValueType::MovieClip
                ? g_state.current_this.object_id : 0;
            for (uint16_t i = 0; i < parameter_count; ++i) {
                uint8_t register_index = 0;
                if (action.opcode == 0x8E) {
                    if (offset >= end) { set_error("Registre de paramètre AVM1 absent"); return -1; }
                    register_index = bytecode[offset++];
                    if (register_index > definition.register_count) {
                        set_error("Registre de paramètre DefineFunction2 hors limites");
                        return -1;
                    }
                }
                std::string parameter;
                if (!read_string(&parameter)) { set_error("Nom de paramètre AVM1 invalide"); return -1; }
                definition.parameters.push_back(parameter);
                definition.parameter_registers.push_back(register_index);
            }
            if (offset + 2 > end) { set_error("Corps de fonction AVM1 absent"); return -1; }
            uint16_t code_size = (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
            offset += 2;
            if (offset != end || code_size > action_bytecode.size() - end) {
                set_error("Taille du corps de fonction AVM1 invalide"); return -1;
            }
            definition.program = std::make_shared<AVM1Program>();
            definition.program->bytecode.assign(
                bytecode + end, bytecode + end + code_size);
            definition.constants = constants;
            definition.captured_scopes = g_state.avm1_local_scopes;
            size_t new_captured_variables = 0;
            for (const auto &scope : definition.captured_scopes) {
                if (!scope->captured) new_captured_variables += scope->variables.size();
            }
            if (new_captured_variables >
                kMaxAVM1CapturedVariables - g_state.avm1_captured_variable_count) {
                set_error("Limite de variables AVM1 capturées dépassée");
                return -1;
            }
            auto retain_captured_scopes = [&]() {
                for (const auto &scope : definition.captured_scopes) {
                    if (scope->captured) continue;
                    scope->captured = true;
                    g_state.avm1_captured_variable_count += scope->variables.size();
                }
            };
            AVM1Value function_value;
            function_value.type = AVM1ValueType::Function;
            AVM1Value previous = definition.name.empty()
                ? avm1_undefined() : avm1_get_variable(definition.name);
            const bool replacing_function =
                previous.type == AVM1ValueType::Function &&
                previous.object_id < g_state.avm1_functions.size() &&
                g_state.avm1_functions[previous.object_id].defining_clip_id ==
                    definition.defining_clip_id;
            const size_t previous_scope_references = replacing_function
                ? g_state.avm1_functions[previous.object_id].captured_scopes.size() : 0;
            if (g_state.avm1_closure_scope_references < previous_scope_references ||
                definition.captured_scopes.size() >
                    kMaxAVM1ClosureScopeReferences -
                        (g_state.avm1_closure_scope_references - previous_scope_references)) {
                set_error("Limite de portées de fermeture AVM1 dépassée");
                return -1;
            }
            bool created_function = false;
            if (replacing_function) {
                AVM1Function &old_function = g_state.avm1_functions[previous.object_id];
                definition.prototype_id = old_function.prototype_id;
                definition.id = previous.object_id;
                const size_t old_bytecode_size = old_function.program
                    ? old_function.program->bytecode.size() : 0;
                size_t remaining = g_state.avm1_function_bytes > old_bytecode_size
                    ? g_state.avm1_function_bytes - old_bytecode_size : 0;
                if (definition.program->bytecode.size() > kMaxAVM1FunctionBytes ||
                    remaining > kMaxAVM1FunctionBytes - definition.program->bytecode.size()) {
                    set_error("Mémoire des fonctions AVM1 dépassée"); return -1;
                }
                retain_captured_scopes();
                g_state.avm1_function_bytes =
                    remaining + definition.program->bytecode.size();
                g_state.avm1_closure_scope_references =
                    g_state.avm1_closure_scope_references - previous_scope_references +
                    definition.captured_scopes.size();
                if (old_function.program) {
                    g_state.avm1_decoded_action_cache_bytes -=
                        old_function.program->decoded_actions.capacity() *
                        sizeof(AVM1ActionRecord);
                }
                old_function = std::move(definition);
                function_value.object_id = previous.object_id;
            } else {
                const size_t fn_bytes = definition.program->bytecode.size();
                if (g_state.avm1_free_function_ids.empty() &&
                    (g_state.avm1_functions.size() >= kMaxAVM1Functions ||
                     g_state.avm1_function_bytes >= kMaxAVM1FunctionBytes ||
                     fn_bytes > kMaxAVM1FunctionBytes - g_state.avm1_function_bytes)) {
                    avm1_collect_garbage(arguments, this_value, function, &registers, &stack);
                }
                if ((g_state.avm1_free_function_ids.empty() &&
                     g_state.avm1_functions.size() >= kMaxAVM1Functions) ||
                    fn_bytes > kMaxAVM1FunctionBytes ||
                    g_state.avm1_function_bytes > kMaxAVM1FunctionBytes - fn_bytes) {
                    set_error("Limite mémoire des fonctions AVM1 dépassée"); return -1;
                }
                g_state.avm1_function_bytes += fn_bytes;
                AVM1Value prototype;
                if (!avm1_create_object(false, &prototype)) return -1;
                definition.prototype_id = prototype.object_id;
                retain_captured_scopes();
                g_state.avm1_closure_scope_references +=
                    definition.captured_scopes.size();
                if (!g_state.avm1_free_function_ids.empty()) {
                    const uint32_t reused_id = g_state.avm1_free_function_ids.back();
                    g_state.avm1_free_function_ids.pop_back();
                    definition.id = reused_id;
                    definition.allocated = true;
                    g_state.avm1_functions[reused_id] = std::move(definition);
                    function_value.object_id = reused_id;
                } else {
                    definition.id = (uint32_t)g_state.avm1_functions.size();
                    definition.allocated = true;
                    g_state.avm1_functions.push_back(std::move(definition));
                    function_value.object_id = (uint32_t)(g_state.avm1_functions.size() - 1);
                }
                created_function = true;
            }
            if (created_function) {
                AVM1Value prototype;
                prototype.type = AVM1ValueType::Object;
                prototype.object_id = g_state.avm1_functions[function_value.object_id].prototype_id;
                if (!avm1_set_member(prototype, "constructor", function_value)) return -1;
            }
            if (!g_state.avm1_functions[function_value.object_id].name.empty()) {
                if (!avm1_set_variable(
                    g_state.avm1_functions[function_value.object_id].name, function_value)) return -1;
            } else if (!avm1_push(&stack, function_value)) return -1;
            break;
        }
        case 0x47:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) {
                return -1;
            }
            if (first.type == AVM1ValueType::String ||
                second.type == AVM1ValueType::String) {
                std::string left;
                std::string right;
                if (!avm1_to_string(second, &left) ||
                    !avm1_to_string(first, &right) ||
                    left.size() + right.size() > kMaxAVM1StringBytes) {
                    set_error("Résultat de chaîne AVM1 trop long");
                    return -1;
                }
                left += right;
                if (!avm1_push(&stack, avm1_string(left))) return -1;
            } else if (!avm1_push(&stack, avm1_number(
                avm1_to_number(second) + avm1_to_number(first)))) {
                return -1;
            }
            break;
        case 0x48:
        case 0x49:
        case 0x66:
        case 0x67:
            if (!avm1_pop(&stack, &first) || !avm1_pop(&stack, &second)) {
                return -1;
            }
            if (action.opcode == 0x48) {
                if (!avm1_push(&stack, avm1_boolean(
                    avm1_abstract_less(second, first)))) return -1;
            } else if (action.opcode == 0x49) {
                if (!avm1_push(&stack, avm1_boolean(
                    avm1_abstract_equal(second, first)))) return -1;
            } else if (action.opcode == 0x66) {
                if (!avm1_push(&stack, avm1_boolean(
                    first.type == second.type && avm1_abstract_equal(second, first)))) return -1;
            } else if (!avm1_push(&stack, avm1_boolean(
                avm1_abstract_less(first, second)))) return -1;
            break;
        case 0x54: {
            AVM1Value constructor, instance;
            if (!avm1_pop(&stack, &constructor) || !avm1_pop(&stack, &instance)) return -1;
            if (!avm1_push(&stack, avm1_boolean(avm1_is_instance_of(instance, constructor)))) return -1;
            break;
        }
        case 0x69: {
            AVM1Value superclass, subclass;
            if (!avm1_pop(&stack, &superclass) || !avm1_pop(&stack, &subclass)) return -1;
            if (superclass.type == AVM1ValueType::Function &&
                subclass.type == AVM1ValueType::Function &&
                superclass.object_id < g_state.avm1_functions.size() &&
                subclass.object_id < g_state.avm1_functions.size()) {
                AVM1Value prototype;
                if (!avm1_create_object(false, &prototype)) return -1;
                AVM1Object &prototype_object = g_state.avm1_objects[prototype.object_id];
                prototype_object.prototype_id =
                    g_state.avm1_functions[superclass.object_id].prototype_id;
                g_state.avm1_functions[subclass.object_id].prototype_id = prototype.object_id;
                if (!avm1_set_member(prototype, "constructor", subclass)) return -1;
            }
            break;
        }
        case 0x83:
            // Browser navigation and external SWF loading are outside this player.
            break;
        case 0x9A: {
            AVM1Value target, url;
            if (!avm1_pop(&stack, &target) || !avm1_pop(&stack, &url)) return -1;
            const uint8_t flags = action.payload_length >= 1 ? operands[0] : 0;
            if ((flags & 0x40) != 0) {
                std::string url_str;
                if (!avm1_to_string(url, &url_str)) return -1;
                AVM1Value mc_target = target;
                if (mc_target.type != AVM1ValueType::MovieClip) {
                    std::string path;
                    if (avm1_to_string(target, &path)) mc_target = avm1_resolve_movieclip(path);
                }
                avm1_load_movie_into(url_str, mc_target);
            }
            break;
        }
        case 0x4A:
            if (!avm1_pop(&stack, &first) ||
                !avm1_push(&stack, avm1_number(avm1_to_number(first)))) {
                return -1;
            }
            break;
        case 0x4B: {
            std::string text;
            if (!avm1_pop(&stack, &first)) {
                return -1;
            }
            if (!avm1_to_string(first, &text)) {
                set_error("Conversion en chaîne AVM1 impossible");
                return -1;
            }
            if (!avm1_push(&stack, avm1_string(text))) return -1;
            break;
        }
        case 0x4C:
            if (stack.empty()) {
                set_error("Sous-dépassement de pile AVM1");
                return -1;
            }
            if (!avm1_push(&stack, stack.back())) return -1;
            break;
        case 0x4D:
            if (stack.size() < 2) {
                set_error("Sous-dépassement de pile AVM1");
                return -1;
            }
            std::swap(stack[stack.size() - 1], stack[stack.size() - 2]);
            break;
        case 0x4E: {
            if (!avm1_pop(&stack, &first) ||
                !avm1_pop(&stack, &second)) {
                return -1;
            }
            std::string name;
            if (!avm1_to_string(first, &name)) {
                set_error("Nom de propriété AVM1 invalide");
                return -1;
            }
            if (!avm1_get_member(second, name, &first) ||
                !avm1_push(&stack, first)) {
                return -1;
            }
            break;
        }
        case 0x4F: {
            AVM1Value target;
            if (!avm1_pop(&stack, &first) ||
                !avm1_pop(&stack, &second) ||
                !avm1_pop(&stack, &target)) {
                return -1;
            }
            std::string name;
            if (!avm1_to_string(second, &name)) {
                set_error("Nom de propriété AVM1 invalide");
                return -1;
            }
            if (!avm1_set_member(target, name, first)) return -1;
            break;
        }
        case 0x52:
        dispatch_call_method: {
            AVM1Value object;
            AVM1Value method_value;
            AVM1Value count_value;
            if (!avm1_pop(&stack, &method_value) ||
                !avm1_pop(&stack, &object) ||
                !avm1_pop(&stack, &count_value)) return -1;
            std::string method;
            if (!avm1_to_string(method_value, &method)) {
                set_error("Nom de méthode AVM1 invalide");
                return -1;
            }
            double raw_count = avm1_to_number(count_value);
            if (!isfinite(raw_count) || raw_count < 0 ||
                raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count)) {
                set_error("Nombre d'arguments CallMethod AVM1 invalide");
                return -1;
            }
            std::vector<AVM1Value> args((size_t)raw_count);
            for (size_t i = 0; i < args.size(); ++i) {
                if (!avm1_pop(&stack, &args[i])) return -1;
            }
            AVM1Value result = avm1_undefined();
            AVM1Value method_callable = avm1_undefined();
            AVM1Value call_this = object;
            std::vector<AVM1Value> call_args = args;
            if (object.type == AVM1ValueType::Function && method.empty()) {
                method_callable = object;
            } else if (object.type == AVM1ValueType::Function &&
                       (method == "call" || method == "apply")) {
                method_callable = object;
                call_this = args.empty() ? g_state.current_this : args[0];
                call_args.assign(args.empty() ? args.end() : args.begin() + 1, args.end());
                if (method == "apply") {
                    call_args.clear();
                    if (args.size() > 1 && !avm1_array_read(args[1], &call_args)) call_args.clear();
                }
            } else if ((object.type == AVM1ValueType::Object ||
                        object.type == AVM1ValueType::MovieClip) && !method.empty()) {
                if (!avm1_get_member(object, method, &method_callable)) return -1;
            } else if (object.type == AVM1ValueType::Undefined || object.type == AVM1ValueType::Null) {
                avm1_note_gap("appel sur undefined/null : ." + method + "()");
            }
            bool native_handled = false;
            if (method_callable.type != AVM1ValueType::Function &&
                object.type == AVM1ValueType::Object &&
                object.object_id < g_state.avm1_objects.size() &&
                !g_state.avm1_objects[object.object_id].native_class.empty()) {
                if (!avm1_call_native_method(object, method, args, &result, &native_handled)) return -1;
            }
            if (object.type == AVM1ValueType::Object &&
                object.object_id < g_state.avm1_objects.size() &&
                g_state.avm1_objects[object.object_id].native_class == "SuperProxy") {
                const AVM1Object &proxy = g_state.avm1_objects[object.object_id];
                call_this = proxy.native_target;
                if (method.empty() && proxy.native_int >= 0) {
                    method_callable.type = AVM1ValueType::Function;
                    method_callable.object_id = (uint32_t)proxy.native_int;
                }
            }
            if (native_handled) {
                // résultat déjà calculé par l'objet natif
            } else if (method_callable.type == AVM1ValueType::Function &&
                method_callable.object_id < g_state.avm1_functions.size()) {
                const AVM1Function &target = g_state.avm1_functions[method_callable.object_id];
                F3DFrame::ActionScript function_script = {};
                function_script.flags = 1;
                if (execute_avm1_action_script(
                    function_script, &target, &call_args, &result, &call_this) != 0) {
                    return -1;
                }
                if (g_state.exception_pending) return 0;
            } else if (object.type == AVM1ValueType::Number || object.type == AVM1ValueType::Boolean) {
                if (method == "toString") {
                    std::string text;
                    if (object.type == AVM1ValueType::Number) {
                        int radix = 10;
                        if (!args.empty()) {
                            const double raw_radix = avm1_to_number(args[0]);
                            if (isfinite(raw_radix) &&
                                raw_radix >= std::numeric_limits<int>::min() &&
                                raw_radix <= std::numeric_limits<int>::max())
                                radix = (int)raw_radix;
                        }
                        text = avm1_number_to_radix(object.number, radix);
                    } else if (!avm1_to_string(object, &text)) return -1;
                    result = avm1_string(text);
                } else if (method == "valueOf") {
                    result = object;
                } else if (method == "toLocaleString") {
                    std::string text;
                    if (!avm1_to_string(object, &text)) return -1;
                    result = avm1_string(text);
                } else if (object.type == AVM1ValueType::Number &&
                           (method == "toFixed" || method == "toExponential" ||
                            method == "toPrecision")) {
                    const int default_precision = 0;
                    const int maximum_precision = method == "toPrecision" ? 21 : 20;
                    int precision = default_precision;
                    bool valid_precision = true;
                    const bool precision_omitted = args.empty() ||
                        args[0].type == AVM1ValueType::Undefined;
                    if (method == "toPrecision" && precision_omitted) {
                        result = avm1_string(avm1_number_to_radix(object.number, 10));
                        valid_precision = false;
                    } else if (!precision_omitted) {
                        const double raw_precision = avm1_to_number(args[0]);
                        const int minimum_precision = method == "toPrecision" ? 1 : 0;
                        if (!isfinite(raw_precision) ||
                            raw_precision < minimum_precision ||
                            raw_precision > maximum_precision ||
                            raw_precision != floor(raw_precision)) {
                            avm1_note_gap("Number." + method + ": invalid precision");
                            result = avm1_undefined();
                            valid_precision = false;
                        } else {
                            precision = (int)raw_precision;
                        }
                    }
                    if (valid_precision) {
                        char format[16];
                        char buffer[512];
                        if (method == "toFixed") {
                            snprintf(format, sizeof(format), "%%.%df", precision);
                        } else if (method == "toExponential") {
                            snprintf(format, sizeof(format), "%%.%de",
                                precision_omitted ? 17 : precision);
                        } else {
                            snprintf(format, sizeof(format), "%%.%dg", precision);
                        }
                        if (isnan(object.number)) {
                            strcpy(buffer, "NaN");
                        } else if (isinf(object.number)) {
                            strcpy(buffer, object.number < 0 ? "-Infinity" : "Infinity");
                        } else if (method == "toFixed" && fabs(object.number) >= 1e21) {
                            const std::string text = avm1_number_to_radix(object.number, 10);
                            if (text.size() >= sizeof(buffer)) {
                                set_error("Résultat Number formatting AVM1 trop long");
                                return -1;
                            }
                            memcpy(buffer, text.c_str(), text.size() + 1);
                        } else {
                            const int written = snprintf(buffer, sizeof(buffer), format, object.number);
                            if (written < 0 || (size_t)written >= sizeof(buffer)) {
                                set_error("Résultat Number formatting AVM1 trop long");
                                return -1;
                            }
                        }
                        if (method == "toExponential" && precision_omitted) {
                            char *exponent = strchr(buffer, 'e');
                            if (exponent) {
                                char *mantissa_end = exponent - 1;
                                while (mantissa_end > buffer && *mantissa_end == '0')
                                    *mantissa_end-- = '\0';
                                if (mantissa_end > buffer && *mantissa_end == '.')
                                    *mantissa_end = '\0';
                            }
                        }
                        char *exponent = strchr(buffer, 'e');
                        if (!exponent) exponent = strchr(buffer, 'E');
                        if (exponent) {
                            const int exponent_value = atoi(exponent + 1);
                            char normalized[16];
                            snprintf(normalized, sizeof(normalized), "e%+d", exponent_value);
                            const size_t prefix_size = (size_t)(exponent - buffer);
                            if (prefix_size + strlen(normalized) >= sizeof(buffer)) {
                                set_error("Résultat Number formatting AVM1 trop long");
                                return -1;
                            }
                            strcpy(buffer + prefix_size, normalized);
                        }
                        result = avm1_string(buffer);
                    }
                }
            } else if (object.type == AVM1ValueType::String) {
                const std::string &text = object.string;
                const std::vector<uint16_t> units = avm1_utf16_units(text);
                const size_t unit_count = units.size();
                if (method == "toLowerCase" || method == "toUpperCase") {
                    std::string changed = text;
                    for (char &ch : changed) {
                        unsigned char c = (unsigned char)ch;
                        if (c < 0x80)
                            ch = (char)(method == "toLowerCase" ? tolower(c) : toupper(c));
                    }
                    result = avm1_string(changed);
                } else if (method == "indexOf") {
                    if (!args.empty()) {
                        std::string needle_text;
                        if (!avm1_to_string(args[0], &needle_text)) return -1;
                        const std::vector<uint16_t> needle = avm1_utf16_units(needle_text);
                        const double raw_start = args.size() > 1
                            ? avm1_to_number(args[1]) : 0.0;
                        size_t start = raw_start == INFINITY ? unit_count :
                            isfinite(raw_start) && raw_start > 0
                            ? (size_t)std::min(raw_start, (double)unit_count) : 0;
                        size_t found = std::string::npos;
                        if (needle.empty()) found = start;
                        else if (needle.size() <= unit_count) {
                            for (size_t index = start; index + needle.size() <= unit_count; ++index) {
                                if (std::equal(needle.begin(), needle.end(), units.begin() + index)) {
                                    found = index;
                                    break;
                                }
                            }
                        }
                        result = avm1_number(found == std::string::npos ? -1 : (double)found);
                    }
                } else if (method == "lastIndexOf") {
                    if (!args.empty()) {
                        std::string needle_text;
                        if (!avm1_to_string(args[0], &needle_text)) return -1;
                        const std::vector<uint16_t> needle = avm1_utf16_units(needle_text);
                        const double raw_start = args.size() > 1
                            ? avm1_to_number(args[1]) : (double)unit_count;
                        const size_t from = !isfinite(raw_start) || raw_start >= (double)unit_count
                            ? unit_count : raw_start <= 0 ? 0 : (size_t)raw_start;
                        size_t found = std::string::npos;
                        if (needle.empty()) found = from;
                        else if (needle.size() <= unit_count) {
                            size_t index = std::min(from, unit_count - needle.size());
                            for (;;) {
                                if (std::equal(needle.begin(), needle.end(), units.begin() + index)) {
                                    found = index;
                                    break;
                                }
                                if (index == 0) break;
                                --index;
                            }
                        }
                        result = avm1_number(found == std::string::npos ? -1 : (double)found);
                    }
                } else if (method == "concat") {
                    std::string joined = text;
                    for (const AVM1Value &arg : args) {
                        std::string part;
                        if (!avm1_to_string(arg, &part)) return -1;
                        joined += part;
                    }
                    if (joined.size() > kMaxAVM1StringBytes) { set_error("Résultat concat AVM1 trop long"); return -1; }
                    result = avm1_string(joined);
                } else if (method == "charAt" || method == "charCodeAt") {
                    double raw_index = args.empty() ? 0 : avm1_to_number(args[0]);
                    size_t index = isfinite(raw_index) && raw_index >= 0
                        ? (size_t)std::min(raw_index, (double)unit_count)
                        : unit_count;
                    if (index < unit_count) result = method == "charAt"
                        ? avm1_string(avm1_utf16_extract(units, index, 1))
                        : avm1_number(units[index]);
                    else if (method == "charAt") result = avm1_string("");
                    else result = avm1_number(NAN);
                } else if (method == "substring" || method == "substr" || method == "slice") {
                    double a = args.empty() ? 0 : avm1_to_number(args[0]);
                    double b = args.size() < 2
                        ? (double)unit_count : avm1_to_number(args[1]);
                    auto clamp_index = [&](double raw, bool relative_negative) -> size_t {
                        if (isnan(raw)) return 0;
                        if (isinf(raw)) return raw > 0 ? unit_count : 0;
                        if (raw < 0 && relative_negative)
                            raw = (double)unit_count + trunc(raw);
                        else raw = trunc(raw);
                        return (size_t)std::max(0.0, std::min((double)unit_count, raw));
                    };
                    size_t start = clamp_index(a, method != "substring");
                    size_t end = unit_count;
                    if (method == "substr") {
                        if (args.size() >= 2 && isfinite(b))
                            end = start + (size_t)std::max(0.0, trunc(b));
                    } else {
                        end = clamp_index(b, method == "slice");
                        if (method == "substring" && end < start) std::swap(start, end);
                    }
                    end = std::min(end, unit_count);
                    result = avm1_string(avm1_utf16_extract(units, start, end - start));
                } else if (method == "toString" || method == "valueOf") {
                    result = avm1_string(text);
                } else if (method == "split") {
                    if (!avm1_create_object(true, &result)) return -1;
                    const uint32_t limit = args.size() > 1
                        ? avm1_to_uint32(args[1]) : UINT32_MAX;
                    const uint32_t bounded_limit = std::min<uint32_t>(
                        limit, kMaxAVM1ArrayLength);
                    uint32_t index = 0;
                    if (bounded_limit == 0) {
                    } else if (args.empty() || args[0].type == AVM1ValueType::Undefined) {
                        if (!avm1_set_member(result, "0", avm1_string(text))) return -1;
                    } else {
                        std::string separator_text;
                        if (!avm1_to_string(args[0], &separator_text)) return -1;
                        const std::vector<uint16_t> separator =
                            avm1_utf16_units(separator_text);
                        if (separator.empty()) {
                            while (index < bounded_limit && index < unit_count) {
                                if (!avm1_set_member(result, std::to_string(index),
                                        avm1_string(avm1_utf16_extract(units, index, 1))))
                                    return -1;
                                ++index;
                            }
                        } else {
                            size_t begin = 0;
                            while (index < bounded_limit) {
                                size_t match = std::string::npos;
                                for (size_t scan = begin;
                                     scan + separator.size() <= unit_count; ++scan) {
                                    if (std::equal(separator.begin(), separator.end(),
                                                   units.begin() + scan)) {
                                        match = scan;
                                        break;
                                    }
                                }
                                const size_t end = match == std::string::npos
                                    ? unit_count : match;
                                if (!avm1_set_member(result, std::to_string(index++),
                                        avm1_string(avm1_utf16_extract(
                                            units, begin, end - begin)))) return -1;
                                if (match == std::string::npos) break;
                                begin = match + separator.size();
                            }
                        }
                    }
                }
            } else if (object.type == AVM1ValueType::MovieClip &&
                       object.object_id < g_state.avm1_movieclips.size()) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[object.object_id];
                const bool root_clip = object.object_id == 0;
                if (method == "startDrag") {
                    if (!clip.x_override || !clip.y_override) {
                        for (const F3DFrame::ActiveClip &active :
                             g_state.frames[g_state.current_frame].active_clips) {
                            if (active.context_id == object.object_id) {
                                if (!clip.x_override) clip.x = active.local_x;
                                if (!clip.y_override) clip.y = active.local_y;
                                break;
                            }
                        }
                    }
                    const bool lock_center = !args.empty() && avm1_to_boolean(args[0]);
                    g_state.drag_clip_id = (int32_t)object.object_id;
                    double pointer_x = (double)g_state.input.pointer_x;
                    double pointer_y = (double)g_state.input.pointer_y;
                    double center_x = clip.x;
                    double center_y = clip.y;
                    double bounds_left, bounds_top, bounds_right, bounds_bottom;
                    if (lock_center && avm1_movieclip_bounds(object.object_id,
                            &bounds_left, &bounds_top, &bounds_right, &bounds_bottom)) {
                        center_x = (bounds_left + bounds_right) * 0.5;
                        center_y = (bounds_top + bounds_bottom) * 0.5;
                    }
                    if (g_state.has_v14_tree && clip.parent_id < g_state.avm1_movieclips.size()) {
                        const F3DMatrix2D inv = v14_invert_matrix(v14_clip_world_matrix(clip.parent_id));
                        pointer_x = inv.a * pointer_x + inv.c * pointer_y + inv.tx;
                        pointer_y = inv.b * (double)g_state.input.pointer_x +
                                    inv.d * (double)g_state.input.pointer_y + inv.ty;
                        if (lock_center) {
                            const double world_cx = center_x, world_cy = center_y;
                            center_x = inv.a * world_cx + inv.c * world_cy + inv.tx;
                            center_y = inv.b * world_cx + inv.d * world_cy + inv.ty;
                        }
                    }
                    g_state.drag_offset_x = lock_center
                        ? clip.x - center_x : clip.x - pointer_x;
                    g_state.drag_offset_y = lock_center
                        ? clip.y - center_y : clip.y - pointer_y;
                    g_state.drag_has_bounds = args.size() >= 5;
                    if (g_state.drag_has_bounds) {
                        g_state.drag_min_x = avm1_to_number(args[1]);
                        g_state.drag_min_y = avm1_to_number(args[2]);
                        g_state.drag_max_x = avm1_to_number(args[3]);
                        g_state.drag_max_y = avm1_to_number(args[4]);
                    }
                } else if (method == "stopDrag") {
                    g_state.drag_clip_id = -1;
                } else if (method == "getBytesLoaded" || method == "getBytesTotal") {
                    result = avm1_number(100);  // le film est déjà entièrement en mémoire
                } else if (method == "getSWFVersion") {
                    result = avm1_number(g_state.swf_version);
                } else if (method == "getInstanceAtDepth") {
                    const double raw_depth = args.empty() ? NAN : avm1_to_number(args[0]);
                    for (size_t id = 1; id < g_state.avm1_movieclips.size(); ++id) {
                        const AVM1MovieClip &child = g_state.avm1_movieclips[id];
                        if (!child.removed && child.parent_id == object.object_id &&
                            child.depth == (int32_t)raw_depth && isfinite(raw_depth)) {
                            result.type = AVM1ValueType::MovieClip;
                            result.object_id = (uint32_t)id;
                            break;
                        }
                    }
                } else if (method == "getNextHighestDepth") {
                    int32_t highest = -1;
                    for (const AVM1MovieClip &child : g_state.avm1_movieclips) {
                        if (!child.removed && child.parent_id == object.object_id)
                            highest = std::max(highest, child.depth);
                    }
                    result = avm1_number(highest + 1);
                } else if (method == "getDepth") {
                    result = avm1_number(clip.depth);
                } else if (method == "createEmptyMovieClip") {
                    std::string instance_name;
                    const double raw_depth = args.size() > 1 ? avm1_to_number(args[1]) : NAN;
                    if (args.size() > 1 && avm1_to_string(args[0], &instance_name) &&
                        !instance_name.empty() && instance_name.size() <= kMaxAVM1StringBytes &&
                        isfinite(raw_depth) && raw_depth == floor(raw_depth) &&
                        raw_depth >= -16384 && raw_depth <= 2147483647.0 &&
                        g_state.avm1_movieclips.size() < 65535 &&
                        v14_active_dynamic_count() < kMaxDynamicClipInstances) {
                        const int32_t depth = (int32_t)raw_depth;
                        for (uint32_t sibling_id :
                             avm1_dynamic_child_ids(object.object_id)) {
                            if (sibling_id < g_state.avm1_movieclips.size() &&
                                !g_state.avm1_movieclips[sibling_id].removed &&
                                g_state.avm1_movieclips[sibling_id].depth == depth) {
                                v14_remove_clip_recursive(sibling_id);
                            }
                        }
                        AVM1MovieClip created;
                        created.parent_id = object.object_id;
                        created.name = instance_name;
                        created.depth = depth;
                        created.depth_override = true;
                        created.visible = true;
                        created.dynamic = true;
                        created.is_v14_node = g_state.has_v14_tree;
                        g_state.avm1_movieclips.push_back(std::move(created));
                        avm1_index_dynamic_clip(
                            (uint32_t)g_state.avm1_movieclips.size() - 1);
                        result.type = AVM1ValueType::MovieClip;
                        result.object_id = (uint32_t)g_state.avm1_movieclips.size() - 1;
                    }
                } else if (method == "getBounds" || method == "getRect") {
                    double left, top, right, bottom;
                    if (avm1_movieclip_bounds(object.object_id, &left, &top, &right, &bottom)) {
                        if (!args.empty() && args[0].type == AVM1ValueType::MovieClip &&
                            args[0].object_id != 0 &&
                            args[0].object_id < g_state.avm1_movieclips.size() &&
                            g_state.has_v14_tree) {
                            const F3DMatrix2D inv = v14_invert_matrix(
                                v14_clip_world_matrix(args[0].object_id));
                            const double xs[4] = {left, right, left, right};
                            const double ys[4] = {top, top, bottom, bottom};
                            double nl = std::numeric_limits<double>::infinity();
                            double nt = std::numeric_limits<double>::infinity();
                            double nr = -std::numeric_limits<double>::infinity();
                            double nb = -std::numeric_limits<double>::infinity();
                            for (int corner = 0; corner < 4; ++corner) {
                                const double tx = inv.a * xs[corner] + inv.c * ys[corner] + inv.tx;
                                const double ty = inv.b * xs[corner] + inv.d * ys[corner] + inv.ty;
                                nl = std::min(nl, tx); nt = std::min(nt, ty);
                                nr = std::max(nr, tx); nb = std::max(nb, ty);
                            }
                            left = nl; top = nt; right = nr; bottom = nb;
                        }
                        if (avm1_create_object(false, &result)) {
                            if (!avm1_set_member(result, "xMin", avm1_number(left)) ||
                                !avm1_set_member(result, "xMax", avm1_number(right)) ||
                                !avm1_set_member(result, "yMin", avm1_number(top)) ||
                                !avm1_set_member(result, "yMax", avm1_number(bottom))) return -1;
                        }
                    }
                } else if (method == "setMask") {
                    if (clip.runtime_mask_clip_id > 0 &&
                        clip.runtime_mask_clip_id < g_state.avm1_movieclips.size()) {
                        g_state.avm1_movieclips[clip.runtime_mask_clip_id].is_runtime_mask = false;
                    }
                    clip.runtime_mask_clip_id = 0;
                    if (!args.empty() && args[0].type == AVM1ValueType::MovieClip &&
                        args[0].object_id > 0 &&
                        args[0].object_id < g_state.avm1_movieclips.size() &&
                        args[0].object_id != object.object_id) {
                        clip.runtime_mask_clip_id = args[0].object_id;
                        g_state.avm1_movieclips[args[0].object_id].is_runtime_mask = true;
                    }
                } else if (method == "localToGlobal" || method == "globalToLocal") {
                    if (!args.empty() && args[0].type == AVM1ValueType::Object &&
                        args[0].object_id < g_state.avm1_objects.size()) {
                        AVM1Value point = args[0], xv, yv;
                        if (!avm1_get_member(point, "x", &xv) ||
                            !avm1_get_member(point, "y", &yv)) return -1;
                        double x = avm1_to_number(xv), y = avm1_to_number(yv);
                        if (g_state.has_v14_tree) {
                            const F3DMatrix2D wm = v14_clip_world_matrix(object.object_id);
                            if (method == "localToGlobal") {
                                const double nx = wm.a * x + wm.c * y + wm.tx;
                                const double ny = wm.b * x + wm.d * y + wm.ty;
                                x = nx; y = ny;
                            } else {
                                const F3DMatrix2D inv = v14_invert_matrix(wm);
                                const double nx = inv.a * x + inv.c * y + inv.tx;
                                const double ny = inv.b * x + inv.d * y + inv.ty;
                                x = nx; y = ny;
                            }
                        } else {
                            std::vector<uint32_t> chain;
                            uint32_t current = object.object_id;
                            for (size_t guard = 0; current < g_state.avm1_movieclips.size() &&
                                 guard < g_state.avm1_movieclips.size(); ++guard) {
                                chain.push_back(current);
                                if (!current) break;
                                current = g_state.avm1_movieclips[current].parent_id;
                            }
                            auto apply = [&](uint32_t id, bool inverse) {
                                if (id >= g_state.avm1_movieclips.size()) return;
                                const AVM1MovieClip &part = g_state.avm1_movieclips[id];
                                const double sx = part.xscale / 100.0;
                                const double sy = part.yscale / 100.0;
                                const double rad = part.rotation * 3.14159265358979323846 / 180.0;
                                const double cs = cos(rad), sn = sin(rad);
                                if (inverse) {
                                    const double dx = x - part.x;
                                    const double dy = y - part.y;
                                    const double rx = dx * cs + dy * sn;
                                    const double ry = -dx * sn + dy * cs;
                                    x = sx != 0.0 ? rx / sx : 0.0;
                                    y = sy != 0.0 ? ry / sy : 0.0;
                                } else {
                                    const double sx_x = x * sx;
                                    const double sy_y = y * sy;
                                    x = part.x + sx_x * cs - sy_y * sn;
                                    y = part.y + sx_x * sn + sy_y * cs;
                                }
                            };
                            if (method == "localToGlobal") {
                                for (uint32_t id : chain) apply(id, false);
                            } else {
                                for (auto id = chain.rbegin(); id != chain.rend(); ++id) apply(*id, true);
                            }
                        }
                        if (!avm1_set_member(point, "x", avm1_number(x)) ||
                            !avm1_set_member(point, "y", avm1_number(y))) return -1;
                        result = point;
                    }
                } else if (method == "watch" && args.size() >= 2) {
                    std::string property;
                    if (avm1_to_string(args[0], &property) &&
                        args[1].type == AVM1ValueType::Function && !property.empty()) {
                        AVM1Watch watch;
                        watch.handler = args[1];
                        watch.user_data = args.size() > 2 ? args[2] : avm1_undefined();
                        clip.watchers[property] = watch;
                        result = avm1_boolean(true);
                    } else {
                        result = avm1_boolean(false);
                    }
                } else if (method == "unwatch" && !args.empty()) {
                    std::string property;
                    result = avm1_boolean(avm1_to_string(args[0], &property) &&
                        clip.watchers.erase(property) != 0);
                } else if (clip.is_broadcaster && method == "addListener") {
                    result = avm1_boolean(!args.empty() &&
                        avm1_add_listener(&clip.broadcaster_listeners, args[0]));
                } else if (clip.is_broadcaster && method == "removeListener") {
                    result = avm1_boolean(!args.empty() &&
                        avm1_remove_listener(&clip.broadcaster_listeners, args[0]));
                } else if (clip.is_broadcaster && method == "broadcastMessage" &&
                           !args.empty()) {
                    std::string event_name;
                    if (!avm1_to_string(args[0], &event_name)) return -1;
                    std::vector<AVM1Value> event_args(args.begin() + 1, args.end());
                    if (!avm1_broadcast(clip.broadcaster_listeners,
                                        event_name.c_str(), event_args)) return -1;
                } else if (method == "addProperty" && args.size() >= 2) {
                    std::string prop_name;
                    if (avm1_to_string(args[0], &prop_name) && !prop_name.empty() &&
                        args[1].type == AVM1ValueType::Function) {
                        AVM1Accessor acc;
                        acc.getter = args[1];
                        acc.setter = args.size() > 2 ? args[2] : avm1_null();
                        clip.accessors[prop_name] = acc;
                        result = avm1_boolean(true);
                    } else {
                        result = avm1_boolean(false);
                    }
                } else if (method == "createTextField" && args.size() >= 6) {
                    std::string tf_name;
                    const double raw_depth = avm1_to_number(args[1]);
                    if (avm1_to_string(args[0], &tf_name) && !tf_name.empty() &&
                        tf_name.size() <= kMaxAVM1StringBytes &&
                        isfinite(raw_depth) && raw_depth == floor(raw_depth) &&
                        raw_depth >= -16384 && raw_depth <= 2147483647.0 &&
                        g_state.avm1_movieclips.size() < 65535 &&
                        v14_active_dynamic_count() < kMaxDynamicClipInstances) {
                        const int32_t depth = (int32_t)raw_depth;
                        for (uint32_t sibling_id :
                             avm1_dynamic_child_ids(object.object_id)) {
                            if (sibling_id < g_state.avm1_movieclips.size() &&
                                !g_state.avm1_movieclips[sibling_id].removed &&
                                g_state.avm1_movieclips[sibling_id].depth == depth) {
                                v14_remove_clip_recursive(sibling_id);
                            }
                        }
                        AVM1MovieClip tf;
                        tf.parent_id = object.object_id;
                        tf.name = tf_name;
                        tf.depth = depth;
                        tf.depth_override = true;
                        tf.visible = true;
                        tf.dynamic = true;
                        tf.kind = 4;
                        tf.is_v14_node = g_state.has_v14_tree;
                        tf.x = avm1_to_number(args[2]);
                        tf.y = avm1_to_number(args[3]);
                        tf.x_override = true;
                        tf.y_override = true;
                        tf.text_props.is_dynamic = true;
                        tf.text_props.width = std::max(0.0, avm1_to_number(args[4]));
                        tf.text_props.height = std::max(0.0, avm1_to_number(args[5]));
                        g_state.avm1_movieclips.push_back(std::move(tf));
                        avm1_index_dynamic_clip(
                            (uint32_t)g_state.avm1_movieclips.size() - 1);
                        result.type = AVM1ValueType::MovieClip;
                        result.object_id = (uint32_t)g_state.avm1_movieclips.size() - 1;
                    }
                } else if (method == "removeTextField") {
                    if (clip.kind == 4 && clip.dynamic && object.object_id > 0) {
                        v14_remove_clip_recursive(object.object_id);
                    }
                } else if ((method == "setTextFormat" || method == "setNewTextFormat") && !args.empty()) {
                    const AVM1Value &tf_arg = args.back();
                    if (tf_arg.type == AVM1ValueType::Object) {
                        if (method == "setNewTextFormat") clip.text_props.new_text_format = tf_arg;
                        AVM1Value v;
                        if (avm1_get_member(tf_arg, "color", &v) && v.type == AVM1ValueType::Number) {
                            clip.text_props.color = (((uint32_t)(int64_t)v.number & 0xFFFFFFu) << 8) | 0xFFu;
                        }
                        if (avm1_get_member(tf_arg, "size", &v) && v.type == AVM1ValueType::Number && v.number > 0) {
                            clip.text_props.font_height = (float)v.number;
                            clip.text_props.font_height_is_set = true;
                        }
                        if (avm1_get_member(tf_arg, "font", &v) && v.type == AVM1ValueType::String) {
                            clip.text_props.font = v.string;
                            clip.text_props.font_is_set = true;
                        }
                        if (avm1_get_member(tf_arg, "leading", &v) && v.type == AVM1ValueType::Number) {
                            clip.text_props.leading = (float)v.number;
                            clip.text_props.leading_is_set = true;
                        }
                        if (avm1_get_member(tf_arg, "bold", &v) && v.type == AVM1ValueType::Boolean) {
                            clip.text_props.bold = v.boolean;
                        }
                        if (avm1_get_member(tf_arg, "italic", &v) && v.type == AVM1ValueType::Boolean) {
                            clip.text_props.italic = v.boolean;
                        }
                        if (avm1_get_member(tf_arg, "underline", &v) && v.type == AVM1ValueType::Boolean) {
                            clip.text_props.underline = v.boolean;
                        }
                        if (avm1_get_member(tf_arg, "align", &v) && v.type == AVM1ValueType::String) {
                            if (v.string == "right") clip.text_props.align = 1;
                            else if (v.string == "center") clip.text_props.align = 2;
                            else clip.text_props.align = 0;
                        }
                    }
                } else if (method == "getTextFormat" || method == "getNewTextFormat") {
                    if (!avm1_make_native_object("TextFormat", &result)) return -1;
                    const AVM1TextProps format_props = avm1_textfield_metrics(clip);
                    avm1_set_member(result, "font", avm1_string(format_props.font));
                    avm1_set_member(result, "size", avm1_number(format_props.font_height));
                    avm1_set_member(result, "color", avm1_number((double)(clip.text_props.color >> 8)));
                    avm1_set_member(result, "bold", avm1_boolean(clip.text_props.bold));
                    avm1_set_member(result, "italic", avm1_boolean(clip.text_props.italic));
                    avm1_set_member(result, "underline", avm1_boolean(clip.text_props.underline));
                    avm1_set_member(result, "leading", avm1_number(format_props.leading));
                    const char *al = clip.text_props.align == 1 ? "right"
                        : (clip.text_props.align == 2 ? "center" : "left");
                    avm1_set_member(result, "align", avm1_string(al));
                } else if (method == "replaceSel" && !args.empty()) {
                    std::string ins;
                    if (!avm1_to_string(args[0], &ins)) return -1;
                    clip.text_override = v14_evaluate_edittext(clip) + ins;
                    clip.has_text_override = true;
                } else if (method == "replaceText" && args.size() >= 3) {
                    std::string cur = v14_evaluate_edittext(clip);
                    std::string ins;
                    if (!avm1_to_string(args[2], &ins)) return -1;
                    size_t b = (size_t)std::max<int32_t>(0, (int32_t)avm1_to_number(args[0]));
                    size_t e = (size_t)std::max<int32_t>(0, (int32_t)avm1_to_number(args[1]));
                    b = std::min(b, cur.size());
                    e = std::max(b, std::min(e, cur.size()));
                    clip.text_override = cur.substr(0, b) + ins + cur.substr(e);
                    clip.has_text_override = true;
                } else if (method == "getTextSnapshot") {
                    std::string collected;
                    for (const AVM1MovieClip &child : g_state.avm1_movieclips) {
                        if (!child.removed && child.parent_id == object.object_id && child.kind == 4) {
                            collected += v14_evaluate_edittext(child);
                        }
                    }
                    if (!avm1_make_native_object("TextSnapshot", &result)) return -1;
                    g_state.avm1_objects[result.object_id].native_name = std::move(collected);
                    g_state.avm1_objects[result.object_id].native_int =
                        (int32_t)g_state.avm1_objects[result.object_id].native_name.size();
                } else if (method == "clear") {
                    clip.draw_state = AVM1DrawState{};
                } else if (method == "lineStyle") {
                    clip.draw_state.line_grad = AVM1DrawGradient{};
                    if (args.empty() || args[0].type == AVM1ValueType::Undefined) {
                        clip.draw_state.has_line = false;
                    } else {
                        double th = avm1_to_number(args[0]);
                        uint32_t rgb = args.size() > 1 ? ((uint32_t)(int64_t)avm1_to_number(args[1]) & 0xFFFFFFu) : 0u;
                        double al = args.size() > 2 ? std::max(0.0, std::min(100.0, avm1_to_number(args[2]))) : 100.0;
                        clip.draw_state.has_line = isfinite(th) && th >= 0.0;
                        clip.draw_state.line_thickness = (float)std::max(1.0, th);
                        clip.draw_state.line_color = (rgb << 8) | (uint32_t)llround(al * 2.55);
                    }
                } else if (method == "lineGradientStyle" || method == "beginGradientFill") {
                    const bool is_line = (method == "lineGradientStyle");
                    if (!is_line) {
                        avm1_draw_flush_fill(&clip.draw_state);
                    }
                    AVM1DrawGradient grad;
                    std::string gtype;
                    if (!args.empty() && avm1_to_string(args[0], &gtype)) {
                        grad.radial = (gtype == "radial");
                    }
                    size_t stop_count = 0;
                    if (args.size() > 1 && args[1].type == AVM1ValueType::Object) {
                        AVM1Value len_v;
                        if (avm1_get_member(args[1], "length", &len_v)) {
                            stop_count = (size_t)std::max(0.0, std::min(15.0, avm1_to_number(len_v)));
                        }
                    }
                    for (size_t i = 0; i < stop_count; ++i) {
                        char idx_buf[8];
                        snprintf(idx_buf, sizeof(idx_buf), "%zu", i);
                        uint32_t rgb = 0u;
                        double al = 100.0;
                        uint8_t ratio = stop_count > 1 ? (uint8_t)llround(255.0 * i / (stop_count - 1)) : 0;
                        AVM1Value cv, av, rv;
                        if (avm1_get_member(args[1], idx_buf, &cv)) {
                            rgb = (uint32_t)(int64_t)avm1_to_number(cv) & 0xFFFFFFu;
                        }
                        if (args.size() > 2 && args[2].type == AVM1ValueType::Object &&
                            avm1_get_member(args[2], idx_buf, &av)) {
                            al = std::max(0.0, std::min(100.0, avm1_to_number(av)));
                        }
                        if (args.size() > 3 && args[3].type == AVM1ValueType::Object &&
                            avm1_get_member(args[3], idx_buf, &rv)) {
                            ratio = (uint8_t)std::max(0.0, std::min(255.0, avm1_to_number(rv)));
                        }
                        grad.colors.push_back((rgb << 8) | (uint32_t)llround(al * 2.55));
                        grad.ratios.push_back(ratio);
                    }
                    if (args.size() > 4 && args[4].type == AVM1ValueType::Object) {
                        AVM1Value mtype;
                        std::string mtype_s;
                        if (avm1_get_member(args[4], "matrixType", &mtype) &&
                            avm1_to_string(mtype, &mtype_s) && mtype_s == "box") {
                            AVM1Value vx, vy, vw, vh, vr;
                            double x = avm1_get_member(args[4], "x", &vx) ? avm1_to_number(vx) : 0.0;
                            double y = avm1_get_member(args[4], "y", &vy) ? avm1_to_number(vy) : 0.0;
                            double w = avm1_get_member(args[4], "w", &vw) ? avm1_to_number(vw) : 100.0;
                            double h = avm1_get_member(args[4], "h", &vh) ? avm1_to_number(vh) : 100.0;
                            double r = avm1_get_member(args[4], "r", &vr) ? avm1_to_number(vr) : 0.0;
                            double cs = cos(r), sn = sin(r);
                            grad.matrix.a = (float)(cs * (w / 1638.4));
                            grad.matrix.b = (float)(sn * (w / 1638.4));
                            grad.matrix.c = (float)(-sn * (h / 1638.4));
                            grad.matrix.d = (float)(cs * (h / 1638.4));
                            grad.matrix.tx = (float)(x + w * 0.5);
                            grad.matrix.ty = (float)(y + h * 0.5);
                            grad.has_matrix = true;
                        } else {
                            AVM1Value va, vb, vc, vd, vtx, vty;
                            if (avm1_get_member(args[4], "a", &va)) grad.matrix.a = (float)avm1_to_number(va);
                            if (avm1_get_member(args[4], "b", &vb)) grad.matrix.b = (float)avm1_to_number(vb);
                            if (avm1_get_member(args[4], "c", &vc)) grad.matrix.c = (float)avm1_to_number(vc);
                            if (avm1_get_member(args[4], "d", &vd)) grad.matrix.d = (float)avm1_to_number(vd);
                            if (avm1_get_member(args[4], "tx", &vtx)) grad.matrix.tx = (float)avm1_to_number(vtx);
                            if (avm1_get_member(args[4], "ty", &vty)) grad.matrix.ty = (float)avm1_to_number(vty);
                            grad.has_matrix = true;
                        }
                    }
                    if (args.size() > 7) {
                        grad.focal = std::max(-1.0, std::min(1.0, avm1_to_number(args[7])));
                    }
                    grad.active = grad.colors.size() >= 2;
                    uint32_t fallback_col = grad.colors.empty() ? 0x000000FFu : grad.colors[0];
                    if (is_line) {
                        clip.draw_state.has_line = true;
                        clip.draw_state.line_color = fallback_col;
                        clip.draw_state.line_grad = std::move(grad);
                    } else {
                        clip.draw_state.has_fill = true;
                        clip.draw_state.fill_is_bitmap = false;
                        clip.draw_state.fill_bitmap_id = -1;
                        clip.draw_state.fill_color = fallback_col;
                        clip.draw_state.fill_grad = std::move(grad);
                        clip.draw_state.fill_points.clear();
                        clip.draw_state.fill_points.push_back({clip.draw_state.pen_x, clip.draw_state.pen_y});
                    }
                } else if (method == "beginBitmapFill") {
                    avm1_draw_flush_fill(&clip.draw_state);
                    uint32_t rgba = 0x808080FFu;
                    int32_t bid = -1;
                    if (!args.empty() && args[0].type == AVM1ValueType::Object &&
                        args[0].object_id < g_state.avm1_objects.size()) {
                        bid = g_state.avm1_objects[args[0].object_id].native_int;
                        if (bid >= 0 && (size_t)bid < g_state.bitmap_datas.size() &&
                            !g_state.bitmap_datas[(size_t)bid].pixels.empty()) {
                            const uint32_t px = g_state.bitmap_datas[(size_t)bid].pixels[0];
                            rgba = ((px & 0xFFFFFFu) << 8) | ((px >> 24) & 0xFFu);
                        } else {
                            bid = -1;
                        }
                    }
                    F3DMatrix2D bmat = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
                    if (args.size() > 1 && args[1].type == AVM1ValueType::Object) {
                        AVM1Value va, vb, vc, vd, vtx, vty;
                        if (avm1_get_member(args[1], "a", &va)) bmat.a = (float)avm1_to_number(va);
                        if (avm1_get_member(args[1], "b", &vb)) bmat.b = (float)avm1_to_number(vb);
                        if (avm1_get_member(args[1], "c", &vc)) bmat.c = (float)avm1_to_number(vc);
                        if (avm1_get_member(args[1], "d", &vd)) bmat.d = (float)avm1_to_number(vd);
                        if (avm1_get_member(args[1], "tx", &vtx)) bmat.tx = (float)avm1_to_number(vtx);
                        if (avm1_get_member(args[1], "ty", &vty)) bmat.ty = (float)avm1_to_number(vty);
                    }
                    bool repeat = args.size() > 2 ? avm1_to_boolean(args[2]) : true;
                    clip.draw_state.has_fill = true;
                    clip.draw_state.fill_grad = AVM1DrawGradient{};
                    clip.draw_state.fill_is_bitmap = (bid >= 0);
                    clip.draw_state.fill_bitmap_id = bid;
                    clip.draw_state.fill_bitmap_repeat = repeat;
                    clip.draw_state.fill_bitmap_matrix = bmat;
                    clip.draw_state.fill_color = rgba;
                    clip.draw_state.fill_points.clear();
                    clip.draw_state.fill_points.push_back({clip.draw_state.pen_x, clip.draw_state.pen_y});
                } else if (method == "beginFill") {
                    avm1_draw_flush_fill(&clip.draw_state);
                    uint32_t rgb = !args.empty() ? ((uint32_t)(int64_t)avm1_to_number(args[0]) & 0xFFFFFFu) : 0u;
                    double al = args.size() > 1 ? std::max(0.0, std::min(100.0, avm1_to_number(args[1]))) : 100.0;
                    clip.draw_state.has_fill = true;
                    clip.draw_state.fill_grad = AVM1DrawGradient{};
                    clip.draw_state.fill_is_bitmap = false;
                    clip.draw_state.fill_bitmap_id = -1;
                    clip.draw_state.fill_color = (rgb << 8) | (uint32_t)llround(al * 2.55);
                    clip.draw_state.fill_points.clear();
                    clip.draw_state.fill_points.push_back({clip.draw_state.pen_x, clip.draw_state.pen_y});
                } else if (method == "moveTo" && args.size() >= 2) {
                    if (clip.draw_state.has_fill && clip.draw_state.fill_points.size() >= 3) {
                        avm1_draw_flush_fill(&clip.draw_state);
                        clip.draw_state.has_fill = true;
                    } else {
                        clip.draw_state.fill_points.clear();
                    }
                    clip.draw_state.pen_x = avm1_to_number(args[0]);
                    clip.draw_state.pen_y = avm1_to_number(args[1]);
                    if (clip.draw_state.has_fill) {
                        clip.draw_state.fill_points.push_back({clip.draw_state.pen_x, clip.draw_state.pen_y});
                    }
                } else if (method == "lineTo" && args.size() >= 2) {
                    double nx = avm1_to_number(args[0]);
                    double ny = avm1_to_number(args[1]);
                    avm1_draw_line_seg(&clip.draw_state, clip.draw_state.pen_x, clip.draw_state.pen_y, nx, ny);
                    clip.draw_state.pen_x = nx;
                    clip.draw_state.pen_y = ny;
                    if (clip.draw_state.has_fill) {
                        clip.draw_state.fill_points.push_back({nx, ny});
                    }
                } else if (method == "curveTo" && args.size() >= 4) {
                    double cx = avm1_to_number(args[0]), cy = avm1_to_number(args[1]);
                    double ax = avm1_to_number(args[2]), ay = avm1_to_number(args[3]);
                    double sx = clip.draw_state.pen_x, sy = clip.draw_state.pen_y;
                    const int kSteps = 8;
                    for (int s = 1; s <= kSteps; ++s) {
                        double t = (double)s / kSteps;
                        double u = 1.0 - t;
                        double px = u * u * sx + 2.0 * u * t * cx + t * t * ax;
                        double py = u * u * sy + 2.0 * u * t * cy + t * t * ay;
                        avm1_draw_line_seg(&clip.draw_state, clip.draw_state.pen_x, clip.draw_state.pen_y, px, py);
                        clip.draw_state.pen_x = px;
                        clip.draw_state.pen_y = py;
                        if (clip.draw_state.has_fill) clip.draw_state.fill_points.push_back({px, py});
                    }
                } else if (method == "endFill") {
                    avm1_draw_flush_fill(&clip.draw_state);
                    clip.draw_state.has_fill = false;
                } else if (method == "attachBitmap" && !args.empty()) {
                    clip.attached_bitmap = args[0];
                } else if (method == "loadMovie" && !args.empty()) {
                    std::string url;
                    if (!avm1_to_string(args[0], &url)) return -1;
                    avm1_load_movie_into(url, object);
                } else if (method == "unloadMovie") {
                    avm1_unload_movie(object);
                } else if (method == "getURL") {
                    // Offline runtime: consume arguments safely without launching a browser.
                    result = avm1_undefined();
                } else if (method == "removeMovieClip") {
                    if (clip.dynamic && object.object_id > 0) {
                        v14_remove_clip_recursive(object.object_id);
                    }
                } else if (method == "duplicateMovieClip") {
                    std::string duplicate_name;
                    const double raw_depth = args.size() > 1
                        ? avm1_to_number(args[1]) : NAN;
                    if (!root_clip && args.size() > 1 &&
                        avm1_to_string(args[0], &duplicate_name) &&
                        !duplicate_name.empty() && duplicate_name.size() <= kMaxAVM1StringBytes &&
                        isfinite(raw_depth) && raw_depth == floor(raw_depth) &&
                        raw_depth >= -16384 && raw_depth <= 2147483647.0 &&
                        g_state.avm1_movieclips.size() < 65535 &&
                        v14_active_dynamic_count() < kMaxDynamicClipInstances) {
                        const uint32_t source_id = clip.dynamic
                            ? clip.source_context_id : object.object_id;
                        if (source_id < g_state.clip_contexts.size()) {
                            const int32_t depth = (int32_t)raw_depth;
                            for (uint32_t sibling_id :
                                 avm1_dynamic_child_ids(clip.parent_id)) {
                                if (sibling_id >= g_state.avm1_movieclips.size()) continue;
                                AVM1MovieClip &sibling =
                                    g_state.avm1_movieclips[sibling_id];
                                if (!sibling.removed && sibling.depth == depth) {
                                    avm1_unindex_dynamic_clip(sibling_id);
                                    sibling.removed = true;
                                    sibling.visible = false;
                                }
                            }
                            AVM1MovieClip duplicate = clip;
                            duplicate.name = duplicate_name;
                            duplicate.depth = depth;
                            duplicate.depth_override = true;
                            duplicate.removed = false;
                            duplicate.visible = true;
                            duplicate.dynamic = true;
                            duplicate.source_context_id = (uint16_t)source_id;
                            duplicate.dynamic_events = source_id < g_state.clip_contexts.size()
                                ? g_state.clip_contexts[source_id].event_scripts
                                : clip.dynamic_events;
                            duplicate.was_active = false;
                            duplicate.load_event_fired = false;
                            duplicate.initialize_event_fired = false;
                            duplicate.frame_action_pending = true;
                            g_state.avm1_movieclips.push_back(std::move(duplicate));
                            avm1_index_dynamic_clip(
                                (uint32_t)g_state.avm1_movieclips.size() - 1);
                            result.type = AVM1ValueType::MovieClip;
                            result.object_id = (uint32_t)g_state.avm1_movieclips.size() - 1;
                            if (args.size() > 2 && args[2].type == AVM1ValueType::Object &&
                                args[2].object_id < g_state.avm1_objects.size()) {
                                const auto initial_properties =
                                    g_state.avm1_objects[args[2].object_id].properties;
                                for (const auto &property : initial_properties) {
                                    if (!avm1_set_member(result, property.first, property.second))
                                        return -1;
                                }
                            }
                        }
                    }
                } else if (method == "attachMovie") {
                    std::string linkage_name, instance_name;
                    double raw_depth = args.size() > 2 ? avm1_to_number(args[2]) : NAN;
                    if (args.size() > 2 && avm1_to_string(args[0], &linkage_name) &&
                        avm1_to_string(args[1], &instance_name) && !instance_name.empty() &&
                        isfinite(raw_depth) && raw_depth == floor(raw_depth) &&
                        raw_depth >= -16384 && raw_depth <= 2147483647.0 &&
                        g_state.avm1_movieclips.size() < 65535 &&
                        v14_active_dynamic_count() < kMaxDynamicClipInstances) {
                        uint16_t character_id = 0;
                        for (const F3DLinkage &linkage : g_state.symbol_linkages) {
                            if (linkage.name == linkage_name) {
                                character_id = linkage.character_id;
                                break;
                            }
                        }
                        const F3DSpriteDef *v14_sym = g_state.has_v14_tree
                            ? v14_find_sprite(character_id) : NULL;
                        const F3DSymbol *symbol = find_symbol(character_id);
                        if ((v14_sym && !v14_sym->frames.empty()) ||
                            (symbol && !symbol->frames.empty())) {
                            const int32_t depth = (int32_t)raw_depth;
                            for (uint32_t sibling_id :
                                 avm1_dynamic_child_ids(object.object_id)) {
                                if (sibling_id < g_state.avm1_movieclips.size() &&
                                    !g_state.avm1_movieclips[sibling_id].removed &&
                                    g_state.avm1_movieclips[sibling_id].depth == depth) {
                                    v14_remove_clip_recursive(sibling_id);
                                }
                            }
                            AVM1MovieClip attached;
                            attached.parent_id = object.object_id;
                            attached.character_id = character_id;
                            attached.name = instance_name;
                            attached.depth = depth;
                            attached.total_frames = v14_sym
                                ? (uint32_t)v14_sym->frames.size()
                                : (uint32_t)symbol->frames.size();
                            if (v14_sym) attached.labels = v14_sym->labels;
                            attached.depth_override = true;
                            attached.removed = false;
                            attached.visible = true;
                            attached.dynamic = true;
                            attached.is_v14_node = v14_sym != NULL;
                            attached.standalone_symbol = v14_sym == NULL;
                            attached.frame_action_pending = true;
                            g_state.avm1_movieclips.push_back(std::move(attached));
                            avm1_index_dynamic_clip(
                                (uint32_t)g_state.avm1_movieclips.size() - 1);
                            result.type = AVM1ValueType::MovieClip;
                            result.object_id = (uint32_t)g_state.avm1_movieclips.size() - 1;
                            if (v14_sym) {
                                v14_sync_clip_frame(result.object_id, 0, true);
                            }
                            auto reg_it = g_state.registered_classes.find(linkage_name);
                            if (reg_it != g_state.registered_classes.end() &&
                                reg_it->second.type == AVM1ValueType::Function &&
                                reg_it->second.object_id < g_state.avm1_functions.size()) {
                                const uint32_t proto_id =
                                    g_state.avm1_functions[reg_it->second.object_id].prototype_id;
                                if (proto_id < g_state.avm1_objects.size()) {
                                    g_state.avm1_movieclips[result.object_id].prototype_id = proto_id;
                                }
                                AVM1Value ignored;
                                if (!avm1_call_value(reg_it->second, result, {}, &ignored)) {
                                    return -1;
                                }
                            }
                            g_state.frame_actions_pending = true;
                            if (args.size() > 3 && args[3].type == AVM1ValueType::Object &&
                                args[3].object_id < g_state.avm1_objects.size()) {
                                const auto initial_properties =
                                    g_state.avm1_objects[args[3].object_id].properties;
                                for (const auto &property : initial_properties) {
                                    if (!avm1_set_member(result, property.first, property.second))
                                        return -1;
                                }
                            }
                        }
                    }
                } else if (method == "swapDepths") {
                    if (!args.empty()) {
                        AVM1Value sibling = args[0];
                        if (sibling.type != AVM1ValueType::MovieClip) {
                            std::string path;
                            if (avm1_to_string(sibling, &path))
                                sibling = avm1_resolve_movieclip(path);
                        }
                        if (sibling.type == AVM1ValueType::MovieClip &&
                            sibling.object_id < g_state.avm1_movieclips.size() &&
                            sibling.object_id != object.object_id) {
                            AVM1MovieClip &other = g_state.avm1_movieclips[sibling.object_id];
                            if (other.parent_id == clip.parent_id) {
                                std::swap(clip.depth, other.depth);
                                clip.depth_override = other.depth_override = true;
                            }
                        } else {
                            double raw_depth = avm1_to_number(args[0]);
                            if (isfinite(raw_depth) && raw_depth == floor(raw_depth) &&
                                raw_depth >= -16384 && raw_depth <= 2147483647.0) {
                                const int32_t target_depth = (int32_t)raw_depth;
                                for (AVM1MovieClip &other : g_state.avm1_movieclips) {
                                    if (&other != &clip && !other.removed &&
                                        other.parent_id == clip.parent_id &&
                                        other.depth == target_depth) {
                                        other.depth = clip.depth;
                                        other.depth_override = true;
                                    }
                                }
                                clip.depth = target_depth;
                                clip.depth_override = true;
                            }
                        }
                    }
                } else if (method == "hitTest") {
                    double left, top, right, bottom;
                    bool hit = avm1_movieclip_bounds(object.object_id, &left, &top, &right, &bottom);
                    if (hit && args.size() == 1) {
                        AVM1Value other = args[0];
                        if (other.type != AVM1ValueType::MovieClip) {
                            std::string path;
                            other = avm1_to_string(args[0], &path) ? avm1_resolve_movieclip(path) : avm1_undefined();
                        }
                        double ol, ot, oright, obottom;
                        hit = other.type == AVM1ValueType::MovieClip && other.object_id < g_state.avm1_movieclips.size() &&
                            avm1_movieclip_bounds(other.object_id, &ol, &ot, &oright, &obottom) &&
                            right >= ol && oright >= left && bottom >= ot && obottom >= top;
                    } else if (hit && args.size() >= 2) {
                        double px = avm1_to_number(args[0]), py = avm1_to_number(args[1]);
                        hit = isfinite(px) && isfinite(py) && px >= left && px <= right && py >= top && py <= bottom;
                        // AVM1's third hitTest argument requests a shape test.  The
                        // converted timeline retains rectangular display bounds, so
                        // test each visible item instead of the union bounds. This
                        // preserves holes between disjoint items without claiming
                        // pixel-perfect coverage for vector contours.
                        if (hit && args.size() >= 3 && avm1_to_boolean(args[2]) &&
                            object.object_id < g_state.avm1_movieclips.size()) {
                            if (g_state.has_v14_tree) {
                                hit = v14_hit_test_point(object.object_id, px, py);
                            } else {
                            const F3DFrame &frame = g_state.frames[g_state.current_frame];
                            bool shape_hit = false;
                            for (const F3DRect &rect : frame.rectangles) {
                                if (!avm1_context_belongs_to(rect.context_id, object.object_id)) continue;
                                double x0 = rect.x, y0 = rect.y;
                                double x1 = x0 + rect.width, y1 = y0 + rect.height;
                                uint16_t current = rect.context_id;
                                bool visible = true;
                                for (size_t guard = 0; current != 0 &&
                                     guard < g_state.avm1_movieclips.size(); ++guard) {
                                    if (current >= g_state.avm1_movieclips.size()) break;
                                    const AVM1MovieClip &ancestor = g_state.avm1_movieclips[current];
                                    if (!ancestor.visible || ancestor.removed) {
                                        visible = false;
                                        break;
                                    }
                                    for (const F3DFrame::ActiveClip &active : frame.active_clips) {
                                        if (active.context_id != current) continue;
                                        const double dx = ancestor.x_override
                                            ? (ancestor.x - active.local_x) * active.parent_xscale / 100.0 : 0.0;
                                        const double dy = ancestor.y_override
                                            ? (ancestor.y - active.local_y) * active.parent_yscale / 100.0 : 0.0;
                                        x0 += dx; x1 += dx; y0 += dy; y1 += dy;
                                        break;
                                    }
                                    current = (uint16_t)ancestor.parent_id;
                                }
                                if (visible && px >= std::min(x0, x1) && px <= std::max(x0, x1) &&
                                    py >= std::min(y0, y1) && py <= std::max(y0, y1)) {
                                    shape_hit = true;
                                    break;
                                }
                            }
                            hit = shape_hit;
                            }
                        }
                    } else hit = false;
                    result = avm1_boolean(hit);
                } else if (method == "play") {
                    if (!root_clip && clip.total_frames) {
                        uint32_t base_frame = 0;
                        if (!g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
                            for (const F3DFrame::ActiveClip &active :
                                 g_state.frames[g_state.current_frame].active_clips) {
                                if (active.context_id == object.object_id) {
                                    base_frame = active.frame_index;
                                    break;
                                }
                            }
                        }
                        clip.timeline_offset = (int32_t)clip.current_frame - (int32_t)base_frame;
                    }
                    clip.playing = true;
                if (root_clip) {
                    g_state.playing = true;
                    g_state.root_frame_held = false;
                }
                } else if (method == "stop") {
                    clip.playing = false;
                    if (root_clip) {
                        g_state.playing = false;
                        g_state.root_frame_held = true;
                    }
                } else if (method == "nextFrame" || method == "prevFrame") {
                    uint32_t frame_count = root_clip
                        ? (uint32_t)g_state.frames.size() : clip.total_frames;
                    if (frame_count) {
                        uint32_t current = root_clip ? g_state.current_frame : clip.current_frame;
                        uint32_t target = method == "nextFrame"
                            ? (current + 1) % frame_count
                            : (current + frame_count - 1) % frame_count;
                        avm1_set_movieclip_frame(object.object_id, target);
                        if (root_clip) {
                            g_state.current_frame = target;
                        }
                    }
                } else if (method == "gotoAndPlay" || method == "gotoAndStop") {
                    if (!args.empty()) {
                        uint32_t target = UINT32_MAX;
                        uint32_t frame_count = root_clip
                            ? (uint32_t)g_state.frames.size() : clip.total_frames;
                        if (args[0].type == AVM1ValueType::String) {
                            for (const F3DClipLabel &label : clip.labels) {
                                if (avm1_iequals(label.name, args[0].string)) {
                                    target = label.frame;
                                    break;
                                }
                            }
                            if (target == UINT32_MAX && root_clip) {
                                for (uint32_t fi = 0; fi < g_state.frames.size(); ++fi) {
                                    const auto &lbls = g_state.frames[fi].labels;
                                    for (const std::string &lbl : lbls) {
                                        if (avm1_iequals(lbl, args[0].string)) {
                                            target = fi;
                                            break;
                                        }
                                    }
                                    if (target != UINT32_MAX) break;
                                }
                            }
                        }
                        if (target == UINT32_MAX && frame_count > 0) {
                            double raw_frame = avm1_to_number(args[0]);
                            if (isfinite(raw_frame)) {
                                if (raw_frame < 1.0) target = 0;
                                else if (raw_frame > (double)frame_count) target = frame_count - 1;
                                else target = (uint32_t)raw_frame - 1;
                            }
                        }
                        if (target < frame_count) {
                            avm1_set_movieclip_frame(object.object_id, target);
                            if (root_clip) {
                                g_state.current_frame = target;
                            }
                        }
                    }
                    clip.playing = method == "gotoAndPlay";
                    if (root_clip) {
                        g_state.playing = clip.playing;
                        g_state.root_frame_held = !clip.playing;
                    }
                }
            } else if (object.type == AVM1ValueType::Object &&
                       object.object_id < g_state.avm1_objects.size() &&
                       g_state.avm1_objects[object.object_id].is_math) {
                const double x = args.empty()
                    ? std::numeric_limits<double>::quiet_NaN()
                    : avm1_to_number(args[0]);
                if (method == "random") {
                    result = avm1_number((double)rand() / ((double)RAND_MAX + 1.0));
                } else if (method == "min" || method == "max") {
                    double value = args.empty()
                        ? (method == "min" ? INFINITY : -INFINITY) : x;
                    for (size_t i = 1; i < args.size(); ++i) {
                        double candidate = avm1_to_number(args[i]);
                        if (isnan(candidate)) { value = NAN; break; }
                        value = method == "min" ? std::min(value, candidate)
                                                 : std::max(value, candidate);
                    }
                    result = avm1_number(value);
                } else if (method == "atan2") {
                    result = avm1_number(args.size() < 2 ? NAN :
                        atan2(x, avm1_to_number(args[1])));
                } else if (method == "pow") {
                    result = avm1_number(args.size() < 2 ? NAN :
                        pow(x, avm1_to_number(args[1])));
                } else if (method == "abs") result = avm1_number(fabs(x));
                else if (method == "acos") result = avm1_number(acos(x));
                else if (method == "asin") result = avm1_number(asin(x));
                else if (method == "atan") result = avm1_number(atan(x));
                else if (method == "ceil") result = avm1_number(ceil(x));
                else if (method == "cos") result = avm1_number(cos(x));
                else if (method == "exp") result = avm1_number(exp(x));
                else if (method == "floor") result = avm1_number(floor(x));
                else if (method == "log") result = avm1_number(log(x));
                else if (method == "round") result = avm1_number(floor(x + 0.5));
                else if (method == "sin") result = avm1_number(sin(x));
                else if (method == "sqrt") result = avm1_number(sqrt(x));
                else if (method == "tan") result = avm1_number(tan(x));
            } else if (object.type == AVM1ValueType::Object &&
                       object.object_id < g_state.avm1_objects.size()) {
                AVM1Object &target = g_state.avm1_objects[object.object_id];
                if (target.is_array && method == "push") {
                    for (const AVM1Value &arg : args) {
                        if (!avm1_set_member(object, std::to_string(target.array_length), arg)) return -1;
                    }
                    result = avm1_number(target.array_length);
                } else if (target.is_array && method == "pop") {
                    if (target.array_length) {
                        std::string last = std::to_string(target.array_length - 1);
                        auto it = target.properties.find(last);
                        if (it != target.properties.end()) result = it->second;
                        target.properties.erase(last);
                        --target.array_length;
                    }
                } else if (target.is_array && (method == "sort" || method == "sortOn")) {
                    AVM1Value comparator = avm1_undefined();
                    std::vector<std::string> fields;
                    std::vector<uint32_t> field_options;
                    uint32_t options = 0;
                    size_t next_arg = 0;
                    if (method == "sortOn") {
                        if (!args.empty()) {
                            std::vector<AVM1Value> names;
                            if (avm1_array_read(args[0], &names)) {
                                for (const AVM1Value &name_value : names) {
                                    std::string field;
                                    if (avm1_to_string(name_value, &field)) fields.push_back(field);
                                }
                            } else {
                                std::string field;
                                if (avm1_to_string(args[0], &field)) fields.push_back(field);
                            }
                        }
                        next_arg = 1;
                    } else if (!args.empty() && args[0].type == AVM1ValueType::Function) {
                        comparator = args[0];
                        next_arg = 1;
                    }
                    if (args.size() > next_arg) {
                        std::vector<AVM1Value> option_values;
                        if (method == "sortOn" &&
                            avm1_array_read(args[next_arg], &option_values)) {
                            for (const AVM1Value &option : option_values) {
                                const uint32_t flags = avm1_to_uint32(option);
                                field_options.push_back(flags);
                                options |= flags & (4u | 8u);
                            }
                        } else {
                            options = avm1_to_uint32(args[next_arg]);
                        }
                    }
                    result = object;
                    if (!avm1_array_sort(
                            object, comparator, fields, options, field_options, &result)) return -1;
                } else if (target.is_array && method == "splice") {
                    std::vector<AVM1Value> items;
                    if (!avm1_array_read(object, &items)) return -1;
                    const double count = (double)items.size();
                    double raw_start = args.empty() ? 0 : avm1_to_number(args[0]);
                    if (!isfinite(raw_start)) raw_start = 0;
                    if (raw_start < 0) raw_start = std::max(0.0, count + raw_start);
                    const size_t start = (size_t)std::min(raw_start, count);
                    double raw_delete = args.size() > 1 ? avm1_to_number(args[1]) : count - (double)start;
                    if (!isfinite(raw_delete) || raw_delete < 0) raw_delete = 0;
                    const size_t remove_count = (size_t)std::min(raw_delete, count - (double)start);
                    std::vector<AVM1Value> removed(items.begin() + (ptrdiff_t)start,
                                                   items.begin() + (ptrdiff_t)(start + remove_count));
                    std::vector<AVM1Value> inserted;
                    if (args.size() > 2) inserted.assign(args.begin() + 2, args.end());
                    if (items.size() - remove_count + inserted.size() > kMaxAVM1ArrayLength) {
                        set_error("Tableau AVM1 trop grand après splice"); return -1;
                    }
                    items.erase(items.begin() + (ptrdiff_t)start, items.begin() + (ptrdiff_t)(start + remove_count));
                    items.insert(items.begin() + (ptrdiff_t)start, inserted.begin(), inserted.end());
                    if (!avm1_array_write(object, items) || !avm1_make_array(removed, &result)) return -1;
                } else if (target.is_array && method == "lastIndexOf") {
                    std::vector<AVM1Value> items;
                    if (!avm1_array_read(object, &items)) return -1;
                    result = avm1_number(-1);
                    if (!args.empty() && !items.empty()) {
                        const double raw_start = args.size() > 1
                            ? avm1_to_number(args[1]) : (double)items.size() - 1;
                        int64_t start;
                        if (raw_start == INFINITY) {
                            start = (int64_t)items.size() - 1;
                        } else if (raw_start == -INFINITY) {
                            start = -1;
                        } else if (isnan(raw_start)) {
                            start = 0;
                        } else if (raw_start >= (double)items.size()) {
                            start = (int64_t)items.size() - 1;
                        } else if (raw_start <= -(double)items.size()) {
                            start = -1;
                        } else {
                            start = (int64_t)trunc(raw_start);
                            if (start < 0) start += (int64_t)items.size();
                        }
                        for (int64_t index = start; index >= 0; --index) {
                            const AVM1Value &item = items[(size_t)index];
                            if (item.type == args[0].type &&
                                avm1_abstract_equal(item, args[0])) {
                                result = avm1_number((double)index);
                                break;
                            }
                        }
                    }
                } else if (target.is_array && method == "toString") {
                    std::vector<AVM1Value> items;
                    if (!avm1_array_read(object, &items)) return -1;
                    std::string joined;
                    for (size_t index = 0; index < items.size(); ++index) {
                        if (index) joined += ",";
                        std::string part;
                        if (items[index].type != AVM1ValueType::Undefined &&
                            items[index].type != AVM1ValueType::Null &&
                            avm1_to_string(items[index], &part)) joined += part;
                    }
                    result = avm1_string(joined.substr(0, kMaxAVM1StringBytes));
                } else if (target.is_array && method == "join") {
                    std::string separator = args.empty() ? "," : std::string();
                    if (!args.empty() && !avm1_to_string(args[0], &separator)) return -1;
                    std::string joined;
                    for (uint32_t i = 0; i < target.array_length; ++i) {
                        if (i) joined += separator;
                        AVM1Value item;
                        if (avm1_get_member(object, std::to_string(i), &item) &&
                            item.type != AVM1ValueType::Undefined && item.type != AVM1ValueType::Null) {
                            std::string part;
                            if (!avm1_to_string(item, &part) || joined.size() + part.size() > kMaxAVM1StringBytes) {
                                set_error("Résultat join AVM1 trop long"); return -1;
                            }
                            joined += part;
                        }
                    }
                    result = avm1_string(joined);
                } else if (target.is_array && method == "concat") {
                    std::vector<AVM1Value> items;
                    if (!avm1_array_read(object, &items)) return -1;
                    for (const AVM1Value &arg : args) {
                        if (arg.type == AVM1ValueType::Object &&
                            arg.object_id < g_state.avm1_objects.size() &&
                            g_state.avm1_objects[arg.object_id].is_array) {
                            std::vector<AVM1Value> appended;
                            if (!avm1_array_read(arg, &appended) ||
                                items.size() + appended.size() > kMaxAVM1ArrayLength) {
                                set_error("Tableau AVM1 trop grand après concat"); return -1;
                            }
                            items.insert(items.end(), appended.begin(), appended.end());
                        } else {
                            if (items.size() >= kMaxAVM1ArrayLength) {
                                set_error("Tableau AVM1 trop grand après concat"); return -1;
                            }
                            items.push_back(arg);
                        }
                    }
                    if (!avm1_make_array(items, &result)) return -1;
                } else if (target.is_array && (method == "shift" || method == "unshift" ||
                           method == "reverse" || method == "slice" ||
                           method == "indexOf")) {
                    std::vector<AVM1Value> items;
                    items.reserve(target.array_length + args.size());
                    for (uint32_t index = 0; index < target.array_length; ++index) {
                        AVM1Value item;
                        if (!avm1_get_member(object, std::to_string(index), &item)) return -1;
                        items.push_back(item);
                    }
                    if (method == "indexOf") {
                        const double raw_start = args.size() > 1 ? avm1_to_number(args[1]) : 0;
                        int64_t start = 0;
                        if (isfinite(raw_start)) {
                            if (raw_start >= (double)items.size()) start = (int64_t)items.size();
                            else if (raw_start <= -(double)items.size()) start = 0;
                            else {
                                start = (int64_t)raw_start;
                                if (start < 0) start = (int64_t)items.size() + start;
                            }
                        }
                        size_t found = items.size();
                        for (size_t index = (size_t)std::min<int64_t>(start, items.size());
                             index < items.size(); ++index) {
                            if (!args.empty() && items[index].type == args[0].type &&
                                avm1_abstract_equal(items[index], args[0])) {
                                found = index;
                                break;
                            }
                        }
                        result = avm1_number(found == items.size() ? -1 : (double)found);
                    } else if (method == "slice") {
                        auto normalize = [&](double raw, size_t fallback) -> size_t {
                            if (!isfinite(raw)) return fallback;
                            if (raw >= (double)items.size()) return items.size();
                            if (raw <= -(double)items.size()) return 0;
                            int64_t index = (int64_t)raw;
                            if (index < 0) index = (int64_t)items.size() + index;
                            return (size_t)std::min<int64_t>(index, items.size());
                        };
                        size_t begin = normalize(args.empty() ? 0 : avm1_to_number(args[0]), 0);
                        size_t end = normalize(args.size() < 2 ? (double)items.size() :
                                                avm1_to_number(args[1]), items.size());
                        if (!avm1_create_object(true, &result)) return -1;
                        for (size_t index = begin; index < end; ++index) {
                            if (!avm1_set_member(result, std::to_string(index - begin), items[index])) return -1;
                        }
                    } else {
                        if (method == "shift") {
                            if (!items.empty()) result = items.front();
                            if (!items.empty()) items.erase(items.begin());
                        } else if (method == "unshift") {
                            if (items.size() + args.size() > kMaxAVM1ArrayLength) {
                                set_error("Tableau AVM1 trop grand après unshift"); return -1;
                            }
                            items.insert(items.begin(), args.begin(), args.end());
                            result = avm1_number((double)items.size());
                        } else if (method == "reverse") {
                            std::reverse(items.begin(), items.end());
                            result = object;
                        } else {
                            for (const AVM1Value &arg : args) {
                                if (arg.type == AVM1ValueType::Object &&
                                    arg.object_id < g_state.avm1_objects.size() &&
                                    g_state.avm1_objects[arg.object_id].is_array) {
                                    const AVM1Object &source = g_state.avm1_objects[arg.object_id];
                                    if (items.size() + source.array_length > kMaxAVM1ArrayLength) {
                                        set_error("Tableau AVM1 trop grand après concat"); return -1;
                                    }
                                    for (uint32_t index = 0; index < source.array_length; ++index) {
                                        AVM1Value item;
                                        if (!avm1_get_member(arg, std::to_string(index), &item)) return -1;
                                        items.push_back(item);
                                    }
                                } else {
                                    if (items.size() >= kMaxAVM1ArrayLength) {
                                        set_error("Tableau AVM1 trop grand après concat"); return -1;
                                    }
                                    items.push_back(arg);
                                }
                            }
                            if (!avm1_create_object(true, &result)) return -1;
                        }
                        for (auto property = target.properties.begin();
                             property != target.properties.end();) {
                            uint32_t index = 0;
                            if (avm1_parse_array_index(property->first, &index)) {
                                auto removed = property++;
                                avm1_erase_property(&target, removed);
                            } else {
                                ++property;
                            }
                        }
                        target.array_length = 0;
                        for (size_t index = 0; index < items.size(); ++index) {
                            if (!avm1_set_member(object, std::to_string(index), items[index])) return -1;
                        }
                        if (method == "concat") {
                            for (size_t index = 0; index < items.size(); ++index) {
                                if (!avm1_set_member(result, std::to_string(index), items[index])) return -1;
                            }
                        }
                    }
                } else if (method == "addProperty" && args.size() >= 2) {
                    std::string prop_name;
                    if (avm1_to_string(args[0], &prop_name) && !prop_name.empty() &&
                        args[1].type == AVM1ValueType::Function) {
                        AVM1Accessor acc;
                        acc.getter = args[1];
                        acc.setter = args.size() > 2 ? args[2] : avm1_null();
                        target.accessors[prop_name] = acc;
                        result = avm1_boolean(true);
                    } else {
                        result = avm1_boolean(false);
                    }
                } else if (method == "watch" && args.size() >= 2) {
                    std::string property;
                    if (avm1_to_string(args[0], &property) &&
                        args[1].type == AVM1ValueType::Function && !property.empty()) {
                        AVM1Watch watch;
                        watch.handler = args[1];
                        watch.user_data = args.size() > 2 ? args[2] : avm1_undefined();
                        target.watchers[property] = watch;
                        result = avm1_boolean(true);
                    } else {
                        result = avm1_boolean(false);
                    }
                } else if (method == "unwatch" && !args.empty()) {
                    std::string property;
                    result = avm1_boolean(avm1_to_string(args[0], &property) &&
                        target.watchers.erase(property) != 0);
                } else if (target.is_broadcaster && method == "addListener") {
                    result = avm1_boolean(!args.empty() &&
                        avm1_add_listener(&target.broadcaster_listeners, args[0]));
                } else if (target.is_broadcaster && method == "removeListener") {
                    result = avm1_boolean(!args.empty() &&
                        avm1_remove_listener(&target.broadcaster_listeners, args[0]));
                } else if (target.is_broadcaster && method == "broadcastMessage" &&
                           !args.empty()) {
                    std::string event_name;
                    if (!avm1_to_string(args[0], &event_name)) return -1;
                    std::vector<AVM1Value> event_args(args.begin() + 1, args.end());
                    if (!avm1_broadcast(target.broadcaster_listeners,
                                        event_name.c_str(), event_args)) return -1;
                } else if (method == "hasOwnProperty") {
                    std::string property;
                    result = avm1_boolean(!args.empty() && avm1_to_string(args[0], &property) &&
                        target.properties.find(property) != target.properties.end());
                }
            }
            if (!native_handled && method_callable.type != AVM1ValueType::Function &&
                !method.empty() && object.type != AVM1ValueType::Undefined &&
                object.type != AVM1ValueType::Null && !avm1_method_known(object, method)) {
                avm1_note_gap(avm1_describe(object) + "." + method + "()");
            }
            if (!avm1_push(&stack, result)) return -1;
            break;
        }
        case 0x53: {
            AVM1Value method_value, object, count_value;
            if (!avm1_pop(&stack, &method_value) || !avm1_pop(&stack, &object) ||
                !avm1_pop(&stack, &count_value)) return -1;
            std::string method;
            double raw_count = avm1_to_number(count_value);
            if (!avm1_to_string(method_value, &method) || !isfinite(raw_count) ||
                raw_count < 0 || raw_count > (double)kMaxAVM1Stack || raw_count != floor(raw_count)) {
                set_error("Constructeur NewMethod AVM1 invalide"); return -1;
            }
            std::vector<AVM1Value> args((size_t)raw_count);
            for (AVM1Value &arg : args) if (!avm1_pop(&stack, &arg)) return -1;
            AVM1Value callable = avm1_undefined();
            if (object.type == AVM1ValueType::Function && method.empty()) callable = object;
            else if (object.type == AVM1ValueType::Object && method.empty()) callable = object;
            else if (object.type == AVM1ValueType::Object && !method.empty() &&
                     !avm1_get_member(object, method, &callable)) return -1;
            AVM1Value result = avm1_undefined();
            if (callable.type == AVM1ValueType::Object &&
                callable.object_id < g_state.avm1_objects.size() &&
                g_state.avm1_objects[callable.object_id].native_class == "NativeClass") {
                bool native_constructed = false;
                if (!avm1_construct_native(
                    g_state.avm1_objects[callable.object_id].native_name,
                    args, &result, &native_constructed)) return -1;
            } else if (callable.type == AVM1ValueType::Function && callable.object_id < g_state.avm1_functions.size()) {
                AVM1Value instance;
                if (!avm1_create_object(false, &instance)) return -1;
                const AVM1Function &target = g_state.avm1_functions[callable.object_id];
                AVM1Object &instance_object = g_state.avm1_objects[instance.object_id];
                instance_object.constructor_id = callable.object_id;
                instance_object.prototype_id = target.prototype_id;
                F3DFrame::ActionScript function_script = {};
                function_script.flags = 1;
                if (execute_avm1_action_script(function_script, &target, &args, &result, &instance) != 0) return -1;
                result = instance;
            }
            if (!avm1_push(&stack, result)) return -1;
            break;
        }
        case 0x46:
        case 0x55: {
            AVM1Value target;
            if (!avm1_pop(&stack, &first)) return -1;
            if (action.opcode == 0x46) {
                std::string variable_name;
                if (!avm1_to_string(first, &variable_name)) return -1;
                target = avm1_get_variable(variable_name);
            } else {
                target = first;
            }
            if (!avm1_push(&stack, avm1_null())) return -1;
            std::set<std::string> enumerated;
            auto push_properties = [&](const std::unordered_map<std::string, AVM1Value> &properties,
                                       const std::map<std::string, uint8_t> &property_flags) {
                for (const auto &property : properties) {
                    if (!enumerated.insert(property.first).second) continue;
                    auto flags = property_flags.find(property.first);
                    if ((flags == property_flags.end() || !(flags->second & 2)) &&
                        !avm1_push(&stack, avm1_string(property.first))) return false;
                }
                return true;
            };
            if (target.type == AVM1ValueType::Object &&
                target.object_id < g_state.avm1_objects.size()) {
                uint32_t object_id = target.object_id;
                for (size_t depth = 0; object_id < g_state.avm1_objects.size() &&
                     depth <= g_state.avm1_objects.size(); ++depth) {
                    const AVM1Object &object = g_state.avm1_objects[object_id];
                    if (!push_properties(object.properties, object.property_flags)) return -1;
                    if (object.prototype_id == UINT32_MAX ||
                        object.prototype_id == object_id) break;
                    object_id = object.prototype_id;
                }
            } else if (target.type == AVM1ValueType::MovieClip &&
                       target.object_id < g_state.avm1_movieclips.size()) {
                const AVM1MovieClip &clip = g_state.avm1_movieclips[target.object_id];
                if (!push_properties(clip.properties, clip.property_flags)) return -1;
                if (!g_state.frames.empty() &&
                    g_state.current_frame < g_state.frames.size()) {
                    for (uint16_t id :
                         g_state.frames[g_state.current_frame].active_contexts) {
                        if (id < g_state.avm1_movieclips.size() &&
                            g_state.avm1_movieclips[id].parent_id == target.object_id &&
                            !g_state.avm1_movieclips[id].name.empty() &&
                            enumerated.insert(g_state.avm1_movieclips[id].name).second &&
                            !avm1_push(&stack,
                                avm1_string(g_state.avm1_movieclips[id].name))) return -1;
                    }
                }
            }
            break;
        }
        case 0x87: {
            uint8_t register_index = operands[0];
            if (stack.empty()) {
                set_error("Sous-dépassement de pile AVM1");
                return -1;
            }
            if (registers.size() <= register_index) {
                registers.resize((size_t)register_index + 1);
            }
            registers[register_index] = stack.back();
            break;
        }
        case 0x81:
        {
            uint32_t target_frame =
                (uint32_t)(operands[0] | ((uint16_t)operands[1] << 8));
            if (g_state.current_this.type != AVM1ValueType::MovieClip ||
                g_state.current_this.object_id >= g_state.avm1_movieclips.size()) {
                ++g_state.compat_gaps["GotoFrameWithoutActiveClip"];
                break;
            }
            AVM1MovieClip &clip = g_state.avm1_movieclips[g_state.current_this.object_id];
            if (target_frame >= clip.total_frames) {
                ++g_state.compat_gaps["GotoFrameTargetUnavailable"];
                break;
            }
            avm1_set_movieclip_frame(g_state.current_this.object_id, target_frame);
            clip.playing = false;
            if (g_state.current_this.object_id == 0) {
                g_state.playing = false;
                g_state.root_frame_held = true;
            }
            break;
        }
        case 0x20: {
            if (!avm1_pop(&stack, &first)) return -1;
            if (first.type == AVM1ValueType::MovieClip) {
                g_state.current_this = first;
                break;
            }
            std::string target_path;
            if (!avm1_to_string(first, &target_path)) return -1;
            g_state.current_this = target_path.empty()
                ? avm1_root_clip_value() : avm1_resolve_movieclip(target_path);
            break;
        }
        case 0x8A:
            // All frames are already loaded in memory; never skip.
            break;
        case 0x8D:
            if (!avm1_pop(&stack, &first)) return -1;
            // All frames are already loaded in memory; never skip.
            break;
        case 0x8F: {
            const uint8_t try_flags = operands[0];
            const uint16_t try_size = (uint16_t)(operands[1] | ((uint16_t)operands[2] << 8));
            const uint16_t catch_size = (uint16_t)(operands[3] | ((uint16_t)operands[4] << 8));
            const uint16_t finally_size = (uint16_t)(operands[5] | ((uint16_t)operands[6] << 8));
            const bool has_catch = (try_flags & 0x01) != 0;
            const bool has_finally = (try_flags & 0x02) != 0;
            const bool catch_in_reg = (try_flags & 0x04) != 0;
            uint8_t catch_reg = 0;
            std::string catch_name;
            if (catch_in_reg) {
                catch_reg = operands[7];
            } else {
                catch_name.assign(reinterpret_cast<const char *>(operands + 7), action.payload_length - 7 - 1);
            }
            const size_t body_off = action.payload_offset + action.payload_length;
            if ((size_t)try_size + (size_t)catch_size + (size_t)finally_size >
                action_bytecode.size() - body_off || g_state.try_depth >= 64) {
                set_error("Bloc Try AVM1 invalide ou trop profond");
                return -1;
            }
            auto run_block = [&](size_t start, uint16_t len) -> int {
                if (len == 0) return 0;
                F3DFrame::ActionScript sub = {};
                sub.flags = 1;
                sub.context_id = script.context_id;
                sub.context_frame = script.context_frame;
                sub.bytecode.assign(action_bytecode.begin() + start,
                                    action_bytecode.begin() + start + len);
                return execute_avm1_action_script(
                    sub, NULL, NULL, NULL, NULL, true, &registers, &constants);
            };

            const uint32_t saved_try_depth = g_state.try_depth;
            g_state.try_depth = saved_try_depth + 1;
            if (run_block(body_off, try_size) != 0) {
                g_state.try_depth = saved_try_depth;
                return -1;
            }
            if (g_state.exception_pending && has_catch) {
                AVM1Value caught = g_state.pending_exception;
                g_state.exception_pending = false;
                g_state.pending_exception = avm1_undefined();
                if (catch_in_reg) {
                    if (registers.size() <= catch_reg) registers.resize((size_t)catch_reg + 1);
                    registers[catch_reg] = caught;
                } else if (!catch_name.empty()) {
                    if (function) {
                        if (!avm1_define_local(catch_name, caught)) {
                            g_state.try_depth = saved_try_depth;
                            return -1;
                        }
                    } else if (!avm1_set_variable(catch_name, caught)) {
                        g_state.try_depth = saved_try_depth;
                        return -1;
                    }
                }
                g_state.try_depth = has_finally ? saved_try_depth + 1 : saved_try_depth;
                if (run_block(body_off + try_size, catch_size) != 0) {
                    g_state.try_depth = saved_try_depth;
                    return -1;
                }
            }
            g_state.try_depth = saved_try_depth;
            if (has_finally) {
                bool had_exc = g_state.exception_pending;
                AVM1Value saved_exc = g_state.pending_exception;
                g_state.exception_pending = false;
                g_state.pending_exception = avm1_undefined();
                if (run_block(body_off + try_size + catch_size, finally_size) != 0) return -1;
                if (!g_state.exception_pending && had_exc) {
                    g_state.exception_pending = true;
                    g_state.pending_exception = saved_exc;
                }
            }
            if (g_state.exception_pending) return 0;
            break;
        }
        case 0x94: {
            if (!avm1_pop(&stack, &first)) return -1;
            const uint16_t with_size = (uint16_t)(operands[0] | ((uint16_t)operands[1] << 8));
            const size_t body_offset = action.payload_offset + action.payload_length;
            if (with_size > action_bytecode.size() - body_offset ||
                g_state.avm1_with_scopes.size() >= 64) {
                set_error("Portée With AVM1 invalide ou trop profonde");
                return -1;
            }
            F3DFrame::ActionScript nested = {};
            nested.flags = 1;
            nested.context_id = script.context_id;
            nested.context_frame = script.context_frame;
            nested.bytecode.assign(action_bytecode.begin() + body_offset,
                action_bytecode.begin() + body_offset + with_size);
            g_state.avm1_with_scopes.push_back(first);
            struct WithScopeGuard {
                ~WithScopeGuard() { g_state.avm1_with_scopes.pop_back(); }
            } with_guard;
            if (execute_avm1_action_script(
                nested, NULL, NULL, NULL, NULL, true, &registers, &constants) != 0)
                return -1;
            if (g_state.exception_pending) return 0;
            break;
        }
        case 0x9E: {
            if (!avm1_pop(&stack, &first)) return -1;
            uint32_t target_clip_id = g_state.current_this.type == AVM1ValueType::MovieClip
                ? g_state.current_this.object_id : 0;
            AVM1Value frame_spec = first;
            if (first.type == AVM1ValueType::String) {
                size_t colon = first.string.find(':');
                if (colon != std::string::npos) {
                    AVM1Value resolved = avm1_resolve_movieclip(first.string.substr(0, colon));
                    if (resolved.type == AVM1ValueType::MovieClip) target_clip_id = resolved.object_id;
                    frame_spec = avm1_string(first.string.substr(colon + 1));
                }
            }
            if (target_clip_id < g_state.avm1_movieclips.size()) {
                uint32_t target_frame = 0;
                bool found = false;
                const AVM1MovieClip &tclip = g_state.avm1_movieclips[target_clip_id];
                if (frame_spec.type == AVM1ValueType::Number ||
                    (frame_spec.type == AVM1ValueType::String && !frame_spec.string.empty() &&
                     isdigit((unsigned char)frame_spec.string[0]))) {
                    double num = avm1_to_number(frame_spec);
                    if (isfinite(num) && num >= 1 && num <= tclip.total_frames) {
                        target_frame = (uint32_t)num - 1;
                        found = true;
                    }
                }
                if (!found && frame_spec.type == AVM1ValueType::String) {
                    for (const F3DClipLabel &lbl : tclip.labels) {
                        if (lbl.name == frame_spec.string) {
                            target_frame = lbl.frame;
                            found = true;
                            break;
                        }
                    }
                }
                if (found) {
                    AVM1Value ctx = {};
                    ctx.type = AVM1ValueType::MovieClip;
                    ctx.object_id = target_clip_id;
                    const uint32_t ctx_id = tclip.dynamic ? tclip.source_context_id : target_clip_id;
                    for (const F3DFrame &f : g_state.frames) {
                        for (const F3DFrame::ActionScript &s : f.action_scripts) {
                            if (s.context_id == ctx_id && s.context_frame == target_frame && (s.flags & 0x01)) {
                                if (execute_avm1_action_script(s, NULL, NULL, NULL, &ctx) != 0) return -1;
                                if (g_state.exception_pending) return 0;
                            }
                        }
                    }
                }
            }
            break;
        }
        case 0x8B: {
            const std::string target_path = avm1_decode_swf_string(
                operands, action.payload_length - 1);
            g_state.current_this = target_path.empty()
                ? avm1_root_clip_value() : avm1_resolve_movieclip(target_path);
            break;
        }
        case 0x8C: {
            const std::string label = avm1_decode_swf_string(
                operands, action.payload_length - 1);
            bool found = false;
            if (g_state.current_this.type == AVM1ValueType::MovieClip &&
                g_state.current_this.object_id < g_state.avm1_movieclips.size()) {
                const uint32_t context_id = g_state.current_this.object_id;
                AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
                for (const F3DClipLabel &candidate : clip.labels) {
                    if (avm1_iequals(candidate.name, label)) {
                        avm1_set_movieclip_frame(context_id, candidate.frame);
                        clip.playing = false;
                        if (context_id == 0) {
                            g_state.playing = false;
                            g_state.root_frame_held = true;
                        }
                        found = true;
                        break;
                    }
                }
                if (!found && context_id == 0) {
                    for (uint32_t frame_index = 0; frame_index < g_state.frames.size(); ++frame_index) {
                        const auto &labels = g_state.frames[frame_index].labels;
                        for (const std::string &lbl : labels) {
                            if (avm1_iequals(lbl, label)) {
                                avm1_set_movieclip_frame(0, frame_index);
                                clip.playing = false;
                                g_state.playing = false;
                                g_state.root_frame_held = true;
                                found = true;
                                break;
                            }
                        }
                        if (found) break;
                    }
                }
            }
            if (!found) {
                ++g_state.compat_gaps["GotoLabelTargetUnavailable"];
            }
            break;
        }
        case 0x9F: {
            if (stack.empty()) {
                set_error("Sous-dépassement de pile AVM1 dans GotoFrame2");
                return -1;
            }
            AVM1Value target = stack.back();
            stack.pop_back();
            const uint8_t flags = operands[0];
            uint32_t target_frame = UINT32_MAX;
            const uint32_t context_id = g_state.current_this.type == AVM1ValueType::MovieClip
                ? g_state.current_this.object_id : UINT32_MAX;
            AVM1MovieClip *clip = context_id < g_state.avm1_movieclips.size()
                ? &g_state.avm1_movieclips[context_id] : NULL;
            if (target.type == AVM1ValueType::String) {
                if (clip) {
                    for (const F3DClipLabel &label : clip->labels) {
                        if (avm1_iequals(label.name, target.string)) {
                            target_frame = label.frame;
                            break;
                        }
                    }
                }
                if (target_frame == UINT32_MAX && context_id == 0) {
                    for (uint32_t frame_index = 0; frame_index < g_state.frames.size(); ++frame_index) {
                        const auto &labels = g_state.frames[frame_index].labels;
                        for (const std::string &lbl : labels) {
                            if (avm1_iequals(lbl, target.string)) {
                                target_frame = frame_index;
                                break;
                            }
                        }
                        if (target_frame != UINT32_MAX) break;
                    }
                }
            }
            if (target_frame == UINT32_MAX && clip) {
                double raw_frame = avm1_to_number(target);
                if (isfinite(raw_frame)) {
                    int64_t frame_number = (int64_t)raw_frame;
                    if (flags & 0x02) {
                        frame_number += (uint16_t)(operands[1] | ((uint16_t)operands[2] << 8));
                    }
                    uint32_t frame_count = clip->total_frames;
                    if (frame_count > 0) {
                        if (frame_number < 1) {
                            target_frame = 0;
                        } else if (frame_number > (int64_t)frame_count) {
                            target_frame = frame_count - 1;
                        } else {
                            target_frame = (uint32_t)(frame_number - 1);
                        }
                    }
                }
            }
            if (target_frame == UINT32_MAX || !clip) {
                ++g_state.compat_gaps["GotoFrame2TargetUnavailable"];
                if (clip) {
                    clip->playing = (flags & 0x01) != 0;
                    if (context_id == 0) {
                        g_state.playing = clip->playing;
                        g_state.root_frame_held = !clip->playing;
                    }
                }
                break;
            }
            avm1_set_movieclip_frame(context_id, target_frame);
            if (context_id == 0) {
                g_state.playing = (flags & 0x01) != 0;
                g_state.root_frame_held = !g_state.playing;
            } else {
                clip->playing = (flags & 0x01) != 0;
            }
            break;
        }
        case 0x88: {
            constants.clear();
            uint16_t count = (uint16_t)(operands[0] | ((uint16_t)operands[1] << 8));
            size_t offset = action.payload_offset + 2;
            for (uint16_t index = 0; index < count; ++index) {
                size_t end = offset;
                while (end < action.payload_offset + action.payload_length &&
                       bytecode[end] != 0) {
                    ++end;
                }
                constants.emplace_back(
                    reinterpret_cast<const char *>(bytecode + offset), end - offset);
                offset = end + 1;
            }
            break;
        }
        case 0x96: {
            size_t offset = action.payload_offset;
            const size_t end = offset + action.payload_length;
            while (offset < end) {
                uint8_t value_type = bytecode[offset++];
                switch (value_type) {
                case 0: {
                    size_t string_end = offset;
                    while (string_end < end && bytecode[string_end] != 0) {
                        ++string_end;
                    }
                    std::string text = avm1_decode_swf_string(
                        bytecode + offset, string_end - offset);
                    if (!avm1_push(&stack, avm1_string(text))) return -1;
                    offset = string_end + 1;
                    break;
                }
                case 1: {
                    float number = 0.0f;
                    memcpy(&number, bytecode + offset, sizeof(number));
                    if (!avm1_push(&stack, avm1_number(number))) return -1;
                    offset += 4;
                    break;
                }
                case 2:
                    if (!avm1_push(&stack, avm1_null())) return -1;
                    break;
                case 3:
                    if (!avm1_push(&stack, avm1_undefined())) return -1;
                    break;
                case 5:
                    if (!avm1_push(&stack, avm1_boolean(bytecode[offset++] != 0))) {
                        return -1;
                    }
                    break;
                case 4: {
                    uint8_t register_index = bytecode[offset++];
                    AVM1Value value = register_index < registers.size()
                        ? registers[register_index]
                        : avm1_undefined();
                    if (!avm1_push(&stack, value)) return -1;
                    break;
                }
                case 6: {
                    uint32_t high_word =
                        (uint32_t)bytecode[offset] |
                        ((uint32_t)bytecode[offset + 1] << 8) |
                        ((uint32_t)bytecode[offset + 2] << 16) |
                        ((uint32_t)bytecode[offset + 3] << 24);
                    uint32_t low_word =
                        (uint32_t)bytecode[offset + 4] |
                        ((uint32_t)bytecode[offset + 5] << 8) |
                        ((uint32_t)bytecode[offset + 6] << 16) |
                        ((uint32_t)bytecode[offset + 7] << 24);
                    uint64_t bits = ((uint64_t)high_word << 32) | low_word;
                    double number = 0.0;
                    memcpy(&number, &bits, sizeof(number));
                    if (!avm1_push(&stack, avm1_number(number))) return -1;
                    offset += 8;
                    break;
                }
                case 7: {
                    int32_t number = 0;
                    memcpy(&number, bytecode + offset, sizeof(number));
                    if (!avm1_push(&stack, avm1_number(number))) return -1;
                    offset += 4;
                    break;
                }
                case 8: {
                    uint8_t index = bytecode[offset++];
                    AVM1Value value = index < constants.size()
                        ? avm1_string(constants[index])
                        : avm1_undefined();
                    if (!avm1_push(&stack, value)) return -1;
                    break;
                }
                case 9: {
                    uint16_t index =
                        (uint16_t)(bytecode[offset] | ((uint16_t)bytecode[offset + 1] << 8));
                    offset += 2;
                    AVM1Value value = index < constants.size()
                        ? avm1_string(constants[index])
                        : avm1_undefined();
                    if (!avm1_push(&stack, value)) return -1;
                    break;
                }
                default:
                    set_error("Type ActionPush AVM1 non pris en charge");
                    return -1;
                }
            }
            break;
        }
        case 0x99:
        case 0x9D: {
            bool take_branch = action.opcode == 0x99;
            if (action.opcode == 0x9D) {
                if (!avm1_pop(&stack, &first)) return -1;
                take_branch = avm1_to_boolean(first);
            }
            if (!take_branch) break;
            uint16_t raw_offset =
                (uint16_t)(operands[0] | ((uint16_t)operands[1] << 8));
            int32_t branch_offset = raw_offset < 0x8000
                ? (int32_t)raw_offset
                : (int32_t)raw_offset - 0x10000;
            int64_t target = (int64_t)action.next_offset + branch_offset;
            if (target < 0 || target > (int64_t)action_bytecode.size()) {
                if (return_value) *return_value = avm1_undefined();
                return 0;
            }
            if (target == (int64_t)action_bytecode.size() && function) {
                pc = actions.size();
                break;
            }
            auto target_action = std::lower_bound(
                actions.begin(),
                actions.end(),
                (size_t)target,
                [](const AVM1ActionRecord &record, size_t position) {
                    return record.offset < position;
                });
            if (target_action == actions.end() ||
                target_action->offset != (size_t)target) {
                if (return_value) *return_value = avm1_undefined();
                return 0;
            }
            pc = (size_t)(target_action - actions.begin());
            break;
        }
        default: {
            char msg[64];
            snprintf(msg, sizeof(msg), "AVM1 opcode non supporte: 0x%02X", (unsigned)action.opcode);
            avm1_note_gap(msg);
            break;
        }
        }
    }
    if (return_value) *return_value = avm1_undefined();
    return 0;
}

bool avm1_call_value(const AVM1Value &callable, const AVM1Value &this_value,
                     const std::vector<AVM1Value> &args, AVM1Value *result)
{
    if (callable.type != AVM1ValueType::Function ||
        callable.object_id >= g_state.avm1_functions.size()) return true;
    // deque : la référence reste valide même si le script définit de nouvelles fonctions.
    const AVM1Function &target = g_state.avm1_functions[callable.object_id];
    F3DFrame::ActionScript function_script = {};
    function_script.flags = 1;
    AVM1Value this_copy = this_value;
    return execute_avm1_action_script(function_script, &target, &args, result, &this_copy) == 0;
}

template <typename Callback>
int v14_for_each_clip_id(size_t end, Callback callback)
{
    if (end == 0) return 0;
    int result = callback(0);
    if (result != 0) return result;
    const size_t first_dynamic_id = std::min(
        end, std::max<size_t>(1, g_state.clip_contexts.size()));
    for (size_t id = first_dynamic_id; id < end; ++id) {
        result = callback(id);
        if (result != 0) return result;
    }
    return 0;
}

int v14_process_pending_frame()
{
    if (!g_state.frame_actions_pending) {
        return 0;
    }
    g_state.frame_actions_pending = false;
    const bool animation_tick = g_state.animation_tick_pending;
    g_state.root_frame_actions_pending = false;
    g_state.animation_tick_pending = false;

    if (animation_tick) {
        g_state.v14_button_anim_tick++;
        const size_t advance_count = g_state.avm1_movieclips.size();
        if (v14_for_each_clip_id(advance_count, [&](size_t id) {
            AVM1MovieClip &clip = g_state.avm1_movieclips[id];
            if (!clip.is_v14_node || clip.removed || clip.kind != 1) return 0;
            if (id == 0) {
                if (clip.playing && !g_state.root_frame_held && !clip.frame_action_pending) {
                    clip.current_frame = g_state.current_frame;
                    v14_sync_clip_frame(0, g_state.current_frame, true);
                }
            } else if (clip.playing && !clip.frame_action_pending && clip.total_frames > 1) {
                uint32_t next_frame = (clip.current_frame + 1) % clip.total_frames;
                clip.current_frame = next_frame;
                v14_sync_clip_frame((uint32_t)id, next_frame, true);
            }
            return 0;
        }) != 0) return -1;
    }

    for (int pass = 0; pass < 8; ++pass) {
        bool any_ran = false;
        const size_t clip_count = g_state.avm1_movieclips.size();
        const int pass_result = v14_for_each_clip_id(clip_count, [&](size_t id) {
            if (id >= g_state.avm1_movieclips.size()) return 0;
            if (!g_state.avm1_movieclips[id].is_v14_node ||
                g_state.avm1_movieclips[id].removed ||
                g_state.avm1_movieclips[id].kind != 1) {
                return 0;
            }
            const uint16_t char_id = g_state.avm1_movieclips[id].character_id;
            const F3DSpriteDef *sdef = v14_find_sprite(char_id);
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = (uint32_t)id;

            if (sdef && !sdef->init_actions.empty() &&
                g_state.v14_init_done.find(char_id) == g_state.v14_init_done.end()) {
                g_state.v14_init_done[char_id] = true;
                any_ran = true;
                for (const F3DSymbolAction &act : sdef->init_actions) {
                    if (!act.executable) continue;
                    F3DFrame::ActionScript script = {};
                    script.flags = 1;
                    script.context_id = (uint16_t)std::min<size_t>(id, 0xFFFF);
                    script.context_frame = (uint16_t)g_state.avm1_movieclips[id].current_frame;
                    script.bytecode_ref = &act.bytecode;
                    if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                        return -1;
                }
            }

            if (id >= g_state.avm1_movieclips.size() || g_state.avm1_movieclips[id].removed)
                return 0;

            auto fire_v14_clip_events = [&](uint32_t mask) -> int {
                const auto &src_events = g_state.avm1_movieclips[id].dynamic_events;
                if (src_events.empty()) return 0;
                std::vector<F3DClipContext::EventScript> events;
                for (const F3DClipContext::EventScript &ev : src_events) {
                    if (ev.executable && (ev.event_flags & mask)) events.push_back(ev);
                }
                if (events.empty()) return 0;
                for (const F3DClipContext::EventScript &ev : events) {
                    F3DFrame::ActionScript script = {};
                    script.flags = ev.executable;
                    script.context_id = (uint16_t)std::min<size_t>(id, 0xFFFF);
                    script.context_frame = (uint16_t)g_state.avm1_movieclips[id].current_frame;
                    script.bytecode_ref = &ev.bytecode;
                    if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                        return -1;
                }
                return 0;
            };

            if (!g_state.avm1_movieclips[id].initialize_event_fired) {
                g_state.avm1_movieclips[id].initialize_event_fired = true;
                any_ran = true;
                if (fire_v14_clip_events(F3D_CLIP_EVENT_INITIALIZE) != 0) return -1;
                if (id >= g_state.avm1_movieclips.size() || g_state.avm1_movieclips[id].removed)
                    return 0;
                if (fire_v14_clip_events(F3D_CLIP_EVENT_CONSTRUCT) != 0) return -1;
            }
            if (id >= g_state.avm1_movieclips.size() || g_state.avm1_movieclips[id].removed)
                return 0;

            if (!g_state.avm1_movieclips[id].load_event_fired) {
                g_state.avm1_movieclips[id].load_event_fired = true;
                any_ran = true;
                if (fire_v14_clip_events(F3D_CLIP_EVENT_LOAD) != 0) return -1;
            }
            if (id >= g_state.avm1_movieclips.size() || g_state.avm1_movieclips[id].removed)
                return 0;

            if (g_state.avm1_movieclips[id].frame_action_pending) {
                g_state.avm1_movieclips[id].frame_action_pending = false;
                any_ran = true;
                if (sdef && !sdef->frames.empty()) {
                    const uint32_t fidx =
                        g_state.avm1_movieclips[id].current_frame % (uint32_t)sdef->frames.size();
                    const F3DSpriteFrameDef &sfr = sdef->frames[fidx];
                    for (const F3DFrame::SoundEvent &snd : sfr.sounds) {
                        if (snd.flags & F3D_SOUND_EVENT_STOP) {
                            f3d_platform_stop_sound(snd.id);
                        } else if (f3d_platform_play_sound(
                                       snd.id, snd.loops ? snd.loops : 1,
                                       snd.flags, 100, 0,
                                       sound_asset_root(snd.id),
                                       sound_asset_file_id(snd.id)) != 0) {
                            note_sound_failure(snd.id);
                        }
                    }
                    if (!sfr.action_scripts.empty()) {
                        for (const F3DSymbolAction &act : sfr.action_scripts) {
                            if (!act.executable) continue;
                            if (id >= g_state.avm1_movieclips.size() ||
                                g_state.avm1_movieclips[id].removed) break;
                            F3DFrame::ActionScript script = {};
                            script.flags = 1;
                            script.context_id = (uint16_t)std::min<size_t>(id, 0xFFFF);
                            script.context_frame = (uint16_t)fidx;
                            script.bytecode_ref = &act.bytecode;
                            if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                                return -1;
                        }
                    }
                }
            }
            return 0;
        });
        if (pass_result != 0) return pass_result;
        if (!any_ran) break;
    }

    if (animation_tick) {
        static const std::string kOnEnterFrame("onEnterFrame");
        const size_t clip_count = g_state.avm1_movieclips.size();
        // Flash Player fires enterFrame handlers in reverse creation order
        // (newest instantiated clip first, root last).
        std::vector<size_t> enter_frame_order;
        enter_frame_order.reserve(clip_count);
        v14_for_each_clip_id(clip_count, [&](size_t id) {
            enter_frame_order.push_back(id);
            return 0;
        });
        for (auto it = enter_frame_order.rbegin(); it != enter_frame_order.rend(); ++it) {
            const size_t id = *it;
            if (id >= g_state.avm1_movieclips.size()) continue;
            if (!g_state.avm1_movieclips[id].is_v14_node ||
                g_state.avm1_movieclips[id].removed ||
                g_state.avm1_movieclips[id].kind != 1) {
                continue;
            }
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = (uint32_t)id;
            const auto &src_events = g_state.avm1_movieclips[id].dynamic_events;
            if (!src_events.empty()) {
                std::vector<F3DClipContext::EventScript> events;
                for (const F3DClipContext::EventScript &ev : src_events) {
                    if (ev.executable &&
                        (ev.event_flags & F3D_CLIP_EVENT_ENTER_FRAME))
                        events.push_back(ev);
                }
                if (!events.empty()) {
                    for (const F3DClipContext::EventScript &ev : events) {
                        F3DFrame::ActionScript script = {};
                        script.flags = ev.executable;
                        script.context_id = (uint16_t)std::min<size_t>(id, 0xFFFF);
                        script.context_frame =
                            (uint16_t)g_state.avm1_movieclips[id].current_frame;
                        script.bytecode_ref = &ev.bytecode;
                        if (execute_avm1_action_script(
                                script, NULL, NULL, NULL, &context) != 0) return -1;
                    }
                }
            }
            if (id >= g_state.avm1_movieclips.size() ||
                g_state.avm1_movieclips[id].removed) continue;
            if (!g_state.avm1_movieclips[id].properties.empty()) {
                auto on_ef = g_state.avm1_movieclips[id].properties.find(kOnEnterFrame);
                if (on_ef != g_state.avm1_movieclips[id].properties.end() &&
                    on_ef->second.type == AVM1ValueType::Function) {
                    AVM1Value fn = on_ef->second;
                    if (!avm1_call_value(fn, context, {}, NULL)) return -1;
                }
            }
        }
    }

    if (!g_state.avm1_movieclips.empty() && !g_state.frames.empty()) {
        g_state.current_frame =
            g_state.avm1_movieclips[0].current_frame % (uint32_t)g_state.frames.size();
    }
    return 0;
}

int process_pending_frame()
{
    if (g_state.has_v14_tree) {
        return v14_process_pending_frame();
    }
    if (!g_state.frame_actions_pending) {
        return 0;
    }
    g_state.frame_actions_pending = false;
    const bool run_root_frame_actions = g_state.root_frame_actions_pending;
    const bool animation_tick = g_state.animation_tick_pending;
    g_state.root_frame_actions_pending = false;
    g_state.animation_tick_pending = false;
    const F3DFrame &frame = g_state.frames[g_state.current_frame];
    if (run_root_frame_actions && play_frame_sounds(frame) != 0) {
        return -1;
    }
    for (const F3DFrame::ActiveClip &active : frame.active_clips) {
        if (active.context_id >= g_state.avm1_movieclips.size()) continue;
        AVM1MovieClip &clip = g_state.avm1_movieclips[active.context_id];
        if (run_root_frame_actions) {
            clip.removed = false;
            avm1_index_dynamic_clip(active.context_id);
        }
        if (!g_avm2_vm && clip.playing && !clip.frame_action_pending && clip.total_frames &&
            (animation_tick || g_state.playing)) {
            if (animation_tick && (!g_state.playing || g_state.root_frame_held)) {
                clip.current_frame = (clip.current_frame + 1) % clip.total_frames;
            } else {
                int64_t selected = (int64_t)active.frame_index + clip.timeline_offset;
                selected %= clip.total_frames;
                if (selected < 0) selected += clip.total_frames;
                clip.current_frame = (uint32_t)selected;
            }
        }
        if (!clip.x_override) clip.x = active.local_x;
        if (!clip.y_override) clip.y = active.local_y;
        if (!clip.xscale_override) clip.xscale = active.local_xscale;
        if (!clip.yscale_override) clip.yscale = active.local_yscale;
    }
    for (size_t id = g_state.clip_contexts.size(); id < g_state.avm1_movieclips.size(); ++id) {
        if (!g_state.avm1_movieclips[id].dynamic ||
            g_state.avm1_movieclips[id].removed ||
            !g_state.avm1_movieclips[id].standalone_symbol) continue;
        const bool run_frame_actions = g_state.avm1_movieclips[id].frame_action_pending ||
            (animation_tick && g_state.avm1_movieclips[id].playing);
        if (g_state.avm1_movieclips[id].frame_action_pending) {
            g_state.avm1_movieclips[id].frame_action_pending = false;
        } else if (animation_tick && g_state.avm1_movieclips[id].playing &&
                   g_state.avm1_movieclips[id].total_frames) {
            g_state.avm1_movieclips[id].current_frame =
                (g_state.avm1_movieclips[id].current_frame + 1) %
                g_state.avm1_movieclips[id].total_frames;
        }
        const uint16_t character_id = g_state.avm1_movieclips[id].character_id;
        const F3DSymbol *symbol = find_symbol(character_id);
        if (!symbol || symbol->frames.empty()) continue;
        const uint16_t context_id = (uint16_t)id;
        AVM1Value context = {};
        context.type = AVM1ValueType::MovieClip;
        context.object_id = (uint32_t)id;
        if (!g_state.avm1_movieclips[id].initialize_event_fired) {
            g_state.avm1_movieclips[id].initialize_event_fired = true;
            for (const F3DSymbolAction &action : symbol->init_actions) {
                if (!action.executable) continue;
                F3DFrame::ActionScript script = {};
                script.flags = 1;
                script.context_id = context_id;
                script.context_frame = (uint16_t)g_state.avm1_movieclips[id].current_frame;
                script.bytecode_ref = &action.bytecode;
                if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                    return -1;
            }
        }
        if (run_frame_actions) {
            const std::vector<F3DSymbolAction> &actions =
                symbol->frames[g_state.avm1_movieclips[id].current_frame %
                               symbol->frames.size()].action_scripts;
            for (const F3DSymbolAction &action : actions) {
                if (!action.executable) continue;
                F3DFrame::ActionScript script = {};
                script.flags = 1;
                script.context_id = context_id;
                script.context_frame = (uint16_t)g_state.avm1_movieclips[id].current_frame;
                script.bytecode_ref = &action.bytecode;
                if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                    return -1;
            }
        }
    }
    for (size_t id = g_state.clip_contexts.size(); id < g_state.avm1_movieclips.size(); ++id) {
        AVM1MovieClip &clip = g_state.avm1_movieclips[id];
        if (!clip.dynamic || clip.removed || clip.standalone_symbol) continue;
        if (!clip.frame_action_pending && !(animation_tick && clip.playing)) continue;
        clip.frame_action_pending = false;
        if (clip.source_context_id == 0 || clip.source_context_id >= g_state.clip_contexts.size()) continue;
        std::vector<F3DFrame::ActionScript> scripts;
        for (const F3DFrame &candidate_frame : g_state.frames) {
            for (const F3DFrame::ActionScript &source_script : candidate_frame.action_scripts) {
                if (source_script.context_id != clip.source_context_id ||
                    source_script.context_frame != clip.current_frame ||
                    !(source_script.flags & 0x01)) continue;
                F3DFrame::ActionScript script = {};
                script.flags = source_script.flags;
                script.context_id = (uint16_t)id;
                script.context_frame = source_script.context_frame;
                script.event_flags = source_script.event_flags;
                script.key_code = source_script.key_code;
                script.bytecode_ref = &source_script.bytecode;
                scripts.push_back(std::move(script));
            }
        }
        AVM1Value context = {};
        context.type = AVM1ValueType::MovieClip;
        context.object_id = (uint32_t)id;
        for (const F3DFrame::ActionScript &script : scripts) {
            if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                return -1;
        }
    }
    auto fire_clip_event = [&](uint16_t context_id, uint32_t event_mask) -> int {
        if (context_id >= g_state.avm1_movieclips.size()) return 0;
        const uint16_t frame_index = static_cast<uint16_t>(
            g_state.avm1_movieclips[context_id].current_frame);
        const auto &src_events = context_id < g_state.clip_contexts.size()
            ? g_state.clip_contexts[context_id].event_scripts
            : g_state.avm1_movieclips[context_id].dynamic_events;
        std::vector<F3DClipContext::EventScript> events;
        for (const F3DClipContext::EventScript &event : src_events) {
            if (event.executable && (event.event_flags & event_mask))
                events.push_back(event);
        }
        for (const F3DClipContext::EventScript &event : events) {
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = context_id;
            F3DFrame::ActionScript script = {};
            script.flags = event.executable;
            script.context_id = context_id;
            script.context_frame = frame_index;
            script.bytecode_ref = &event.bytecode;
            if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0) return -1;
        }
        return 0;
    };
    for (uint16_t context_id = 1; context_id < g_state.avm1_movieclips.size(); ++context_id) {
        AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
        if (clip.was_active &&
            std::find(frame.active_contexts.begin(), frame.active_contexts.end(), context_id) ==
                frame.active_contexts.end()) {
            if (fire_clip_event(context_id, 0x00000020) != 0) return -1;
            clip.was_active = false;
        }
    }
    for (uint16_t context_id : frame.active_contexts) {
        if (context_id == 0 || context_id >= g_state.clip_contexts.size() ||
            context_id >= g_state.avm1_movieclips.size()) continue;
        AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
        if (!clip.initialize_event_fired) {
            if (fire_clip_event(context_id, F3D_CLIP_EVENT_INITIALIZE) != 0) return -1;
            if (fire_clip_event(context_id, F3D_CLIP_EVENT_CONSTRUCT) != 0) return -1;
            clip.initialize_event_fired = true;
        }
        clip.was_active = true;
        for (const F3DClipContext::EventScript &event : g_state.clip_contexts[context_id].event_scripts) {
            bool fire = false;
            if (!event.executable) continue;
            if ((event.event_flags & F3D_CLIP_EVENT_LOAD) && !clip.load_event_fired) {
                fire = true;
                clip.load_event_fired = true;
            }
            if (event.event_flags & F3D_CLIP_EVENT_ENTER_FRAME) fire = true;
            if (!fire) continue;
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = context_id;
            F3DFrame::ActionScript script = {};
            script.flags = event.executable;
            script.context_id = context_id;
            script.context_frame = static_cast<uint16_t>(clip.current_frame);
            script.bytecode_ref = &event.bytecode;
            if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0) return -1;
        }
    }
    for (size_t id = g_state.clip_contexts.size(); id < g_state.avm1_movieclips.size(); ++id) {
        if (id > 0xFFFF || !g_state.avm1_movieclips[id].dynamic ||
            g_state.avm1_movieclips[id].removed) continue;
        const uint16_t context_id = (uint16_t)id;
        std::vector<F3DClipContext::EventScript> events;
        for (const F3DClipContext::EventScript &event :
             g_state.avm1_movieclips[id].dynamic_events) {
            if (!event.executable ||
                !(event.event_flags &
                  (F3D_CLIP_EVENT_LOAD | F3D_CLIP_EVENT_ENTER_FRAME))) continue;
            events.push_back(event);
        }
        if (!g_state.avm1_movieclips[id].initialize_event_fired) {
            g_state.avm1_movieclips[id].initialize_event_fired = true;
            if (fire_clip_event(context_id, F3D_CLIP_EVENT_INITIALIZE) != 0) return -1;
            if (fire_clip_event(context_id, F3D_CLIP_EVENT_CONSTRUCT) != 0) return -1;
        }
        for (const F3DClipContext::EventScript &event : events) {
            bool fire = false;
            if ((event.event_flags & F3D_CLIP_EVENT_LOAD) &&
                !g_state.avm1_movieclips[id].load_event_fired) {
                fire = true;
                g_state.avm1_movieclips[id].load_event_fired = true;
            }
            if (event.event_flags & F3D_CLIP_EVENT_ENTER_FRAME) fire = true;
            if (fire && fire_clip_event(context_id,
                event.event_flags & (F3D_CLIP_EVENT_LOAD |
                                     F3D_CLIP_EVENT_ENTER_FRAME)) != 0) return -1;
        }
    }
    for (const F3DFrame::ActionScript &script : frame.action_scripts) {
        if (!run_root_frame_actions) break;
        if ((script.flags & 0x01) == 0) {
            continue;
        }
        if (script.context_id >= g_state.avm1_movieclips.size()) {
            set_error("Contexte MovieClip AVM1 absent");
            return -1;
        }
        if (script.context_id != 0) continue;
        AVM1Value context = {};
        context.type = AVM1ValueType::MovieClip;
        context.object_id = script.context_id;
        if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0) {
            return -1;
        }
    }
    for (uint16_t context_id : frame.active_contexts) {
        if (context_id == 0 || context_id >= g_state.avm1_movieclips.size()) continue;
        AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
        if (!clip.frame_action_pending && !animation_tick) continue;
        clip.frame_action_pending = false;
        for (const F3DFrame &candidate_frame : g_state.frames) {
            bool candidate_matches = false;
            for (const F3DFrame::ActionScript &script : candidate_frame.action_scripts) {
                if (script.context_id == context_id &&
                    script.context_frame == clip.current_frame && (script.flags & 0x01)) {
                    candidate_matches = true;
                    break;
                }
            }
            if (!candidate_matches) continue;
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = context_id;
            for (const F3DFrame::ActionScript &script : candidate_frame.action_scripts) {
                if (script.context_id != context_id ||
                    script.context_frame != clip.current_frame || !(script.flags & 0x01)) continue;
                if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                    return -1;
            }
            break;
        }
    }
    return 0;
}

int dispatch_clip_events(uint32_t event_mask, const std::vector<uint16_t> *only_contexts,
                         bool require_pointer_hit, bool save_pressed_contexts = false,
                         uint8_t key_code = 0, bool require_pointer_miss = false)
{
    if (g_state.frames.empty() || g_state.current_frame >= g_state.frames.size()) return 0;
    const F3DFrame &frame = g_state.frames[g_state.current_frame];
    std::vector<uint16_t> hit_contexts;
    for (uint16_t context_id : frame.active_contexts) {
        if (context_id == 0 || context_id >= g_state.clip_contexts.size() ||
            context_id >= g_state.avm1_movieclips.size()) continue;
        if (only_contexts && std::find(only_contexts->begin(), only_contexts->end(),
                                       context_id) == only_contexts->end()) continue;
        double left, top, right, bottom;
        bool hit = avm1_movieclip_bounds(context_id, &left, &top, &right, &bottom) &&
            g_state.input.pointer_x >= left && g_state.input.pointer_x <= right &&
            g_state.input.pointer_y >= top && g_state.input.pointer_y <= bottom;
        if (require_pointer_hit && !hit) continue;
        if (require_pointer_miss && hit) continue;
        if (save_pressed_contexts && hit &&
            std::find(hit_contexts.begin(), hit_contexts.end(), context_id) == hit_contexts.end()) {
            hit_contexts.push_back(context_id);
        }
        for (const F3DClipContext::EventScript &event : g_state.clip_contexts[context_id].event_scripts) {
            if (!event.executable || !(event.event_flags & event_mask)) continue;
            if ((event.event_flags & F3D_CLIP_EVENT_KEY_PRESS) &&
                (!key_code || event.key_code != key_code)) continue;
            if (key_code && (event.event_flags &
                (F3D_CLIP_EVENT_KEY_DOWN | F3D_CLIP_EVENT_KEY_UP |
                 F3D_CLIP_EVENT_KEY_PRESS))) {
                f3d_platform_learn_key(key_code);
            }
            if (hit && !save_pressed_contexts &&
                std::find(hit_contexts.begin(), hit_contexts.end(), context_id) == hit_contexts.end())
                hit_contexts.push_back(context_id);
            F3DFrame::ActionScript script = {};
            script.flags = event.executable;
            script.context_id = context_id;
            script.context_frame = static_cast<uint16_t>(g_state.avm1_movieclips[context_id].current_frame);
            script.bytecode_ref = &event.bytecode;
            AVM1Value context = {};
            context.type = AVM1ValueType::MovieClip;
            context.object_id = context_id;
            if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0) return -1;
        }
    }
    if (save_pressed_contexts) g_state.pressed_clip_contexts = std::move(hit_contexts);
    return 0;
}

std::vector<uint16_t> pointer_hit_contexts()
{
    std::vector<uint16_t> hits;
    if (g_state.frames.empty() || g_state.current_frame >= g_state.frames.size()) return hits;
    const F3DFrame &frame = g_state.frames[g_state.current_frame];
    for (uint16_t context_id : frame.active_contexts) {
        if (context_id == 0 || context_id >= g_state.clip_contexts.size() ||
            context_id >= g_state.avm1_movieclips.size()) continue;
        double left, top, right, bottom;
        if (avm1_movieclip_bounds(context_id, &left, &top, &right, &bottom) &&
            g_state.input.pointer_x >= left && g_state.input.pointer_x <= right &&
            g_state.input.pointer_y >= top && g_state.input.pointer_y <= bottom) {
            hits.push_back(context_id);
        }
    }
    return hits;
}

} // namespace

extern "C" int f3d_load_ini(const char *path, F3DConfig *config)
{
    if (!path || !config) {
        set_error("f3d_load_ini reçoit un argument nul");
        return -1;
    }
    std::vector<char> io_buffer(256 * 1024);
    FILE *file = open_required(path, "rb");
    if (!file) {
        return -1;
    }
    setvbuf(file, io_buffer.data(), _IOFBF, io_buffer.size());

    F3DConfig parsed = {};
    parsed.screen_width = 400;
    parsed.screen_height = 240;
    parsed.frame_rate = 30.0f;
    parsed.cursor_mode = F3D_CURSOR_DPAD;
    const uint8_t default_key_codes[F3D_KEYMAP_COUNT] = {
        13, 27, 32, 8, 0, 0, 13, 16, 38, 40, 37, 39,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    memcpy(parsed.key_codes, default_key_codes, sizeof(default_key_codes));
    snprintf(parsed.game_id, sizeof(parsed.game_id), "%s", "default");

    char section[32] = {};
    char line[256];
    unsigned line_number = 0;
    while (fgets(line, sizeof(line), file)) {
        ++line_number;
        char *entry = trim(line);
        if (!*entry || *entry == ';' || *entry == '#') {
            continue;
        }
        size_t length = strlen(entry);
        if (entry[0] == '[' && length > 2 && entry[length - 1] == ']') {
            entry[length - 1] = '\0';
            snprintf(section, sizeof(section), "%s", trim(entry + 1));
            continue;
        }
        char *separator = strchr(entry, '=');
        if (!separator) {
            fclose(file);
            char message[128];
            snprintf(message, sizeof(message), "game.ini : ligne %u invalide", line_number);
            set_error(message);
            return -1;
        }
        *separator = '\0';
        char *key = trim(entry);
        char *value = trim(separator + 1);
        int number = 0;
        if (strcmp(section, "display") == 0) {
            if (strcmp(key, "width") == 0) {
                if (!parse_integer(value, 1, 4096, &number)) {
                    fclose(file);
                    set_error("game.ini : valeur display.width invalide");
                    return -1;
                }
                parsed.screen_width = number;
            } else if (strcmp(key, "height") == 0) {
                if (!parse_integer(value, 1, 4096, &number)) {
                    fclose(file);
                    set_error("game.ini : valeur display.height invalide");
                    return -1;
                }
                parsed.screen_height = number;
            } else if (strcmp(key, "fps") == 0) {
                if (!parse_integer(value, 1, 120, &number)) {
                    fclose(file);
                    set_error("game.ini : valeur display.fps invalide");
                    return -1;
                }
                parsed.frame_rate = (float)number;
            } else if (strcmp(key, "screen") == 0) {
                if (strcmp(value, "top") == 0) {
                    parsed.use_bottom_screen = 0;
                } else if (strcmp(value, "bottom") == 0) {
                    parsed.use_bottom_screen = 1;
                } else {
                    fclose(file);
                    set_error("game.ini : display.screen doit être top ou bottom");
                    return -1;
                }
            }
        } else if (strcmp(section, "input") == 0 && strcmp(key, "cursor") == 0) {
            if (strcmp(value, "touch") == 0) {
                parsed.cursor_mode = F3D_CURSOR_TOUCH;
            } else if (strcmp(value, "stick") == 0) {
                parsed.cursor_mode = F3D_CURSOR_STICK;
            } else if (strcmp(value, "dpad") == 0) {
                parsed.cursor_mode = F3D_CURSOR_DPAD;
            } else {
                fclose(file);
                set_error("game.ini : input.cursor invalide");
                return -1;
            }
        } else if (strcmp(section, "keys") == 0) {
            int control = parse_key_map_control(key);
            uint8_t key_code = 0;
            if (control < 0 || !parse_flash_key_code(value, &key_code)) {
                fclose(file);
                set_error("game.ini : mappage de touche invalide");
                return -1;
            }
            parsed.key_codes[control] = key_code;
        } else if (strcmp(section, "game") == 0 && strcmp(key, "id") == 0) {
            if (!*value || strlen(value) >= sizeof(parsed.game_id)) {
                fclose(file);
                set_error("game.ini : game.id invalide");
                return -1;
            }
            for (const char *character = value; *character; ++character) {
                if (!(isalnum((unsigned char)*character) || *character == '_' ||
                      *character == '-')) {
                    fclose(file);
                    set_error("game.ini : game.id contient un caractère interdit");
                    return -1;
                }
            }
            snprintf(parsed.game_id, sizeof(parsed.game_id), "%s", value);
        }
    }
    if (ferror(file)) {
        fclose(file);
        set_error("Erreur de lecture de game.ini");
        return -1;
    }
    fclose(file);
    char user_ini_path[256];
    const int user_ini_status =
        f3d_platform_user_ini_path(&parsed, user_ini_path, sizeof(user_ini_path));
    if (user_ini_status < 0) {
        set_error("Impossible de déterminer le chemin du game.ini utilisateur");
        return -1;
    }
    if (user_ini_status == 0) {
        errno = 0;
        FILE *user_ini = fopen(user_ini_path, "rb");
        if (!user_ini && errno != ENOENT) {
            set_error("Impossible de lire le game.ini utilisateur");
            return -1;
        }
        if (user_ini) {
            std::vector<char> user_buffer(64 * 1024);
            setvbuf(user_ini, user_buffer.data(), _IOFBF, user_buffer.size());
            char user_section[32] = {};
            unsigned user_line_number = 0;
            while (fgets(line, sizeof(line), user_ini)) {
                ++user_line_number;
                char *entry = trim(line);
                if (!*entry || *entry == ';' || *entry == '#') continue;
                const size_t length = strlen(entry);
                if (entry[0] == '[' && length > 2 && entry[length - 1] == ']') {
                    entry[length - 1] = '\0';
                    snprintf(user_section, sizeof(user_section), "%s", trim(entry + 1));
                    continue;
                }
                char *separator = strchr(entry, '=');
                if (!separator) {
                    fclose(user_ini);
                    char message[128];
                    snprintf(message, sizeof(message),
                             "game.ini utilisateur : ligne %u invalide", user_line_number);
                    set_error(message);
                    return -1;
                }
                *separator = '\0';
                char *key = trim(entry);
                char *value = trim(separator + 1);
                if (strcmp(user_section, "keys") == 0) {
                    const int control = parse_key_map_control(key);
                    uint8_t key_code = 0;
                    if (control < 0 || !parse_flash_key_code(value, &key_code)) {
                        fclose(user_ini);
                        set_error("game.ini utilisateur : mappage de touche invalide");
                        return -1;
                    }
                    parsed.key_codes[control] = key_code;
                } else if (strcmp(user_section, "input") == 0 &&
                           strcmp(key, "cursor") == 0) {
                    if (strcmp(value, "touch") == 0) {
                        parsed.cursor_mode = F3D_CURSOR_TOUCH;
                    } else if (strcmp(value, "stick") == 0) {
                        parsed.cursor_mode = F3D_CURSOR_STICK;
                    } else if (strcmp(value, "dpad") == 0) {
                        parsed.cursor_mode = F3D_CURSOR_DPAD;
                    } else {
                        fclose(user_ini);
                        set_error("game.ini utilisateur : input.cursor invalide");
                        return -1;
                    }
                }
            }
            if (ferror(user_ini)) {
                fclose(user_ini);
                set_error("Erreur de lecture du game.ini utilisateur");
                return -1;
            }
            fclose(user_ini);
        }
    }
    *config = parsed;
    g_last_error[0] = '\0';
    return 0;
}

static int init_impl(const F3DConfig *config)
{
    if (!config || config->screen_width <= 0 || config->screen_height <= 0 ||
        config->frame_rate <= 0 || config->frame_rate > 120 ||
        !valid_game_id(config->game_id)) {
        set_error("Configuration Flash3DS invalide");
        return -1;
    }
    if (f3d_platform_init(config) != 0) {
        f3d_platform_shutdown();
        set_error("Impossible d'initialiser les backends audio/graphique");
        return -1;
    }
    g_state.config = *config;
    g_state.initialized = true;
    g_state.frame_actions_pending = false;
    memset(&g_state.input, 0, sizeof(g_state.input));
    g_last_error[0] = '\0';
    return 0;
}

static int load_movie_impl(const char *path)
{
    if (!g_state.initialized || !path) {
        set_error("f3d_init doit réussir avant f3d_load_movie");
        return -1;
    }
    f3d_platform_debug_log("SWF", path);
    std::vector<char> io_buffer(256 * 1024);
    FILE *file = open_required(path, "rb");
    if (!file) {
        return -1;
    }
    setvbuf(file, io_buffer.data(), _IOFBF, io_buffer.size());

    uint8_t header[4] = {};
    uint16_t version = 0, width = 0, height = 0, fps_numerator = 0, fps_denominator = 0;
    uint32_t frame_count = 0;
    bool valid = read_exact(file, header, sizeof(header)) &&
                 read_u16(file, &version) && read_u16(file, &width) &&
                 read_u16(file, &height) && read_u16(file, &fps_numerator) &&
                 read_u16(file, &fps_denominator) && read_u32(file, &frame_count);
    if (!valid || memcmp(header, "F3DT", 4) != 0 ||
        (version < 1 || version > 19) ||
        width == 0 || height == 0 || fps_numerator == 0 || fps_denominator == 0) {
        fclose(file);
        set_error("En-tête timeline.bin invalide ou non supporté");
        return -1;
    }
    if (frame_count == 0 || frame_count > kMaxFrames) {
        fclose(file);
        set_error("Nombre de frames timeline.bin hors limites (maximum : 100000)");
        return -1;
    }
    uint8_t source_swf_version = 10;
    if (version >= 15 &&
        (!read_exact(file, &source_swf_version, sizeof(source_swf_version)) ||
         source_swf_version == 0)) {
        fclose(file);
        set_error("Version SWF source absente ou invalide dans timeline.bin");
        return -1;
    }
    float movie_frame_rate = (float)fps_numerator / fps_denominator;
    if (movie_frame_rate <= 0.0f || movie_frame_rate > 120.0f) {
        fclose(file);
        set_error("Fréquence de timeline.bin hors limites (1 à 120 fps)");
        return -1;
    }
    long data_start = ftell(file);
    if (data_start < 0 || fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_error("Impossible de vérifier la taille de timeline.bin");
        return -1;
    }
    long file_size = ftell(file);
    if (file_size < data_start || (uint32_t)(file_size - data_start) > kMaxTimelineBytes ||
        fseek(file, data_start, SEEK_SET) != 0) {
        fclose(file);
        set_error("timeline.bin dépasse la taille maximale (64 Mio)");
        return -1;
    }

    std::vector<F3DClipContext> clip_contexts;
    if (version >= 6) {
        uint16_t context_count = 0;
        if (!read_u16(file, &context_count) || context_count == 0) {
            fclose(file);
            set_error("Table de contextes MovieClip invalide");
            return -1;
        }
        clip_contexts.resize(context_count);
        for (uint16_t context_id = 0; context_id < context_count; ++context_id) {
            F3DClipContext &context = clip_contexts[context_id];
            if (!read_u16(file, &context.parent_id) ||
                !read_u16(file, &context.character_id) ||
                !read_u16(file, &context.depth) ||
                !read_u32(file, &context.frame_count) || context.frame_count == 0 ||
                context.parent_id >= context_count ||
                (context_id == 0 && context.parent_id != 0) ||
                (context_id != 0 && context.parent_id >= context_id)) {
                fclose(file);
                set_error("Entrée de contexte MovieClip invalide");
                return -1;
            }
            uint16_t label_count = 0;
            if (!read_u16(file, &label_count)) {
                fclose(file);
                set_error("Liste de labels MovieClip tronquée");
                return -1;
            }
            for (uint16_t label_index = 0; label_index < label_count; ++label_index) {
                uint32_t label_frame = 0;
                uint16_t label_size = 0;
                if (!read_u32(file, &label_frame) || !read_u16(file, &label_size) ||
                    label_frame >= context.frame_count || label_size > 4096) {
                    fclose(file);
                    set_error("Label MovieClip invalide");
                    return -1;
                }
                F3DClipLabel &label = context.labels.emplace_back();
                label.frame = label_frame;
                label.name.resize(label_size);
                if (!read_exact(file, label.name.data(), label_size)) {
                    fclose(file);
                    set_error("Label MovieClip tronqué");
                    return -1;
                }
            }
            uint16_t name_size = 0;
            if (!read_u16(file, &name_size) || name_size > 4096) {
                fclose(file);
                set_error("Nom d'instance MovieClip invalide");
                return -1;
            }
            context.name.resize(name_size);
            if (!read_exact(file, context.name.data(), name_size)) {
                fclose(file);
                set_error("Nom d'instance MovieClip tronqué");
                return -1;
            }
            if (version >= 8) {
                uint16_t event_count = 0;
                if (!read_u16(file, &event_count)) {
                    fclose(file);
                    set_error("Liste ClipActions tronquée dans timeline.bin");
                    return -1;
                }
                for (uint16_t event_index = 0; event_index < event_count; ++event_index) {
                    F3DClipContext::EventScript &event = context.event_scripts.emplace_back();
                    uint32_t bytecode_size = 0;
                    if (!read_exact(file, &event.executable, sizeof(event.executable)) ||
                        !read_u32(file, &event.event_flags) ||
                        !read_exact(file, &event.key_code, sizeof(event.key_code)) ||
                        !read_u32(file, &bytecode_size) || event.executable > 1 ||
                        event.event_flags == 0 || bytecode_size > kMaxActionScriptBytes) {
                        fclose(file);
                        set_error("Entrée ClipAction invalide dans timeline.bin");
                        return -1;
                    }
                    event.bytecode.resize(bytecode_size);
                    if (!read_exact(file, event.bytecode.data(), bytecode_size)) {
                        fclose(file);
                        set_error("Bytecode ClipAction tronqué dans timeline.bin");
                        return -1;
                    }
                }
            }
        }
    } else {
        clip_contexts.push_back({0, 0, 0, frame_count, {}, {}, "", {}});
    }
    std::vector<F3DLinkage> symbol_linkages;
    if (version >= 11) {
        uint16_t linkage_count = 0;
        if (!read_u16(file, &linkage_count)) {
            fclose(file);
            set_error("Table de liaisons SWF tronquée");
            return -1;
        }
        for (uint16_t i = 0; i < linkage_count; ++i) {
            F3DLinkage &linkage = symbol_linkages.emplace_back();
            uint16_t name_size = 0;
            if (!read_u16(file, &linkage.character_id) || !linkage.character_id ||
                !read_u16(file, &name_size) || !name_size || name_size > 4096) {
                fclose(file);
                set_error("Liaison de symbole SWF invalide");
                return -1;
            }
            linkage.name.resize(name_size);
            if (!read_exact(file, linkage.name.data(), name_size)) {
                fclose(file);
                set_error("Nom de liaison SWF tronqué");
                return -1;
            }
        }
    }
    std::vector<F3DSymbol> symbols;
    if (version >= 12) {
        uint16_t symbol_count = 0;
        if (!read_u16(file, &symbol_count)) {
            fclose(file);
            set_error("Table de symboles autonomes tronquée");
            return -1;
        }
        size_t total_symbol_rectangles = 0;
        for (uint16_t symbol_index = 0; symbol_index < symbol_count; ++symbol_index) {
            F3DSymbol &symbol = symbols.emplace_back();
            uint16_t symbol_frame_count = 0;
            if (!read_u16(file, &symbol.character_id) || !symbol.character_id ||
                !read_u16(file, &symbol_frame_count) || !symbol_frame_count ||
                std::any_of(symbols.begin(), symbols.end() - 1,
                    [&](const F3DSymbol &other) {
                        return other.character_id == symbol.character_id;
                    })) {
                fclose(file);
                set_error("Définition de symbole autonome invalide");
                return -1;
            }
            symbol.frames.resize(symbol_frame_count);
            uint16_t init_action_count = 0;
            if (!read_u16(file, &init_action_count)) {
                fclose(file);
                set_error("Actions d'initialisation du symbole tronquées");
                return -1;
            }
            for (uint16_t action_index = 0; action_index < init_action_count; ++action_index) {
                F3DSymbolAction &action = symbol.init_actions.emplace_back();
                uint32_t bytecode_size = 0;
                if (!read_exact(file, &action.executable, sizeof(action.executable)) ||
                    !read_u32(file, &bytecode_size) || action.executable > 1 ||
                    bytecode_size > kMaxActionScriptBytes) {
                    fclose(file);
                    set_error("DoInitAction de symbole invalide");
                    return -1;
                }
                action.bytecode.resize(bytecode_size);
                if (!read_exact(file, action.bytecode.data(), bytecode_size)) {
                    fclose(file);
                    set_error("DoInitAction de symbole tronqué");
                    return -1;
                }
            }
            for (F3DSymbolFrame &symbol_frame : symbol.frames) {
                uint16_t rectangle_count = 0;
                if (!read_u16(file, &rectangle_count) || rectangle_count > kMaxObjectsPerFrame ||
                    total_symbol_rectangles + rectangle_count > 3000000) {
                    fclose(file);
                    set_error("Nombre d'objets dans le symbole invalide");
                    return -1;
                }
                if (total_symbol_rectangles <= 300000 &&
                    total_symbol_rectangles + rectangle_count > 300000) {
                    fprintf(stderr,
                            "Flash3DS: avertissement, ce film depasse 300 000 objets de symbole (risque memoire sur Old 3DS).\n");
                }
                total_symbol_rectangles += rectangle_count;
                symbol_frame.rectangles.reserve(rectangle_count);
                for (uint16_t rectangle_index = 0; rectangle_index < rectangle_count;
                     ++rectangle_index) {
                    F3DRect rect = {};
                    if (!read_u16(file, &rect.depth) ||
                        !read_i32(file, &rect.x) || !read_i32(file, &rect.y) ||
                        !read_i32(file, &rect.width) || !read_i32(file, &rect.height) ||
                        !read_u32(file, &rect.color) ||
                        !read_u16(file, &rect.context_id) ||
                        !read_exact(file, &rect.is_bitmap, sizeof(rect.is_bitmap)) ||
                        !read_exact(file, &rect.bitmap_format, sizeof(rect.bitmap_format)) ||
                        !read_u16(file, &rect.bitmap_id) || rect.context_id != 0 ||
                        rect.width <= 0 || rect.height <= 0 || rect.is_bitmap > 1 ||
                        (rect.is_bitmap && rect.bitmap_id == 0) ||
                        (!rect.is_bitmap && rect.bitmap_id != 0) || rect.bitmap_format > 1) {
                        fclose(file);
                        set_error("Objet de symbole autonome invalide");
                        return -1;
                    }
                    symbol_frame.rectangles.push_back(rect);
                }
                uint16_t action_count = 0;
                if (!read_u16(file, &action_count) || action_count > kMaxActionsPerFrame) {
                    fclose(file);
                    set_error("Actions de frame de symbole invalides");
                    return -1;
                }
                for (uint16_t action_index = 0; action_index < action_count; ++action_index) {
                    F3DSymbolAction &action = symbol_frame.action_scripts.emplace_back();
                    uint32_t bytecode_size = 0;
                    if (!read_exact(file, &action.executable, sizeof(action.executable)) ||
                        !read_u32(file, &bytecode_size) || action.executable > 1 ||
                        bytecode_size > kMaxActionScriptBytes) {
                        fclose(file);
                        set_error("DoAction de symbole invalide");
                        return -1;
                    }
                    action.bytecode.resize(bytecode_size);
                    if (!read_exact(file, action.bytecode.data(), bytecode_size)) {
                        fclose(file);
                        set_error("DoAction de symbole tronqué");
                        return -1;
                    }
                }
            }
        }
    }
    std::vector<F3DFrame> frames;
    frames.resize(frame_count);
    for (uint32_t frame_index = 0; frame_index < frame_count; ++frame_index) {
        uint16_t object_count;
        F3DFrame &frame = frames[frame_index];
        frame.background_color = 0x000000FF;
        if ((version >= 2 && !read_u32(file, &frame.background_color))) {
            fclose(file);
            set_error("Frame timeline.bin invalide");
            return -1;
        }
        uint16_t sound_count = 0;
        if (version >= 3 &&
            (!read_u16(file, &sound_count) || sound_count > kMaxSoundsPerFrame)) {
            fclose(file);
            set_error("Liste de sons timeline.bin invalide");
            return -1;
        }
        frame.sounds.reserve(sound_count);
        for (uint16_t sound_index = 0; sound_index < sound_count; ++sound_index) {
            F3DFrame::SoundEvent event = {0, 0, 1};
            if (!read_u16(file, &event.id) ||
                (version >= 13 && (!read_exact(file, &event.flags, 1) ||
                                   !read_u16(file, &event.loops)))) {
                fclose(file);
                set_error("Identifiant de son tronqué dans timeline.bin");
                return -1;
            }
            if (event.loops == 0) event.loops = 1;
            frame.sounds.push_back(event);
        }
        uint16_t action_count = 0;
        if (version >= 4 &&
            (!read_u16(file, &action_count) || action_count > kMaxActionsPerFrame)) {
            fclose(file);
            set_error("Liste d'actions timeline.bin invalide");
            return -1;
        }
        frame.action_scripts.reserve(action_count);
        for (uint16_t action_index = 0; action_index < action_count; ++action_index) {
            F3DFrame::ActionScript &script = frame.action_scripts.emplace_back();
            uint32_t bytecode_size = 0;
            script.context_id = 0;
            script.context_frame = 0;
            if (!read_exact(file, &script.flags, sizeof(script.flags)) ||
                (version >= 6 && (!read_u16(file, &script.context_id) ||
                                  !read_u16(file, &script.context_frame))) ||
                !read_u32(file, &bytecode_size) ||
                (script.flags & ~0x01) != 0 ||
                script.context_id >= clip_contexts.size() ||
                script.context_frame >= clip_contexts[script.context_id].frame_count ||
                bytecode_size > kMaxActionScriptBytes) {
                fclose(file);
                set_error("Bloc d'actions timeline.bin invalide");
                return -1;
            }
            script.event_flags = 0;
            script.key_code = 0;
            if (version == 7 && (!read_u32(file, &script.event_flags) ||
                !read_exact(file, &script.key_code, sizeof(script.key_code)))) {
                fclose(file);
                set_error("Indicateurs ClipActions tronqués dans timeline.bin");
                return -1;
            }
            script.bytecode.resize(bytecode_size);
            if (!read_exact(file, script.bytecode.data(), bytecode_size)) {
                fclose(file);
                set_error("Bloc d'actions tronqué dans timeline.bin");
                return -1;
            }
        }
        if (version >= 5) {
            uint16_t label_count = 0;
            if (!read_u16(file, &label_count) || label_count > 255) {
                fclose(file);
                set_error("Liste de labels timeline.bin invalide");
                return -1;
            }
            for (uint16_t label_index = 0; label_index < label_count; ++label_index) {
                uint16_t label_size = 0;
                if (!read_u16(file, &label_size) || label_size > 4096) {
                    fclose(file);
                    set_error("Label timeline.bin invalide");
                    return -1;
                }
                std::string label(label_size, '\0');
                if (!read_exact(file, label.data(), label_size)) {
                    fclose(file);
                    set_error("Label tronqué dans timeline.bin");
                    return -1;
                }
                frame.labels.push_back(std::move(label));
            }
        }
        if (version >= 6) {
            uint16_t active_count = 0;
            if (!read_u16(file, &active_count) || active_count >= clip_contexts.size()) {
                fclose(file);
                set_error("Liste des clips actifs invalide");
                return -1;
            }
            for (uint16_t active_index = 0; active_index < active_count; ++active_index) {
                F3DFrame::ActiveClip active = {};
                float values[8] = {};
                if (!read_u16(file, &active.context_id) || active.context_id == 0 ||
                    active.context_id >= clip_contexts.size() ||
                    !read_exact(file, values, sizeof(values)) ||
                    !std::all_of(values, values + 8, [](float value) {
                        return isfinite(value) && fabs(value) <= 10000000.0f;
                    }) ||
                    std::find(frame.active_contexts.begin(), frame.active_contexts.end(),
                              active.context_id) != frame.active_contexts.end()) {
                    fclose(file);
                    set_error("Transformation du clip actif invalide");
                    return -1;
                }
                active.origin_x = values[0];
                active.origin_y = values[1];
                active.local_x = values[2];
                active.local_y = values[3];
                active.local_xscale = values[4];
                active.local_yscale = values[5];
                active.parent_xscale = values[6];
                active.parent_yscale = values[7];
                active.frame_index = 0;
                if (version >= 10 &&
                    (!read_u32(file, &active.frame_index) ||
                     active.frame_index >= clip_contexts[active.context_id].frame_count)) {
                    fclose(file);
                    set_error("Frame du clip actif invalide");
                    return -1;
                }
                frame.active_contexts.push_back(active.context_id);
                frame.active_clips.push_back(active);
            }
        }
        if (!read_u16(file, &object_count) || object_count > kMaxObjectsPerFrame) {
            fclose(file);
            set_error("Frame timeline.bin invalide");
            return -1;
        }
        frame.rectangles.reserve(object_count);
        for (uint16_t object_index = 0; object_index < object_count; ++object_index) {
            uint16_t depth;
            F3DRect rect;
            rect.context_id = 0;
            rect.depth = 0;
            rect.is_bitmap = 0;
            rect.bitmap_format = 0;
            rect.bitmap_id = 0;
            if (!read_u16(file, &depth) ||
                !read_i32(file, &rect.x) || !read_i32(file, &rect.y) ||
                !read_i32(file, &rect.width) || !read_i32(file, &rect.height) ||
                !read_u32(file, &rect.color) ||
                (version >= 6 && !read_u16(file, &rect.context_id)) ||
                (version >= 9 && (!read_exact(file, &rect.is_bitmap, sizeof(rect.is_bitmap)) ||
                                  !read_exact(file, &rect.bitmap_format, sizeof(rect.bitmap_format)) ||
                                  !read_u16(file, &rect.bitmap_id))) ||
                rect.context_id >= clip_contexts.size() || rect.width <= 0 || rect.height <= 0 ||
                rect.is_bitmap > 1 || (rect.is_bitmap && rect.bitmap_id == 0) ||
                (rect.is_bitmap && rect.bitmap_format > 1) ||
                (version >= 6 && rect.context_id != 0 &&
                 std::find(frame.active_contexts.begin(), frame.active_contexts.end(),
                           rect.context_id) == frame.active_contexts.end())) {
                fclose(file);
                set_error("Objet timeline.bin invalide");
                return -1;
            }
            rect.depth = depth;
            frame.rectangles.push_back(rect);
        }
    }
    std::unordered_map<uint16_t, F3DGraphicDef> v14_graphics;
    std::unordered_map<uint16_t, F3DEditTextDef> v14_edit_texts;
    std::unordered_map<uint16_t, F3DButtonDef> v14_buttons;
    std::unordered_map<uint16_t, F3DSpriteDef> v14_sprites;
    if (version >= 14) {
        uint32_t gfx_count = 0;
        if (!read_u32(file, &gfx_count) || gfx_count > 65535) {
            fclose(file);
            set_error("Liste graphics v14 timeline.bin invalide");
            return -1;
        }
        for (uint32_t i = 0; i < gfx_count; ++i) {
            F3DGraphicDef g = {};
            if (!read_u16(file, &g.character_id) ||
                !read_i32(file, &g.x_min) || !read_i32(file, &g.x_max) ||
                !read_i32(file, &g.y_min) || !read_i32(file, &g.y_max) ||
                !read_u32(file, &g.solid_color) ||
                !read_exact(file, &g.is_bitmap, 1) ||
                !read_exact(file, &g.bitmap_format, 1) ||
                !read_u16(file, &g.bitmap_id)) {
                fclose(file);
                set_error("Graphic v14 timeline.bin invalide");
                return -1;
            }
            v14_graphics[g.character_id] = g;
        }
        uint16_t et_count = 0;
        if (!read_u16(file, &et_count)) {
            fclose(file);
            set_error("Liste edit_texts v14 timeline.bin invalide");
            return -1;
        }
        for (uint16_t i = 0; i < et_count; ++i) {
            F3DEditTextDef et = {};
            uint16_t var_len = 0, init_len = 0;
            if (!read_u16(file, &et.character_id) ||
                !read_i32(file, &et.x_min) || !read_i32(file, &et.x_max) ||
                !read_i32(file, &et.y_min) || !read_i32(file, &et.y_max) ||
                !read_exact(file, &et.font_height, sizeof(float)) ||
                !read_u32(file, &et.color) ||
                !read_exact(file, &et.align, 1) ||
                !read_exact(file, &et.flags, 1) ||
                !read_u16(file, &var_len) || var_len > 4096) {
                fclose(file);
                set_error("EditText v14 timeline.bin invalide");
                return -1;
            }
            et.variable.resize(var_len);
            if (var_len && !read_exact(file, et.variable.data(), var_len)) {
                fclose(file);
                set_error("Variable EditText v14 tronquée");
                return -1;
            }
            if (!read_u16(file, &init_len) || init_len > 4096) {
                fclose(file);
                set_error("Texte initial EditText v14 invalide");
                return -1;
            }
            et.initial_text.resize(init_len);
            if (init_len && !read_exact(file, et.initial_text.data(), init_len)) {
                fclose(file);
                set_error("Texte initial EditText v14 tronqué");
                return -1;
            }
            if (version >= 17) {
                uint16_t font_len = 0;
                if (!read_exact(file, &et.leading, sizeof(et.leading)) ||
                    !isfinite(et.leading) || fabs(et.leading) > 10000.0f ||
                    !read_u16(file, &font_len) || font_len > 256) {
                    fclose(file);
                    set_error("Espacement ou police EditText v17 invalide");
                    return -1;
                }
                et.font_face.resize(font_len);
                if (font_len && !read_exact(file, et.font_face.data(), font_len)) {
                    fclose(file);
                    set_error("Police EditText v17 tronquée");
                    return -1;
                }
                if (et.font_face.empty()) et.font_face = "Arial";
            }
            v14_edit_texts[et.character_id] = std::move(et);
        }
        uint16_t btn_count = 0;
        if (!read_u16(file, &btn_count)) {
            fclose(file);
            set_error("Liste buttons v14 timeline.bin invalide");
            return -1;
        }
        for (uint16_t i = 0; i < btn_count; ++i) {
            F3DButtonDef btn = {};
            uint16_t rec_count = 0, act_count = 0;
            if (!read_u16(file, &btn.character_id) || !read_u16(file, &rec_count)) {
                fclose(file);
                set_error("Button v14 timeline.bin invalide");
                return -1;
            }
            btn.records.resize(rec_count);
            for (uint16_t r = 0; r < rec_count; ++r) {
                F3DButtonRecordDef &rec = btn.records[r];
                if (!read_exact(file, &rec.state_mask, 1) ||
                    !read_u16(file, &rec.character_id) ||
                    !read_u16(file, &rec.depth) ||
                    !read_exact(file, &rec.matrix, sizeof(F3DMatrix2D)) ||
                    !read_exact(file, &rec.cxform, sizeof(F3DColorTransform))) {
                    fclose(file);
                    set_error("ButtonRecord v14 timeline.bin invalide");
                    return -1;
                }
            }
            if (!read_u16(file, &act_count)) {
                fclose(file);
                set_error("Actions Button v14 invalides");
                return -1;
            }
            btn.actions.resize(act_count);
            for (uint16_t a = 0; a < act_count; ++a) {
                F3DClipContext::EventScript &ev = btn.actions[a];
                uint32_t bc_len = 0;
                if (!read_exact(file, &ev.executable, 1) ||
                    !read_u32(file, &ev.event_flags) ||
                    !read_exact(file, &ev.key_code, 1) ||
                    !read_u32(file, &bc_len) || bc_len > 1048576) {
                    fclose(file);
                    set_error("Action Button v14 invalide");
                    return -1;
                }
                ev.bytecode.resize(bc_len);
                if (bc_len && !read_exact(file, ev.bytecode.data(), bc_len)) {
                    fclose(file);
                    set_error("Bytecode Button v14 tronqué");
                    return -1;
                }
            }
            v14_buttons[btn.character_id] = std::move(btn);
        }
        uint16_t spr_count = 0;
        if (!read_u16(file, &spr_count)) {
            fclose(file);
            set_error("Liste sprites v14 timeline.bin invalide");
            return -1;
        }
        for (uint16_t i = 0; i < spr_count; ++i) {
            F3DSpriteDef sdef = {};
            uint16_t fr_count = 0, lbl_count = 0, init_count = 0;
            if (!read_u16(file, &sdef.character_id) ||
                !read_u16(file, &fr_count) ||
                !read_u16(file, &lbl_count) ||
                !read_u16(file, &init_count)) {
                fclose(file);
                set_error("SpriteDef v14 timeline.bin invalide");
                return -1;
            }
            sdef.labels.resize(lbl_count);
            for (uint16_t l = 0; l < lbl_count; ++l) {
                uint16_t lname_len = 0;
                if (!read_u32(file, &sdef.labels[l].frame) ||
                    !read_u16(file, &lname_len) || lname_len > 4096) {
                    fclose(file);
                    set_error("Label SpriteDef v14 invalide");
                    return -1;
                }
                sdef.labels[l].name.resize(lname_len);
                if (lname_len && !read_exact(file, sdef.labels[l].name.data(), lname_len)) {
                    fclose(file);
                    set_error("Label SpriteDef v14 tronqué");
                    return -1;
                }
            }
            sdef.init_actions.resize(init_count);
            for (uint16_t ia = 0; ia < init_count; ++ia) {
                uint32_t bc_len = 0;
                if (!read_exact(file, &sdef.init_actions[ia].executable, 1) ||
                    !read_u32(file, &bc_len) || bc_len > 1048576) {
                    fclose(file);
                    set_error("InitAction SpriteDef v14 invalide");
                    return -1;
                }
                sdef.init_actions[ia].bytecode.resize(bc_len);
                if (bc_len && !read_exact(file, sdef.init_actions[ia].bytecode.data(), bc_len)) {
                    fclose(file);
                    set_error("InitAction SpriteDef v14 tronquée");
                    return -1;
                }
            }
            sdef.frames.resize(fr_count);
            for (uint16_t f = 0; f < fr_count; ++f) {
                F3DSpriteFrameDef &sfr = sdef.frames[f];
                uint16_t snd_count = 0, act_count = 0, pl_count = 0;
                if (!read_u16(file, &snd_count)) {
                    fclose(file);
                    set_error("Sons SpriteFrame v14 invalides");
                    return -1;
                }
                sfr.sounds.resize(snd_count);
                for (uint16_t s = 0; s < snd_count; ++s) {
                    if (!read_u16(file, &sfr.sounds[s].id) ||
                        !read_exact(file, &sfr.sounds[s].flags, 1) ||
                        !read_u16(file, &sfr.sounds[s].loops)) {
                        fclose(file);
                        set_error("Son SpriteFrame v14 invalide");
                        return -1;
                    }
                }
                if (!read_u16(file, &act_count)) {
                    fclose(file);
                    set_error("Actions SpriteFrame v14 invalides");
                    return -1;
                }
                sfr.action_scripts.resize(act_count);
                for (uint16_t a = 0; a < act_count; ++a) {
                    uint32_t bc_len = 0;
                    if (!read_exact(file, &sfr.action_scripts[a].executable, 1) ||
                        !read_u32(file, &bc_len) || bc_len > 1048576) {
                        fclose(file);
                        set_error("Action SpriteFrame v14 invalide");
                        return -1;
                    }
                    sfr.action_scripts[a].bytecode.resize(bc_len);
                    if (bc_len && !read_exact(file, sfr.action_scripts[a].bytecode.data(), bc_len)) {
                        fclose(file);
                        set_error("Bytecode SpriteFrame v14 tronqué");
                        return -1;
                    }
                }
                if (!read_u16(file, &pl_count)) {
                    fclose(file);
                    set_error("Placements SpriteFrame v14 invalides");
                    return -1;
                }
                sfr.placements.resize(pl_count);
                for (uint16_t p = 0; p < pl_count; ++p) {
                    F3DPlacementDef &pl = sfr.placements[p];
                    uint16_t nm_len = 0, cas_count = 0;
                    if (!read_u16(file, &pl.depth) ||
                        !read_u16(file, &pl.character_id) ||
                        !read_exact(file, &pl.kind, 1) ||
                        !read_exact(file, &pl.matrix, sizeof(F3DMatrix2D)) ||
                        !read_exact(file, &pl.cxform, sizeof(F3DColorTransform)) ||
                        !read_u16(file, &nm_len) || nm_len > 4096) {
                        fclose(file);
                        set_error("Placement SpriteFrame v14 invalide");
                        return -1;
                    }
                    if (nm_len) {
                        pl.extras = std::make_shared<F3DPlacementExtras>();
                        pl.extras->name.resize(nm_len);
                        if (!read_exact(file, pl.extras->name.data(), nm_len)) {
                            fclose(file);
                            set_error("Nom Placement v14 tronqué");
                            return -1;
                        }
                    }
                    if (version >= 16 && !read_u16(file, &pl.clip_depth)) {
                        fclose(file);
                        set_error("ClipDepth Placement v16 invalide");
                        return -1;
                    }
                    if (version >= 19 && !read_exact(file, &pl.blend_mode, 1)) {
                        fclose(file);
                        set_error("BlendMode Placement v19 invalide");
                        return -1;
                    }
                    if (!read_u16(file, &cas_count)) {
                        fclose(file);
                        set_error("ClipActions Placement v14 invalides");
                        return -1;
                    }
                    if (cas_count) {
                        if (!pl.extras) {
                            pl.extras = std::make_shared<F3DPlacementExtras>();
                        }
                        pl.extras->clip_actions.resize(cas_count);
                    }
                    for (uint16_t c = 0; c < cas_count; ++c) {
                        F3DClipContext::EventScript &ev = pl.extras->clip_actions[c];
                        uint32_t bc_len = 0;
                        if (!read_exact(file, &ev.executable, 1) ||
                            !read_u32(file, &ev.event_flags) ||
                            !read_exact(file, &ev.key_code, 1) ||
                            !read_u32(file, &bc_len) || bc_len > 1048576) {
                            fclose(file);
                            set_error("ClipAction Placement v14 invalide");
                            return -1;
                        }
                        ev.bytecode.resize(bc_len);
                        if (bc_len && !read_exact(file, ev.bytecode.data(), bc_len)) {
                            fclose(file);
                            set_error("Bytecode ClipAction v14 tronqué");
                            return -1;
                        }
                    }
                }
            }
            v14_sprites[sdef.character_id] = std::move(sdef);
        }
    }
    int trailing = fgetc(file);
    fclose(file);
    if (trailing != EOF) {
        set_error("Données supplémentaires à la fin de timeline.bin");
        return -1;
    }

    for (uint32_t root_frame = 0; root_frame < frames.size(); ++root_frame) {
        for (const F3DFrame::ActiveClip &active : frames[root_frame].active_clips) {
            if (active.context_id >= clip_contexts.size()) continue;
            auto &visual_frames = clip_contexts[active.context_id].visual_frames;
            auto found = std::lower_bound(
                visual_frames.begin(), visual_frames.end(), active.frame_index,
                [](const std::pair<uint32_t, uint32_t> &entry, uint32_t clip_frame) {
                    return entry.first < clip_frame;
                });
            if (found == visual_frames.end() || found->first != active.frame_index)
                visual_frames.insert(found, {active.frame_index, root_frame});
        }
    }

    f3d_platform_set_stage_size(width, height);
    g_state.frames.swap(frames);
    g_state.clip_contexts.swap(clip_contexts);
    g_state.symbol_linkages.swap(symbol_linkages);
    g_state.symbols.swap(symbols);
    rebuild_symbol_index();
    g_state.movie_frame_rate = movie_frame_rate;
    g_state.swf_version = source_swf_version;
    g_state.stage_width = width;
    g_state.stage_height = height;
    g_state.current_frame = 0;
    g_state.avm1_variables.clear();
    g_state.avm1_objects.clear();
    g_state.avm1_free_object_ids.clear();
    g_state.avm1_free_function_ids.clear();
    g_state.avm1_live_object_count = 0;
    g_state.avm1_execution_depth = 0;
    g_state.avm1_global_object_id = UINT32_MAX;
    g_state.avm1_functions.clear();
    g_state.avm1_decoded_action_cache_bytes = 0;
    for (AVM1ScriptCacheEntry &entry : g_state.avm1_script_cache) {
        entry = {};
    }
    g_state.avm1_script_cache_bytes = 0;
    g_state.avm1_closure_scope_references = 0;
    g_state.avm1_captured_variable_count = 0;
    g_state.compat_gaps.clear();
    g_state.native_globals.clear();
    g_state.native_prototypes.clear();
    g_state.key_listeners.clear();
    g_state.mouse_listeners.clear();
    g_state.stage_listeners.clear();
    g_state.selection_listeners.clear();
    g_state.registered_classes.clear();
    g_state.selection_focus = avm1_undefined();
    g_state.selection_begin = -1;
    g_state.selection_end = -1;
    g_state.local_connections.clear();
    memset(g_state.keys_down, 0, sizeof(g_state.keys_down));
    g_state.last_key_code = 0;
    g_state.timers.clear();
    g_state.next_timer_id = 0;
    g_state.shared_objects.clear();
    g_state.bitmap_datas.clear();
    g_state.xml_nodes.clear();
    g_state.try_depth = 0;
    g_state.exception_pending = false;
    g_state.pending_exception = avm1_undefined();
    g_state.avm1_math_object_id = UINT32_MAX;
    AVM1Value math_object;
    if (!avm1_create_object(false, &math_object)) return -1;
    g_state.avm1_objects[math_object.object_id].is_math = true;
    g_state.avm1_math_object_id = math_object.object_id;
    AVM1Value global_object;
    if (!avm1_create_object(false, &global_object)) return -1;
    g_state.avm1_objects[global_object.object_id].native_class = "Global";
    g_state.avm1_global_object_id = global_object.object_id;
    if (!avm1_set_member(global_object, "Math", math_object)) return -1;
    g_state.avm1_local_scopes.clear();
    g_state.avm1_call_stack.clear();
    g_state.avm1_movieclips.clear();
    g_state.free_clip_ids.clear();
    g_state.avm1_dynamic_clip_children.clear();
    g_state.avm1_live_dynamic_clip_count = 0;
    g_state.avm1_movieclips.resize(g_state.clip_contexts.size());
    for (size_t i = 0; i < g_state.clip_contexts.size(); ++i) {
        const F3DClipContext &context = g_state.clip_contexts[i];
        AVM1MovieClip &clip = g_state.avm1_movieclips[i];
        clip.parent_id = context.parent_id;
        clip.character_id = context.character_id;
        clip.depth = context.depth;
        clip.total_frames = context.frame_count;
        clip.labels = context.labels;
        clip.name = context.name;
    }
    g_state.v14_graphics.swap(v14_graphics);
    g_state.v14_edit_texts.swap(v14_edit_texts);
    g_state.v14_buttons.swap(v14_buttons);
    g_state.v14_sprites.swap(v14_sprites);
    g_state.v14_init_done.clear();
    g_state.hovered_v14_buttons.clear();
    g_state.pressed_v14_buttons.clear();
    g_state.hovered_v14_clips.clear();
    g_state.drag_hovered_v14_clips.clear();
    g_state.pressed_v14_clips.clear();
    g_state.has_v14_tree = !g_state.v14_sprites.empty();
    if (g_state.has_v14_tree) {
        // The v14 sprite tree replaces the flattened legacy frame visuals.
        for (F3DFrame &frame : g_state.frames) {
            std::vector<F3DRect>().swap(frame.rectangles);
        }
    }
    g_state.active_defining_clip_id = 0;
    g_state.current_this = avm1_root_clip_value();
    g_state.avm1_function_bytes = 0;
    g_state.avm1_object_property_count = 0;
    g_state.avm1_clip_property_count = 0;
    g_state.avm1_object_bytes = 0;
    g_state.hovered_clip_contexts.clear();
    g_state.drag_hovered_clip_contexts.clear();
    g_state.pressed_clip_contexts.clear();
    g_state.pointer_was_down = false;
    g_state.last_frame_time = f3d_platform_milliseconds();
    g_state.playing = true;
    g_state.root_frame_held = false;
    g_state.movie_loaded = true;
    g_state.frame_actions_pending = true;
    g_state.root_frame_actions_pending = true;
    g_avm2_vm.reset();
    g_avm2_last_step_ms = 0;
    g_avm2_step_accum_ms = 0.0;
    {
        std::string p(path ? path : "");
        const size_t sl = p.find_last_of("/\\");
        g_state.movie_directory = (sl == std::string::npos) ? std::string() : p.substr(0, sl);
    }
    g_avm2_prev_pointer_down = false;
    g_avm2_has_pointer_position = false;
    g_avm2_prev_pointer_x = 0.0;
    g_avm2_prev_pointer_y = 0.0;
    std::memset(g_avm2_prev_key_down, 0, sizeof(g_avm2_prev_key_down));
    {
        std::string avm2_path = path;
        const size_t slash = avm2_path.find_last_of("/\\");
        avm2_path = (slash == std::string::npos ? "" : avm2_path.substr(0, slash + 1)) + "avm2.bin";
        FILE *avm2_probe = f3d_platform_open(avm2_path.c_str(), "rb");
        if (avm2_probe) {
            fseek(avm2_probe, 0, SEEK_END);
            long avm2_sz = ftell(avm2_probe);
            fseek(avm2_probe, 0, SEEK_SET);
            std::vector<uint8_t> avm2_buf(avm2_sz > 0 ? static_cast<size_t>(avm2_sz) : 0);
            const size_t avm2_read = avm2_buf.empty() ? 0 : fread(avm2_buf.data(), 1, avm2_buf.size(), avm2_probe);
            fclose(avm2_probe);
            f3d_avm2::F3d2Package pkg;
            std::string avm2_err;
            if (avm2_read == avm2_buf.size() &&
                f3d_avm2::load_f3d2_memory(avm2_buf.data(), avm2_buf.size(), pkg, avm2_err)) {
                char pkg_message[192];
                snprintf(pkg_message, sizeof(pkg_message),
                    "loaded avm2.bin (%lu bytes, %lu ABC blocks, %lu symbols)",
                    (unsigned long)avm2_buf.size(), (unsigned long)pkg.abc_files.size(),
                    (unsigned long)pkg.symbol_classes.size());
                f3d_platform_debug_log("AVM2", pkg_message);
                auto vm = std::make_unique<f3d_avm2::Avm2VM>();
                vm->debug_logger = [](const std::string &message) {
                    f3d_platform_debug_log("AVM2", message.c_str());
                };
                vm->save_reader = [](const std::string &key, std::vector<uint8_t> &out) {
                    out.resize(65536);
                    size_t got = 0;
                    if (f3d_save_read(key.c_str(), out.data(), out.size(), &got) == 0) {
                        out.resize(got);
                        return true;
                    }
                    out.clear();
                    return false;
                };
                vm->save_writer = [](const std::string &key, const uint8_t *data, size_t len) {
                    return f3d_save_write(key.c_str(), data, len) == 0;
                };
                {
                    std::string avm2_base_dir = path;
                    const size_t avm2_slash = avm2_base_dir.find_last_of("/\\");
                    avm2_base_dir = (avm2_slash == std::string::npos) ? "" : avm2_base_dir.substr(0, avm2_slash + 1);
                    {
                        const std::string url_path = avm2_base_dir + "source-url.txt";
                        FILE *url_file = f3d_platform_open(url_path.c_str(), "rb");
                        if (url_file) {
                            char url_text[2048] = {};
                            const size_t url_len = fread(url_text, 1, sizeof(url_text) - 1, url_file);
                            fclose(url_file);
                            while (url_len > 0 && (url_text[strlen(url_text) - 1] == '\r' ||
                                   url_text[strlen(url_text) - 1] == '\n' || url_text[strlen(url_text) - 1] == ' ')) {
                                url_text[strlen(url_text) - 1] = '\0';
                            }
                            if (url_text[0] != '\0') {
                                vm->set_base_url(url_text);
                                f3d_platform_debug_log("AVM2", (std::string("original SWF URL: ") + url_text).c_str());
                            }
                        }
                    }
                    vm->file_reader = [avm2_base_dir](const std::string &url, std::vector<uint8_t> &out) -> bool {
                        if (url.empty() || url[0] == '/' || url[0] == '\\' ||
                            url.find(':') != std::string::npos || url.find("..") != std::string::npos) {
                            return false;
                        }
                        const std::string full = avm2_base_dir + url;
                        FILE *fp = f3d_platform_open(full.c_str(), "rb");
                        if (!fp) return false;
                        out.clear();
                        uint8_t buf[4096];
                        size_t n = 0;
                        while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
                            if (out.size() + n > 4u * 1024u * 1024u) { fclose(fp); out.clear(); return false; }
                            out.insert(out.end(), buf, buf + n);
                        }
                        fclose(fp);
                        return true;
                    };
                    vm->nested_movie_request = [avm2_base_dir](const std::string &timeline_path) {
                        if (g_pending_nested_movie_path.empty()) {
                            g_pending_nested_movie_path = avm2_base_dir + timeline_path;
                        }
                    };
                }
                vm->sound_player = [](uint16_t sound_id, uint16_t loops, uint8_t volume) -> uint32_t {
                    static uint32_t s_next_avm2_sound_id = 0x80000000u;
                    const uint32_t inst = s_next_avm2_sound_id++;
                    f3d_platform_play_sound(sound_id, loops, 0, volume, inst, "", sound_id);
                    return inst;
                };
                vm->sound_stopper = [](uint32_t instance_id) {
                    f3d_platform_stop_sound_instance(instance_id);
                };
                vm->sound_stop_all = []() {
                    f3d_platform_stop_sounds();
                };
                if (vm->load_package(pkg, avm2_err)) {
                    f3d_platform_debug_log("AVM2", "package parsed; running ActionScript scripts");
                    vm->on_root_timeline_changed = [](uint32_t frame_1based, bool playing) {
                        if (!g_state.frames.empty()) {
                            const size_t idx = frame_1based > 0 ? static_cast<size_t>(frame_1based - 1) : 0;
                            const uint32_t clamped = static_cast<uint32_t>(std::min(idx, g_state.frames.size() - 1));
                            g_state.current_frame = clamped;
                            if (g_state.has_v14_tree && !g_state.avm1_movieclips.empty()) {
                                g_state.avm1_movieclips[0].playing = playing;
                                avm1_set_movieclip_frame(0, clamped);
                            }
                        }
                        g_state.playing = playing;
                        g_state.root_frame_held = !playing;
                        g_state.frame_actions_pending = false;
                        g_state.root_frame_actions_pending = false;
                    };
                    // AS3 movies control their own timeline: stop auto-looping root frames (prevents flashing)
                    g_state.playing = false;
                    g_state.root_frame_held = true;
                    g_state.current_frame = 0;
                    if (!g_state.avm1_movieclips.empty()) {
                        g_state.avm1_movieclips[0].playing = false;
                        g_state.avm1_movieclips[0].current_frame = 0;
                    }
                    // Feed real SWF frame counts for all linked MovieClip symbols before running scripts
                    for (const auto &sym : g_state.symbols) {
                        if (!sym.frames.empty()) {
                            vm->set_symbol_frame_count(sym.character_id, static_cast<uint32_t>(sym.frames.size()));
                        }
                    }
                    if (g_state.has_v14_tree) {
                        for (const auto &kv : g_state.v14_sprites) {
                            if (!kv.second.frames.empty()) {
                                vm->set_symbol_frame_count(kv.first,
                                    static_cast<uint32_t>(kv.second.frames.size()));
                            }
                        }
                    }
                    // Populate named timeline instances (TextField, SimpleButton, nested MovieClip)
                    // directly from timeline.bin whenever a SymbolClass DisplayObject is constructed,
                    // matching FlashPorter's SwfTimeline.create(id) behavior so constructors can access
                    // `playButton`, `progressTf`, `creditsButton`, etc. immediately.
                    // NOTE: Capture `raw_vm` and helper by value (never local `[&]` refs), because
                    // `vm->on_symbol_created` outlives `f3d_load_movie()`.
                    f3d_avm2::Avm2VM *raw_vm = vm.get();
                    auto attach_v14_named_shared = std::make_shared<
                        std::function<void(f3d_avm2::Avm2VM *, const F3DSpriteDef *,
                                           const std::shared_ptr<f3d_avm2::Avm2Object> &, int, bool)>>();
                    *attach_v14_named_shared =
                        [attach_v14_named_shared](f3d_avm2::Avm2VM *target_vm,
                                                  const F3DSpriteDef *sdef,
                                                  const std::shared_ptr<f3d_avm2::Avm2Object> &parent,
                                                  int depth, bool include_unnamed) {
                        static int total_depth = 0;
                        if (!target_vm || !sdef || !parent || depth > 8 || total_depth > 16) return;
                        struct DepthGuard {
                            int &d;
                            explicit DepthGuard(int &x) : d(x) { ++d; }
                            ~DepthGuard() { --d; }
                        } guard(total_depth);
                        if (!sdef->frames.empty()) {
                            parent->total_frames = std::max<uint32_t>(
                                parent->total_frames, static_cast<uint32_t>(sdef->frames.size()));
                        }
                        for (const F3DClipLabel &label : sdef->labels) {
                            target_vm->set_frame_label(parent, label.name, label.frame + 1);
                        }
                        std::unordered_map<uint64_t, std::shared_ptr<f3d_avm2::Avm2Object>> unnamed_by_depth_char;
                        for (size_t fi = 0; fi < sdef->frames.size(); ++fi) {
                            const F3DSpriteFrameDef &sf = sdef->frames[fi];
                            const uint32_t frame_1based = static_cast<uint32_t>(fi + 1);
                            for (const F3DPlacementDef &pl : sf.placements) {
                                const std::string &inst_name = pl.name();
                                if (inst_name.empty()) {
                                    // `v14_render_tree()` already draws the root timeline tree
                                    // with proper masks/clipping/blend modes. Only attach
                                    // unnamed placements inside dynamically constructed
                                    // SymbolClasses (`new Enemy()`).
                                    if (!include_unnamed) continue;
                                    // Keep unnamed placements visible on the frames where they appear
                                    // so `new Enemy()` / unnamed shapes inside SymbolClasses render.
                                    const uint64_t key =
                                        (static_cast<uint64_t>(pl.depth) << 16) | pl.character_id;
                                    auto u_it = unnamed_by_depth_char.find(key);
                                    if (u_it != unnamed_by_depth_char.end()) {
                                        if (frame_1based > u_it->second->timeline_last_frame) {
                                            u_it->second->timeline_last_frame = frame_1based;
                                        }
                                        continue;
                                    }
                                    double w = 100.0, h = 40.0;
                                    std::shared_ptr<f3d_avm2::Avm2Object> uchild;
                                    if (const F3DEditTextDef *et = v14_find_edit_text(pl.character_id)) {
                                        w = static_cast<double>(std::max<int32_t>(1, et->x_max - et->x_min)) / 20.0;
                                        h = static_cast<double>(std::max<int32_t>(1, et->y_max - et->y_min)) / 20.0;
                                        uchild = target_vm->create_object(target_vm->find_class("flash.text.TextField"));
                                        if (uchild) uchild->text = et->initial_text;
                                    } else if (v14_find_button(pl.character_id)) {
                                        uchild = target_vm->create_object(target_vm->find_class("flash.display.SimpleButton"));
                                    } else {
                                        if (const F3DGraphicDef *gd = v14_find_graphic(pl.character_id)) {
                                            w = static_cast<double>(std::max<int32_t>(1, gd->x_max - gd->x_min)) / 20.0;
                                            h = static_cast<double>(std::max<int32_t>(1, gd->y_max - gd->y_min)) / 20.0;
                                        }
                                        uchild = target_vm->create_object(target_vm->find_class("flash.display.MovieClip"));
                                    }
                                    if (uchild) {
                                        uchild->is_display_object = true;
                                        uchild->symbol_id = pl.character_id;
                                        uchild->x = pl.matrix.tx;
                                        uchild->y = pl.matrix.ty;
                                        if (std::abs(pl.matrix.a) > 1e-6) uchild->scale_x = pl.matrix.a;
                                        if (std::abs(pl.matrix.d) > 1e-6) uchild->scale_y = pl.matrix.d;
                                        uchild->width = w;
                                        uchild->height = h;
                                        uchild->visible = true;
                                        uchild->timeline_first_frame = frame_1based;
                                        uchild->timeline_last_frame = frame_1based;
                                        uchild->parent = parent;
                                        parent->children.push_back(uchild);
                                        unnamed_by_depth_char[key] = uchild;
                                        if (const F3DSpriteDef *cs = v14_find_sprite(pl.character_id)) {
                                            (*attach_v14_named_shared)(target_vm, cs, uchild, depth + 1, include_unnamed);
                                        }
                                    }
                                    continue;
                                }
                                auto existing_it = parent->props.find(inst_name);
                                if (existing_it != parent->props.end()) {
                                    if (existing_it->second.obj && existing_it->second.obj->timeline_first_frame != 0) {
                                        if (frame_1based > existing_it->second.obj->timeline_last_frame) {
                                            existing_it->second.obj->timeline_last_frame = frame_1based;
                                        }
                                    }
                                    continue;
                                }
                                double w = 100.0, h = 40.0;
                                if (const F3DEditTextDef *et = v14_find_edit_text(pl.character_id)) {
                                    w = static_cast<double>(std::max<int32_t>(1, et->x_max - et->x_min)) / 20.0;
                                    h = static_cast<double>(std::max<int32_t>(1, et->y_max - et->y_min)) / 20.0;
                                    auto tf = target_vm->create_object(target_vm->find_class("flash.text.TextField"));
                                    if (tf) {
                                        tf->is_display_object = true;
                                        tf->name = inst_name;
                                        tf->x = pl.matrix.tx;
                                        tf->y = pl.matrix.ty;
                                        if (std::abs(pl.matrix.a) > 1e-6) tf->scale_x = pl.matrix.a;
                                        if (std::abs(pl.matrix.d) > 1e-6) tf->scale_y = pl.matrix.d;
                                        tf->width = w;
                                        tf->height = h;
                                        tf->text = et->initial_text;
                                        tf->visible = true;
                                        tf->timeline_first_frame = frame_1based;
                                        tf->timeline_last_frame = frame_1based;
                                        tf->parent = parent;
                                        parent->children.push_back(tf);
                                        const auto tf_val = f3d_avm2::Avm2Value::make_object(tf);
                                        parent->props[inst_name] = tf_val;
                                        if (parent->cls) {
                                            if (const auto *tb = parent->cls->find_instance_trait(inst_name)) {
                                                if ((tb->kind == f3d_avm2::TRAIT_Slot || tb->kind == f3d_avm2::TRAIT_Const) &&
                                                    tb->slot_id < parent->slots.size()) {
                                                    parent->slots[tb->slot_id] = tf_val;
                                                }
                                            }
                                        }
                                        continue;
                                    }
                                } else if (const F3DButtonDef *bd = v14_find_button(pl.character_id)) {
                                    (void)bd;
                                    auto btn = target_vm->create_object(target_vm->find_class("flash.display.SimpleButton"));
                                    if (btn) {
                                        btn->is_display_object = true;
                                        btn->name = inst_name;
                                        btn->symbol_id = pl.character_id;
                                        btn->x = pl.matrix.tx;
                                        btn->y = pl.matrix.ty;
                                        if (std::abs(pl.matrix.a) > 1e-6) btn->scale_x = pl.matrix.a;
                                        if (std::abs(pl.matrix.d) > 1e-6) btn->scale_y = pl.matrix.d;
                                        btn->width = w;
                                        btn->height = h;
                                        btn->visible = true;
                                        btn->timeline_first_frame = frame_1based;
                                        btn->timeline_last_frame = frame_1based;
                                        btn->parent = parent;
                                        parent->children.push_back(btn);
                                        const auto btn_val = f3d_avm2::Avm2Value::make_object(btn);
                                        parent->props[inst_name] = btn_val;
                                        if (parent->cls) {
                                            if (const auto *tb = parent->cls->find_instance_trait(inst_name)) {
                                                if ((tb->kind == f3d_avm2::TRAIT_Slot || tb->kind == f3d_avm2::TRAIT_Const) &&
                                                    tb->slot_id < parent->slots.size()) {
                                                    parent->slots[tb->slot_id] = btn_val;
                                                }
                                            }
                                        }
                                        continue;
                                    }
                                } else if (const F3DGraphicDef *gd = v14_find_graphic(pl.character_id)) {
                                    w = static_cast<double>(std::max<int32_t>(1, gd->x_max - gd->x_min));
                                    h = static_cast<double>(std::max<int32_t>(1, gd->y_max - gd->y_min));
                                }
                                auto child = target_vm->ensure_named_child(parent, inst_name, pl.character_id,
                                                                           pl.matrix.tx, pl.matrix.ty, w, h);
                                if (child) {
                                    if (std::abs(pl.matrix.a) > 1e-6) child->scale_x = pl.matrix.a;
                                    if (std::abs(pl.matrix.d) > 1e-6) child->scale_y = pl.matrix.d;
                                    child->visible = true;
                                    child->timeline_first_frame = frame_1based;
                                    child->timeline_last_frame = frame_1based;
                                    if (const F3DSpriteDef *cs = v14_find_sprite(pl.character_id)) {
                                        (*attach_v14_named_shared)(target_vm, cs, child, depth + 1, include_unnamed);
                                    }
                                }
                            }
                        }
                    };
                    auto attach_v14_named = [raw_vm, attach_v14_named_shared](
                        const F3DSpriteDef *sdef,
                        const std::shared_ptr<f3d_avm2::Avm2Object> &parent,
                        int depth) {
                        (*attach_v14_named_shared)(raw_vm, sdef, parent, depth, false);
                    };
                    if (g_state.has_v14_tree) {
                        vm->on_symbol_created = [raw_vm, attach_v14_named_shared](
                            const std::shared_ptr<f3d_avm2::Avm2Object> &obj,
                            uint16_t symbol_id) {
                            if (symbol_id == 0) return;
                            if (const F3DSpriteDef *sdef = v14_find_sprite(symbol_id)) {
                                (*attach_v14_named_shared)(raw_vm, sdef, obj, 0, true);
                            }
                        };
                        // The document class constructor can read timeline fields
                        // immediately. Build the root's named children before iinit.
                        vm->on_document_root_created = [raw_vm, attach_v14_named_shared](
                            const std::shared_ptr<f3d_avm2::Avm2Object> &root) {
                            if (root) (*attach_v14_named_shared)(raw_vm, v14_find_sprite(0), root, 0, false);
                        };
                    }
                    vm->run_scripts(avm2_err);
                    if (!avm2_err.empty()) f3d_platform_debug_log("AVM2", avm2_err.c_str());
                    std::string doc_err;
                    // The document class can install addedToStage handlers that
                    // immediately look up timeline instances. Defer those events
                    // until named SWF children have been attached below.
                    auto avm2_root = vm->instantiate_document_class(doc_err, false);
                    if (!avm2_root && !doc_err.empty()) {
                        f3d_platform_debug_log("AVM2", doc_err.c_str());
                    }
                    if (avm2_root) {
                        char root_message[128];
                        snprintf(root_message, sizeof(root_message),
                            "document class started; timeline frames=%lu",
                            (unsigned long)g_state.frames.size());
                        vm->log_debug(root_message);
                        avm2_root->total_frames = static_cast<uint32_t>(std::max<size_t>(1, g_state.frames.size()));
                        std::vector<std::shared_ptr<f3d_avm2::Avm2Object>> context_objects(g_state.clip_contexts.size());
                        if (!context_objects.empty()) context_objects[0] = avm2_root;
                        if (!g_state.clip_contexts.empty()) {
                            for (const F3DClipLabel &label : g_state.clip_contexts[0].labels)
                                vm->set_frame_label(avm2_root, label.name, label.frame + 1);
                        }
                        const F3DFrame *initial_frame = g_state.frames.empty()
                            ? nullptr : &g_state.frames[0];
                        // Rebuild named timeline instances under their original MovieClip parents.
                        for (size_t context_id = 1; context_id < g_state.clip_contexts.size(); ++context_id) {
                            const auto &ctx = g_state.clip_contexts[context_id];
                            if (ctx.parent_id >= context_objects.size()) continue;
                            auto parent = context_objects[ctx.parent_id];
                            if (!parent || ctx.name.empty()) continue;
                            const F3DFrame::ActiveClip *active = nullptr;
                            if (initial_frame) {
                                for (const auto &candidate : initial_frame->active_clips) {
                                    if (candidate.context_id == context_id) { active = &candidate; break; }
                                }
                            }
                            double w = 100.0, h = 40.0;
                            if (const F3DSymbol *sym = find_symbol(ctx.character_id)) {
                                if (!sym->frames.empty() && !sym->frames[0].rectangles.empty()) {
                                    w = static_cast<double>(sym->frames[0].rectangles[0].width);
                                    h = static_cast<double>(sym->frames[0].rectangles[0].height);
                                }
                            } else if (const F3DGraphicDef *gd = v14_find_graphic(ctx.character_id)) {
                                w = static_cast<double>(std::max<int32_t>(1, gd->x_max - gd->x_min)) / 20.0;
                                h = static_cast<double>(std::max<int32_t>(1, gd->y_max - gd->y_min)) / 20.0;
                            }
                            auto child = vm->ensure_named_child(parent, ctx.name, ctx.character_id,
                                active ? active->local_x : 0.0, active ? active->local_y : 0.0, w, h);
                            context_objects[context_id] = child;
                            if (child && active) {
                                child->scale_x = active->local_xscale / 100.0;
                                child->scale_y = active->local_yscale / 100.0;
                                child->current_frame = std::min<uint32_t>(ctx.frame_count,
                                    static_cast<uint32_t>(active->frame_index + 1));
                            }
                            for (const F3DClipLabel &label : ctx.labels)
                                vm->set_frame_label(child, label.name, label.frame + 1);
                        }
                        if (g_state.has_v14_tree) {
                            attach_v14_named(v14_find_sprite(0), avm2_root, 0);
                            for (size_t context_id = 1; context_id < g_state.clip_contexts.size(); ++context_id) {
                                if (!context_objects[context_id]) continue;
                                attach_v14_named(v14_find_sprite(g_state.clip_contexts[context_id].character_id),
                                                 context_objects[context_id], 0);
                            }
                        }
                        vm->dispatch_event(avm2_root, "added");
                        vm->dispatch_event(avm2_root, "addedToStage");
                        for (size_t context_id = 1; context_id < context_objects.size(); ++context_id) {
                            const auto &child = context_objects[context_id];
                            if (!child) continue;
                            vm->dispatch_event(child, "added");
                            vm->dispatch_event(child, "addedToStage");
                        }
                        // Named timeline instances must exist before their initial
                        // frame scripts run; AS3 commonly resolves those fields there.
                        vm->run_frame_script(avm2_root);
                        for (size_t context_id = 1; context_id < context_objects.size(); ++context_id) {
                            vm->run_frame_script(context_objects[context_id]);
                        }
                        // Fire LoaderInfo progress/init/complete so AS3 preloaders waiting on
                        // Event.COMPLETE / Event.INIT proceed past the loading screen.
                        if (auto st = vm->stage()) {
                            auto li_it = st->props.find("loaderInfo");
                            if (li_it != st->props.end() && li_it->second.obj) {
                                auto li = li_it->second.obj;
                                auto ev = vm->create_object(vm->find_class("flash.events.ProgressEvent"));
                                if (ev) {
                                    ev->props["bytesLoaded"] = li->props["bytesLoaded"];
                                    ev->props["bytesTotal"] = li->props["bytesTotal"];
                                    vm->dispatch_event(li, "progress", ev);
                                }
                                vm->dispatch_event(li, "init");
                                vm->dispatch_event(li, "complete");
                            }
                        }
                    }
                    g_avm2_vm = std::move(vm);
                    persist_live_compat_report();
                } else if (!avm2_err.empty()) {
                    f3d_platform_debug_log("AVM2", avm2_err.c_str());
                }
            }
        }
    }
    {
        std::string alias_path = path;
        const size_t slash = alias_path.find_last_of("/\\");
        alias_path = (slash == std::string::npos ? "" : alias_path.substr(0, slash + 1)) +
                     "images/aliases.tsv";
        FILE *alias_file = f3d_platform_open(alias_path.c_str(), "rb");
        if (alias_file) {
            char line[128];
            while (fgets(line, sizeof(line), alias_file)) {
                unsigned alias_id = 0, canonical_id = 0;
                if (sscanf(line, "%u\t%u", &alias_id, &canonical_id) == 2 &&
                    alias_id <= 0xFFFFu && canonical_id <= 0xFFFFu) {
                    g_state.bitmap_asset_file_ids[(uint16_t)alias_id] = (uint16_t)canonical_id;
                }
            }
            fclose(alias_file);
        }
    }
    {
        const size_t preload_frames = std::min<size_t>(30, g_state.frames.size());
        for (size_t f = 0; f < preload_frames; ++f) {
            for (const F3DRect &r : g_state.frames[f].rectangles) {
                if (r.is_bitmap) {
                    f3d_platform_preload_bitmap(
                        r.bitmap_id,
                        bitmap_asset_root(r.bitmap_id),
                        bitmap_asset_file_id(r.bitmap_id));
                }
            }
        }
        for (const auto &entry : g_state.v14_graphics) {
            const F3DGraphicDef &g = entry.second;
            if (g.is_bitmap) {
                f3d_platform_preload_bitmap(
                    g.bitmap_id,
                    bitmap_asset_root(g.bitmap_id),
                    bitmap_asset_file_id(g.bitmap_id));
            }
        }
    }
    if (g_state.has_v14_tree) {
        const F3DSpriteDef *root_sdef = v14_find_sprite(0);
        if (root_sdef && !g_state.avm1_movieclips.empty()) {
            AVM1MovieClip &root_mc = g_state.avm1_movieclips[0];
            root_mc.is_v14_node = true;
            root_mc.character_id = 0;
            root_mc.total_frames = (uint32_t)std::max<size_t>(1, root_sdef->frames.size());
            root_mc.labels = root_sdef->labels;
            root_mc.playing = true;
            root_mc.current_frame = 0;
            v14_sync_clip_frame(0, 0, true);
        }
    }
    g_last_error[0] = '\0';
    return 0;
}

extern "C" void f3d_set_hooks(const F3DGameHooks *hooks)
{
    g_state.hooks = hooks ? *hooks : F3DGameHooks{};
}

extern "C" void f3d_play(void)
{
    if (g_state.movie_loaded) {
        g_state.playing = true;
        g_state.root_frame_held = false;
        g_state.last_frame_time = f3d_platform_milliseconds();
    }
}

extern "C" void f3d_stop(void)
{
    g_state.playing = false;
}

extern "C" int f3d_goto_and_play(uint32_t frame_number)
{
    if (!g_state.movie_loaded || frame_number == 0 || frame_number > g_state.frames.size()) {
        set_error("gotoAndPlay attend un numéro de frame compris entre 1 et la durée du film");
        return -1;
    }
    g_state.current_frame = frame_number - 1;
    g_state.last_frame_time = f3d_platform_milliseconds();
    g_state.playing = true;
    g_state.root_frame_held = false;
    g_state.frame_actions_pending = true;
    if (g_state.has_v14_tree && !g_state.avm1_movieclips.empty()) {
        avm1_set_movieclip_frame(0, frame_number - 1);
    }
    g_last_error[0] = '\0';
    return 0;
}

extern "C" int f3d_goto_and_hold(uint32_t frame_number)
{
    int status = f3d_goto_and_play(frame_number);
    if (status == 0) g_state.root_frame_held = true;
    return status;
}

extern "C" int f3d_button_pressed(F3DButton button)
{
    int index = (int)button;
    return index >= 0 && index < F3D_BUTTON_COUNT && g_state.input.buttons[index];
}

extern "C" int f3d_pointer_x(void)
{
    return g_state.input.pointer_x;
}

extern "C" int f3d_pointer_y(void)
{
    return g_state.input.pointer_y;
}

extern "C" int f3d_pointer_down(void)
{
    return g_state.input.pointer_down;
}

extern "C" int f3d_save_read(
    const char *key, void *buffer, size_t capacity, size_t *bytes_read)
{
    if (!valid_save_key(key) || (!buffer && capacity != 0)) {
        set_error("Clé ou buffer de sauvegarde invalide");
        return -1;
    }
    char path[512];
    if (f3d_platform_save_path(&g_state.config, key, path, sizeof(path)) != 0) {
        set_error("Impossible de construire le chemin de sauvegarde");
        return -1;
    }
    char backup_path[520];
    int backup_length = snprintf(backup_path, sizeof(backup_path), "%s.bak", path);
    if (backup_length <= 0 || (size_t)backup_length >= sizeof(backup_path)) {
        set_error("Chemin de sauvegarde trop long");
        return -1;
    }
    std::vector<char> io_buffer(256 * 1024);
    errno = 0;
    FILE *file = f3d_platform_open(path, "rb");
    if (!file && errno == ENOENT) {
        errno = 0;
        file = f3d_platform_open(backup_path, "rb");
    }
    if (!file) {
        file = open_required(path, "rb");
        if (!file) return -1;
    }
    setvbuf(file, io_buffer.data(), _IOFBF, io_buffer.size());
    size_t read_count = fread(buffer, 1, capacity, file);
    int extra = fgetc(file);
    if (ferror(file)) {
        fclose(file);
        set_error("Erreur de lecture de la sauvegarde");
        return -1;
    }
    fclose(file);
    if (extra != EOF) {
        set_error("Buffer trop petit pour lire la sauvegarde complète");
        return -1;
    }
    if (bytes_read) {
        *bytes_read = read_count;
    }
    return 0;
}

extern "C" int f3d_save_write(const char *key, const void *data, size_t size)
{
    if (!valid_save_key(key) || (!data && size != 0)) {
        set_error("Clé ou buffer de sauvegarde invalide");
        return -1;
    }
    char path[512];
    if (f3d_platform_save_path(&g_state.config, key, path, sizeof(path)) != 0) {
        set_error("Impossible de construire le chemin de sauvegarde");
        return -1;
    }
    char temporary_path[1024];
    char backup_path[1024];
    char backup_temporary_path[1024];
    int temporary_length = snprintf(temporary_path, sizeof(temporary_path), "%s.tmp", path);
    int backup_length = snprintf(backup_path, sizeof(backup_path), "%s.bak", path);
    int backup_temporary_length = snprintf(
        backup_temporary_path, sizeof(backup_temporary_path), "%s.bak.tmp", path);
    if (temporary_length <= 0 || (size_t)temporary_length >= sizeof(temporary_path) ||
        backup_length <= 0 || (size_t)backup_length >= sizeof(backup_path) ||
        backup_temporary_length <= 0 ||
        (size_t)backup_temporary_length >= sizeof(backup_temporary_path)) {
        set_error("Chemin de sauvegarde trop long");
        return -1;
    }

    FILE *file = fopen(temporary_path, "wb");
    if (!file) {
        set_error("Impossible d'ouvrir le fichier temporaire de sauvegarde");
        return -1;
    }
    bool success = size == 0 || fwrite(data, 1, size, file) == size;
    if (fclose(file) != 0) {
        success = false;
    }
    if (!success) {
        remove(temporary_path);
        set_error("Erreur d'écriture de la sauvegarde");
        return -1;
    }

    errno = 0;
    FILE *original = fopen(path, "rb");
    if (original) {
        FILE *backup_temporary = fopen(backup_temporary_path, "wb");
        if (!backup_temporary) {
            fclose(original);
            remove(temporary_path);
            set_error("Impossible de créer la copie de secours");
            return -1;
        }
        char buffer[8192];
        bool backup_ok = true;
        while (true) {
            size_t bytes = fread(buffer, 1, sizeof(buffer), original);
            if (bytes && fwrite(buffer, 1, bytes, backup_temporary) != bytes) {
                backup_ok = false;
                break;
            }
            if (bytes < sizeof(buffer)) {
                if (ferror(original)) backup_ok = false;
                break;
            }
        }
        if (fclose(original) != 0) backup_ok = false;
        if (fclose(backup_temporary) != 0) backup_ok = false;
        if (!backup_ok ||
            f3d_platform_replace_file(backup_temporary_path, backup_path) != 0) {
            remove(backup_temporary_path);
            remove(temporary_path);
            set_error("Impossible de conserver la copie de secours");
            return -1;
        }
    } else if (errno != ENOENT) {
        remove(temporary_path);
        set_error("Impossible de lire la sauvegarde existante");
        return -1;
    }
    if (f3d_platform_replace_file(temporary_path, path) != 0) {
        remove(temporary_path);
        set_error("Impossible de remplacer la sauvegarde");
        return -1;
    }
    return 0;
}

extern "C" const char *f3d_last_error(void)
{
    return g_last_error;
}

namespace {
std::string build_compat_report()
{
    std::vector<std::pair<uint32_t, std::string>> rows;
    for (const auto &gap : g_state.compat_gaps) rows.push_back({gap.second, gap.first});
    std::sort(rows.begin(), rows.end(), [](const std::pair<uint32_t, std::string> &a,
                                           const std::pair<uint32_t, std::string> &b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::string report;
    for (const auto &row : rows) report += std::to_string(row.first) + "\t" + row.second + "\n";
    return report;
}

void persist_live_compat_report()
{
    std::string report = build_compat_report();
    if (g_avm2_vm) report += g_avm2_vm->compat_report();
    if (!report.empty()) {
        f3d_save_write("compat-report-live", report.data(), report.size());
    }
}

std::string g_compat_report_text;

// Sortie unique de f3d_run : persiste les SharedObject, écrit le rapport, ferme la plateforme.
void finish_run()
{
    avm1_flush_shared_objects();
    g_compat_report_text = build_compat_report();
    if (g_avm2_vm) {
        g_compat_report_text += g_avm2_vm->compat_report();
    }
    if (!g_compat_report_text.empty()) {
        fprintf(stderr, "Flash3DS compatibility report:\n%s",
                g_compat_report_text.c_str());
        f3d_save_write("compat-report", g_compat_report_text.data(), g_compat_report_text.size());
    }
    f3d_platform_shutdown();
}

int dispatch_input_listeners()
{
    const F3DPlatformInput &input = g_state.input;
    for (unsigned code = 1; code < 256; ++code) {
        g_state.keys_down[code] = input.key_down[code] != 0;
        if (input.key_released[code]) {
            g_state.last_key_code = (uint8_t)code;
            if (!g_state.key_listeners.empty()) f3d_platform_learn_key((uint8_t)code);
            if (!avm1_broadcast(g_state.key_listeners, "onKeyUp", {})) return -1;
        }
    }
    for (unsigned code = 1; code < 256; ++code) {
        if (input.key_pressed[code]) {
            g_state.last_key_code = (uint8_t)code;
            if (!g_state.key_listeners.empty()) f3d_platform_learn_key((uint8_t)code);
            if (!avm1_broadcast(g_state.key_listeners, "onKeyDown", {})) return -1;
        }
    }
    if (input.pointer_pressed && !avm1_broadcast(g_state.mouse_listeners, "onMouseDown", {})) return -1;
    if (f3d_pointer_released(g_state.pointer_was_down, input) &&
        !avm1_broadcast(g_state.mouse_listeners, "onMouseUp", {})) return -1;
    if ((input.pointer_x != g_state.pointer_last_x || input.pointer_y != g_state.pointer_last_y) &&
        !avm1_broadcast(g_state.mouse_listeners, "onMouseMove", {})) return -1;
    if (input.wheel_delta != 0 &&
        !avm1_broadcast(g_state.mouse_listeners, "onMouseWheel",
                        {avm1_number((double)input.wheel_delta), avm1_undefined()})) return -1;
    return avm1_fire_due_timers() ? 0 : -1;
}
} // namespace

extern "C" const char *f3d_compat_report(void)
{
    g_compat_report_text = build_compat_report();
    if (g_avm2_vm) {
        g_compat_report_text += g_avm2_vm->compat_report();
    }
    return g_compat_report_text.c_str();
}

struct V14TreeSnapshot {
    std::vector<std::vector<uint32_t>> children_of;
    std::vector<uint32_t> buttons_paint_order;
    std::vector<uint32_t> clips_paint_order;
    std::vector<uint32_t> focus_paint_order;
    std::vector<uint32_t> pointer_targets;
    size_t legacy_context_count = 0;
    bool initialized = false;
};

namespace {
bool v14_focusable_clip(uint32_t clip_id)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return false;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (!clip.is_v14_node || clip.removed || !clip.visible) return false;
    if (clip.kind == 2) return true;
    if (clip.kind == 4) {
        if (!clip.text_props.selectable) return false;
        const F3DEditTextDef *def = v14_find_edit_text(clip.character_id);
        return !def || !(def->flags & 8);
    }
    return clip.properties.find("tabIndex") != clip.properties.end();
}
}

bool v14_has_hand_cursor(uint32_t clip_id)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return false;
    const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    if (clip.kind == 2) {
        auto property = clip.properties.find("useHandCursor");
        return property == clip.properties.end() || avm1_to_boolean(property->second);
    }
    auto property = clip.properties.find("useHandCursor");
    return property != clip.properties.end() && avm1_to_boolean(property->second);
}

int v14_explicit_tab_index(uint32_t clip_id, bool *has_index)
{
    *has_index = false;
    if (clip_id >= g_state.avm1_movieclips.size()) return 0;
    const auto &properties = g_state.avm1_movieclips[clip_id].properties;
    auto property = properties.find("tabIndex");
    if (property == properties.end() ||
        property->second.type != AVM1ValueType::Number ||
        !isfinite(property->second.number) || property->second.number < 0 ||
        property->second.number > 32767) return 0;
    *has_index = true;
    return (int)property->second.number;
}

void v14_set_focus(uint32_t clip_id)
{
    AVM1Value prev_focus = g_state.selection_focus;
    AVM1Value focus = avm1_undefined();
    if (v14_focusable_clip(clip_id)) {
        focus.type = AVM1ValueType::MovieClip;
        focus.object_id = clip_id;
    }
    g_state.selection_focus = focus;
    g_state.selection_begin = g_state.selection_end = -1;
    if (focus.type == AVM1ValueType::MovieClip &&
        g_state.avm1_movieclips[clip_id].kind == 4) {
        const size_t length = avm1_utf16_units(
            v14_evaluate_edittext(g_state.avm1_movieclips[clip_id])).size();
        g_state.selection_begin = g_state.selection_end =
            (int32_t)std::min<size_t>(length, 1000000);
    }
    if (prev_focus.type != focus.type || prev_focus.object_id != focus.object_id) {
        if (prev_focus.type == AVM1ValueType::MovieClip ||
            prev_focus.type == AVM1ValueType::Object) {
            avm1_call_member(prev_focus, "onKillFocus", {focus});
        }
        if (focus.type == AVM1ValueType::MovieClip) {
            avm1_call_member(focus, "onSetFocus", {prev_focus});
        }
    }
}

int v14_open_text_keyboard(uint32_t clip_id)
{
    if (clip_id >= g_state.avm1_movieclips.size() ||
        g_state.avm1_movieclips[clip_id].kind != 4) return 0;
    AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
    const F3DEditTextDef *def = v14_find_edit_text(clip.character_id);
    if (def) {
        if (def->flags & 16) return 0;
    } else if (clip.text_props.type != "input") {
        return 0;
    }
    if (!v14_focusable_clip(clip_id)) return 0;
    const std::string initial = v14_evaluate_edittext(clip);
    size_t max_chars = clip.text_props.max_chars > 0
        ? (size_t)std::min<int32_t>(clip.text_props.max_chars, 255) : 255;
    std::vector<char> buffer(max_chars + 1, '\0');
    snprintf(buffer.data(), buffer.size(), "%s", initial.c_str());
    const int accepted = f3d_platform_text_input(
        initial.c_str(), buffer.data(), buffer.size(),
        def ? (def->flags & 2) != 0 : clip.text_props.multiline,
        def ? (def->flags & 32) != 0 : false);
    if (accepted <= 0) return accepted;

    std::string edited(buffer.data());
    if (def && !def->variable.empty()) {
        AVM1Value previous_this = g_state.current_this;
        AVM1Value parent = {};
        parent.type = AVM1ValueType::MovieClip;
        parent.object_id = clip.parent_id;
        g_state.current_this = parent;
        const bool stored = avm1_set_variable(def->variable, avm1_string(edited));
        g_state.current_this = previous_this;
        if (!stored) return -1;
        clip.has_text_override = false;
    } else {
        clip.text_override = std::move(edited);
        clip.has_html_text_override = false;
        clip.html_text_override.clear();
        clip.has_text_override = true;
    }
    const size_t caret = avm1_utf16_units(v14_evaluate_edittext(clip)).size();
    g_state.selection_begin = g_state.selection_end =
        (int32_t)std::min<size_t>(caret, 1000000);
    AVM1Value clip_val = {};
    clip_val.type = AVM1ValueType::MovieClip;
    clip_val.object_id = clip_id;
    if (!avm1_call_member(clip_val, "onChanged", {clip_val})) return -1;
    return 1;
}

bool v14_clip_is_focused(const AVM1MovieClip &clip)
{
    return g_state.selection_focus.type == AVM1ValueType::MovieClip &&
        g_state.selection_focus.object_id < g_state.avm1_movieclips.size() &&
        &g_state.avm1_movieclips[g_state.selection_focus.object_id] == &clip;
}

void v14_build_tree_snapshot(V14TreeSnapshot *snap)
{
    const size_t legacy_context_count = g_state.clip_contexts.size();
    const bool reset_all_children =
        !snap->initialized || snap->legacy_context_count != legacy_context_count;
    if (snap->children_of.size() != g_state.avm1_movieclips.size()) {
        snap->children_of.resize(g_state.avm1_movieclips.size());
    }
    if (reset_all_children) {
        for (auto &kids : snap->children_of) kids.clear();
        snap->legacy_context_count = legacy_context_count;
        snap->initialized = true;
    } else {
        if (!snap->children_of.empty()) snap->children_of[0].clear();
        const size_t first_dynamic_id = std::max<size_t>(1, legacy_context_count);
        for (size_t id = first_dynamic_id; id < snap->children_of.size(); ++id) {
            snap->children_of[id].clear();
        }
    }
    snap->buttons_paint_order.clear();
    snap->clips_paint_order.clear();
    snap->focus_paint_order.clear();
    snap->pointer_targets.clear();
    const size_t first_dynamic_id = std::max<size_t>(1, legacy_context_count);
    for (size_t id = first_dynamic_id; id < g_state.avm1_movieclips.size(); ++id) {
        const AVM1MovieClip &mc = g_state.avm1_movieclips[id];
        if (!mc.is_v14_node || mc.removed) continue;
        if (mc.parent_id < snap->children_of.size()) {
            snap->children_of[mc.parent_id].push_back((uint32_t)id);
        }
    }
    auto sort_children = [&](size_t id) {
        auto &kids = snap->children_of[id];
        if (kids.size() > 1) {
            std::sort(kids.begin(), kids.end(), [](uint32_t a, uint32_t b) {
                const int32_t da = g_state.avm1_movieclips[a].depth;
                const int32_t db = g_state.avm1_movieclips[b].depth;
                return da != db ? da < db : a < b;
            });
        }
    };
    if (!snap->children_of.empty()) sort_children(0);
    for (size_t id = first_dynamic_id; id < snap->children_of.size(); ++id) {
        sort_children(id);
    }
    auto walk = [&](auto &self, uint32_t clip_id) -> void {
        if (clip_id >= g_state.avm1_movieclips.size()) return;
        const AVM1MovieClip &mc = g_state.avm1_movieclips[clip_id];
        if (!mc.visible || mc.removed) return;
        if (mc.kind == 2) {
            snap->buttons_paint_order.push_back(clip_id);
            snap->focus_paint_order.push_back(clip_id);
            snap->pointer_targets.push_back(clip_id);
            return;
        }
        if (mc.kind == 4) {
            if (v14_focusable_clip(clip_id)) snap->focus_paint_order.push_back(clip_id);
            snap->pointer_targets.push_back(clip_id);
            return;
        }
        if (mc.kind == 1) {
            snap->clips_paint_order.push_back(clip_id);
            if (v14_focusable_clip(clip_id)) snap->focus_paint_order.push_back(clip_id);
            if (v14_has_hand_cursor(clip_id) || v14_focusable_clip(clip_id))
                snap->pointer_targets.push_back(clip_id);
            for (uint32_t child_id : snap->children_of[clip_id]) {
                self(self, child_id);
            }
        }
    };
    if (!g_state.avm1_movieclips.empty()) {
        walk(walk, 0);
    }
}

bool v14_button_hit_test(uint32_t btn_clip_id, double px, double py)
{
    if (btn_clip_id >= g_state.avm1_movieclips.size()) return false;
    const AVM1MovieClip &btn_mc = g_state.avm1_movieclips[btn_clip_id];
    auto hit_it = btn_mc.properties.find("hitArea");
    if (hit_it != btn_mc.properties.end() &&
        hit_it->second.type == AVM1ValueType::MovieClip &&
        hit_it->second.object_id != btn_clip_id &&
        hit_it->second.object_id < g_state.avm1_movieclips.size()) {
        return v14_hit_test_point(hit_it->second.object_id, px, py);
    }
    const F3DButtonDef *bdef = v14_find_button(btn_mc.character_id);
    if (!bdef) return false;
    uint8_t mask = 0x08;
    bool has_hit = false;
    for (const F3DButtonRecordDef &rec : bdef->records) {
        if (rec.state_mask & 0x08) {
            has_hit = true;
            break;
        }
    }
    if (!has_hit) {
        bool has_up = false;
        for (const F3DButtonRecordDef &rec : bdef->records) {
            if (rec.state_mask & 0x01) {
                has_up = true;
                break;
            }
        }
        mask = has_up ? 0x01 : 0x07;
    }
    const F3DMatrix2D world_m = v14_clip_world_matrix(btn_clip_id);
    for (const F3DButtonRecordDef &rec : bdef->records) {
        if (!(rec.state_mask & mask)) continue;
        const F3DMatrix2D m = v14_compose_matrix(world_m, rec.matrix);
        const double det = (double)m.a * (double)m.d - (double)m.b * (double)m.c;
        if (fabs(det) < 1e-9) continue;
        const double dx = px - (double)m.tx;
        const double dy = py - (double)m.ty;
        const double lx = ((double)m.d * dx - (double)m.c * dy) / det;
        const double ly = (-(double)m.b * dx + (double)m.a * dy) / det;
        if (const F3DGraphicDef *g = v14_find_graphic(rec.character_id)) {
            if (lx >= g->x_min / 20.0 && lx <= g->x_max / 20.0 &&
                ly >= g->y_min / 20.0 && ly <= g->y_max / 20.0) {
                return true;
            }
        } else if (const F3DEditTextDef *et = v14_find_edit_text(rec.character_id)) {
            if (lx >= et->x_min / 20.0 && lx <= et->x_max / 20.0 &&
                ly >= et->y_min / 20.0 && ly <= et->y_max / 20.0) {
                return true;
            }
        } else if (const F3DSpriteDef *sprite = v14_find_sprite(rec.character_id)) {
            std::function<bool(const F3DSpriteDef &, const F3DMatrix2D &, double, double)> sprite_hit;
            sprite_hit = [&](const F3DSpriteDef &sdef, const F3DMatrix2D &parent_m,
                             double local_x, double local_y) {
                if (sdef.frames.empty()) return false;
                const F3DSpriteFrameDef &frame = sdef.frames[0];
                for (const F3DPlacementDef &placement : frame.placements) {
                    if (placement.clip_depth > placement.depth) continue;
                    const F3DMatrix2D placement_m =
                        v14_compose_matrix(parent_m, placement.matrix);
                    if (const F3DGraphicDef *graphic =
                            v14_find_graphic(placement.character_id)) {
                        const double det =
                            (double)placement_m.a * (double)placement_m.d -
                            (double)placement_m.b * (double)placement_m.c;
                        if (fabs(det) < 1e-9) continue;
                        const double dx = local_x - (double)placement_m.tx;
                        const double dy = local_y - (double)placement_m.ty;
                        const double px_local =
                            ((double)placement_m.d * dx -
                             (double)placement_m.c * dy) / det;
                        const double py_local =
                            (-(double)placement_m.b * dx +
                             (double)placement_m.a * dy) / det;
                        if (px_local >= graphic->x_min / 20.0 &&
                            px_local <= graphic->x_max / 20.0 &&
                            py_local >= graphic->y_min / 20.0 &&
                            py_local <= graphic->y_max / 20.0) {
                            return true;
                        }
                    } else if (const F3DEditTextDef *et_child =
                                   v14_find_edit_text(placement.character_id)) {
                        const double det =
                            (double)placement_m.a * (double)placement_m.d -
                            (double)placement_m.b * (double)placement_m.c;
                        if (fabs(det) < 1e-9) continue;
                        const double dx = local_x - (double)placement_m.tx;
                        const double dy = local_y - (double)placement_m.ty;
                        const double px_local =
                            ((double)placement_m.d * dx -
                             (double)placement_m.c * dy) / det;
                        const double py_local =
                            (-(double)placement_m.b * dx +
                             (double)placement_m.a * dy) / det;
                        if (px_local >= et_child->x_min / 20.0 &&
                            px_local <= et_child->x_max / 20.0 &&
                            py_local >= et_child->y_min / 20.0 &&
                            py_local <= et_child->y_max / 20.0) {
                            return true;
                        }
                    } else if (const F3DSpriteDef *nested =
                                   v14_find_sprite(placement.character_id)) {
                        if (sprite_hit(*nested, placement_m, local_x, local_y))
                            return true;
                    }
                }
                return false;
            };
            const F3DMatrix2D identity = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
            if (sprite_hit(*sprite, identity, lx, ly))
                return true;
        }
    }
    return false;
}

uint32_t v14_pointer_target(const V14TreeSnapshot &snap)
{
    for (auto it = snap.pointer_targets.rbegin(); it != snap.pointer_targets.rend(); ++it) {
        const uint32_t clip_id = *it;
        if (clip_id >= g_state.avm1_movieclips.size()) continue;
        if (g_state.avm1_movieclips[clip_id].kind == 2) {
            if (v14_button_hit_test(
                    clip_id, g_state.input.pointer_x, g_state.input.pointer_y))
                return clip_id;
            continue;
        }
        double left, top, right, bottom;
        if (avm1_movieclip_bounds(clip_id, &left, &top, &right, &bottom) &&
            g_state.input.pointer_x >= left && g_state.input.pointer_x <= right &&
            g_state.input.pointer_y >= top && g_state.input.pointer_y <= bottom)
            return clip_id;
    }
    return UINT32_MAX;
}

void v14_focus_next(const V14TreeSnapshot &snap, bool backwards)
{
    std::vector<uint32_t> order = snap.focus_paint_order;
    std::stable_sort(order.begin(), order.end(), [](uint32_t a, uint32_t b) {
        bool a_explicit = false, b_explicit = false;
        const int a_index = v14_explicit_tab_index(a, &a_explicit);
        const int b_index = v14_explicit_tab_index(b, &b_explicit);
        if (a_explicit != b_explicit) return a_explicit;
        return a_explicit && a_index != b_index ? a_index < b_index : false;
    });
    if (order.empty()) {
        g_state.selection_focus = avm1_undefined();
        return;
    }
    const uint32_t current =
        g_state.selection_focus.type == AVM1ValueType::MovieClip
            ? g_state.selection_focus.object_id : UINT32_MAX;
    auto it = std::find(order.begin(), order.end(), current);
    size_t index;
    if (it == order.end()) {
        index = backwards ? order.size() - 1 : 0;
    } else {
        const size_t current_index = (size_t)(it - order.begin());
        index = backwards
            ? (current_index + order.size() - 1) % order.size()
            : (current_index + 1) % order.size();
    }
    v14_set_focus(order[index]);
}

int v14_fire_button_actions(uint32_t btn_clip_id, uint32_t event_mask, uint8_t key_code)
{
    if (btn_clip_id >= g_state.avm1_movieclips.size()) return 0;
    const AVM1MovieClip &btn_mc = g_state.avm1_movieclips[btn_clip_id];
    if (btn_mc.removed) return 0;
    const F3DButtonDef *bdef = v14_find_button(btn_mc.character_id);
    if (!bdef) return 0;
    const uint32_t target_id =
        btn_mc.parent_id < g_state.avm1_movieclips.size() ? btn_mc.parent_id : 0;
    AVM1Value context = {};
    context.type = AVM1ValueType::MovieClip;
    context.object_id = target_id;
    for (const F3DClipContext::EventScript &ev : bdef->actions) {
        const uint32_t matched = ev.event_flags & event_mask;
        if (!ev.executable || !matched) continue;
        if (matched == F3D_CLIP_EVENT_KEY_PRESS &&
            (!key_code || ev.key_code != key_code)) continue;
        F3DFrame::ActionScript script = {};
        script.flags = ev.executable;
        script.context_id = (uint16_t)std::min<uint32_t>(target_id, 0xFFFF);
        script.context_frame =
            (uint16_t)g_state.avm1_movieclips[target_id].current_frame;
        script.bytecode_ref = &ev.bytecode;
        if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
            return -1;
    }
    return 0;
}

int v14_fire_clips_event(const std::vector<uint32_t> &clips, uint32_t event_mask,
                         uint8_t key_code)
{
    for (uint32_t clip_id : clips) {
        if (clip_id >= g_state.avm1_movieclips.size() ||
            g_state.avm1_movieclips[clip_id].removed) continue;
        AVM1Value context = {};
        context.type = AVM1ValueType::MovieClip;
        context.object_id = clip_id;
        const auto &src_events = g_state.avm1_movieclips[clip_id].dynamic_events;
        if (!src_events.empty()) {
            std::vector<F3DClipContext::EventScript> events;
            for (const F3DClipContext::EventScript &ev : src_events) {
                const uint32_t matched = ev.event_flags & event_mask;
                if (!ev.executable || !matched) continue;
                if (matched == F3D_CLIP_EVENT_KEY_PRESS &&
                    (!key_code || ev.key_code != key_code)) continue;
                events.push_back(ev);
            }
            for (const F3DClipContext::EventScript &ev : events) {
                F3DFrame::ActionScript script = {};
                script.flags = ev.executable;
                script.context_id = (uint16_t)std::min<uint32_t>(clip_id, 0xFFFF);
                script.context_frame =
                    (uint16_t)g_state.avm1_movieclips[clip_id].current_frame;
                script.bytecode_ref = &ev.bytecode;
                if (execute_avm1_action_script(script, NULL, NULL, NULL, &context) != 0)
                    return -1;
                if (clip_id >= g_state.avm1_movieclips.size() ||
                    g_state.avm1_movieclips[clip_id].removed) break;
            }
        }
        if (clip_id >= g_state.avm1_movieclips.size() ||
            g_state.avm1_movieclips[clip_id].removed) continue;
        const auto &props = g_state.avm1_movieclips[clip_id].properties;
        if (!props.empty()) {
            auto enabled_it = props.find("enabled");
            if (enabled_it != props.end() && !avm1_to_boolean(enabled_it->second)) {
                continue;
            }
            static const struct { uint32_t flag; const char *name; } kHandlers[] = {
                {F3D_CLIP_EVENT_PRESS, "onPress"},
                {F3D_CLIP_EVENT_RELEASE, "onRelease"},
                {F3D_CLIP_EVENT_RELEASE_OUTSIDE, "onReleaseOutside"},
                {F3D_CLIP_EVENT_ROLL_OVER, "onRollOver"},
                {F3D_CLIP_EVENT_ROLL_OUT, "onRollOut"},
                {F3D_CLIP_EVENT_DRAG_OVER, "onDragOver"},
                {F3D_CLIP_EVENT_DRAG_OUT, "onDragOut"},
                {F3D_CLIP_EVENT_MOUSE_DOWN, "onMouseDown"},
                {F3D_CLIP_EVENT_MOUSE_UP, "onMouseUp"},
            };
            for (const auto &h : kHandlers) {
                if (!(event_mask & h.flag)) continue;
                auto it = props.find(h.name);
                if (it != props.end() && it->second.type == AVM1ValueType::Function) {
                    AVM1Value fn = it->second;
                    if (!avm1_call_value(fn, context, {}, NULL)) return -1;
                    if (clip_id >= g_state.avm1_movieclips.size() ||
                        g_state.avm1_movieclips[clip_id].removed) break;
                }
            }
        }
    }
    return 0;
}

int v14_dispatch_input_events()
{
    static V14TreeSnapshot snap;
    v14_build_tree_snapshot(&snap);

    const uint32_t pointer_target = v14_pointer_target(snap);
    f3d_platform_set_hand_cursor(
        pointer_target != UINT32_MAX && v14_has_hand_cursor(pointer_target));

    uint32_t top_hit = UINT32_MAX;
    for (auto it = snap.buttons_paint_order.rbegin();
         it != snap.buttons_paint_order.rend(); ++it) {
        if (v14_button_hit_test(*it, g_state.input.pointer_x, g_state.input.pointer_y)) {
            top_hit = *it;
            break;
        }
    }

    std::vector<uint32_t> clip_hits;
    const uint32_t kPointerClipEvents =
        F3D_CLIP_EVENT_ROLL_OVER | F3D_CLIP_EVENT_ROLL_OUT |
        F3D_CLIP_EVENT_DRAG_OVER | F3D_CLIP_EVENT_DRAG_OUT |
        F3D_CLIP_EVENT_PRESS | F3D_CLIP_EVENT_RELEASE |
        F3D_CLIP_EVENT_RELEASE_OUTSIDE;
    for (uint32_t clip_id : snap.clips_paint_order) {
        const AVM1MovieClip &mc = g_state.avm1_movieclips[clip_id];
        bool has_pointer_ev = false;
        for (const F3DClipContext::EventScript &ev : mc.dynamic_events) {
            if (ev.executable && (ev.event_flags & kPointerClipEvents)) {
                has_pointer_ev = true;
                break;
            }
        }
        if (!has_pointer_ev && !mc.properties.empty()) {
            auto enabled_it = mc.properties.find("enabled");
            if (enabled_it == mc.properties.end() || avm1_to_boolean(enabled_it->second)) {
                static const char *const kPointerHandlers[] = {
                    "onPress", "onRelease", "onReleaseOutside",
                    "onRollOver", "onRollOut", "onDragOver", "onDragOut"
                };
                for (const char *hname : kPointerHandlers) {
                    auto it = mc.properties.find(hname);
                    if (it != mc.properties.end() && it->second.type == AVM1ValueType::Function) {
                        has_pointer_ev = true;
                        break;
                    }
                }
            }
        }
        if (!has_pointer_ev) continue;
        double left, top, right, bottom;
        if (avm1_movieclip_bounds(clip_id, &left, &top, &right, &bottom) &&
            g_state.input.pointer_x >= left && g_state.input.pointer_x <= right &&
            g_state.input.pointer_y >= top && g_state.input.pointer_y <= bottom) {
            clip_hits.push_back(clip_id);
        }
    }

    std::vector<uint32_t> roll_over_clips;
    std::vector<uint32_t> roll_out_clips;
    for (uint32_t clip_id : clip_hits) {
        if (std::find(g_state.hovered_v14_clips.begin(),
                      g_state.hovered_v14_clips.end(), clip_id) ==
            g_state.hovered_v14_clips.end()) {
            roll_over_clips.push_back(clip_id);
        }
    }
    for (uint32_t clip_id : g_state.hovered_v14_clips) {
        if (std::find(clip_hits.begin(), clip_hits.end(), clip_id) == clip_hits.end()) {
            roll_out_clips.push_back(clip_id);
        }
    }
    if (v14_fire_clips_event(roll_over_clips, F3D_CLIP_EVENT_ROLL_OVER, 0) != 0 ||
        v14_fire_clips_event(roll_out_clips, F3D_CLIP_EVENT_ROLL_OUT, 0) != 0) {
        return -1;
    }
    g_state.hovered_v14_clips = clip_hits;

    if (g_state.pointer_was_down && g_state.input.pointer_down) {
        std::vector<uint32_t> drag_over_clips;
        std::vector<uint32_t> drag_out_clips;
        for (uint32_t clip_id : clip_hits) {
            if (std::find(g_state.drag_hovered_v14_clips.begin(),
                          g_state.drag_hovered_v14_clips.end(), clip_id) ==
                g_state.drag_hovered_v14_clips.end()) {
                drag_over_clips.push_back(clip_id);
            }
        }
        for (uint32_t clip_id : g_state.drag_hovered_v14_clips) {
            if (std::find(clip_hits.begin(), clip_hits.end(), clip_id) == clip_hits.end()) {
                drag_out_clips.push_back(clip_id);
            }
        }
        if (v14_fire_clips_event(drag_over_clips, F3D_CLIP_EVENT_DRAG_OVER, 0) != 0 ||
            v14_fire_clips_event(drag_out_clips, F3D_CLIP_EVENT_DRAG_OUT, 0) != 0) {
            return -1;
        }
    }
    if (g_state.input.pointer_down) {
        g_state.drag_hovered_v14_clips = clip_hits;
    } else {
        g_state.drag_hovered_v14_clips.clear();
    }

    uint32_t prev_hover =
        g_state.hovered_v14_buttons.empty() ? UINT32_MAX : g_state.hovered_v14_buttons[0];
    uint32_t pressed_btn =
        g_state.pressed_v14_buttons.empty() ? UINT32_MAX : g_state.pressed_v14_buttons[0];

    if (prev_hover != top_hit) {
        if (prev_hover != UINT32_MAX && prev_hover < g_state.avm1_movieclips.size()) {
            g_state.avm1_movieclips[prev_hover].button_state = 0;
            const uint32_t mask = (g_state.pointer_was_down && pressed_btn == prev_hover)
                ? F3D_CLIP_EVENT_DRAG_OUT
                : F3D_CLIP_EVENT_ROLL_OUT;
            if (v14_fire_button_actions(prev_hover, mask, 0) != 0) return -1;
        }
        if (top_hit != UINT32_MAX && top_hit < g_state.avm1_movieclips.size()) {
            const bool is_drag_over = g_state.pointer_was_down && pressed_btn == top_hit;
            g_state.avm1_movieclips[top_hit].button_state = is_drag_over ? 2 : 1;
            const uint32_t mask = is_drag_over
                ? F3D_CLIP_EVENT_DRAG_OVER
                : F3D_CLIP_EVENT_ROLL_OVER;
            if (v14_fire_button_actions(top_hit, mask, 0) != 0) return -1;
        }
    }
    g_state.hovered_v14_buttons.clear();
    if (top_hit != UINT32_MAX) g_state.hovered_v14_buttons.push_back(top_hit);

    for (unsigned code = 1; code < 256; ++code) {
        if (g_state.input.key_pressed[code]) {
            if (code == 9) v14_focus_next(snap, g_state.input.key_down[16] != 0);
            if (!g_state.input.pointer_pressed && (code == 13 || code == 32) &&
                g_state.selection_focus.type == AVM1ValueType::MovieClip &&
                g_state.selection_focus.object_id < g_state.avm1_movieclips.size() &&
                v14_open_text_keyboard(g_state.selection_focus.object_id) < 0)
                return -1;
            for (uint32_t btn_id : snap.buttons_paint_order) {
                if (v14_fire_button_actions(btn_id, F3D_CLIP_EVENT_KEY_PRESS,
                                            (uint8_t)code) != 0) return -1;
            }
            if (v14_fire_clips_event(snap.clips_paint_order,
                                     F3D_CLIP_EVENT_KEY_DOWN | F3D_CLIP_EVENT_KEY_PRESS,
                                     (uint8_t)code) != 0) return -1;
        }
        if (g_state.input.key_released[code] &&
            v14_fire_clips_event(snap.clips_paint_order, F3D_CLIP_EVENT_KEY_UP,
                                 (uint8_t)code) != 0) return -1;
    }

    if (g_state.input.pointer_pressed) {
        if (pointer_target != UINT32_MAX &&
            v14_focusable_clip(pointer_target)) {
            v14_set_focus(pointer_target);
            if (v14_open_text_keyboard(pointer_target) < 0) return -1;
        } else {
            g_state.selection_focus = avm1_undefined();
            g_state.selection_begin = g_state.selection_end = -1;
        }
        if (v14_fire_clips_event(snap.clips_paint_order, F3D_CLIP_EVENT_MOUSE_DOWN, 0) != 0)
            return -1;
        g_state.pressed_v14_clips = clip_hits;
        if (v14_fire_clips_event(g_state.pressed_v14_clips,
                                 F3D_CLIP_EVENT_PRESS, 0) != 0) return -1;
        g_state.pressed_v14_buttons.clear();
        if (top_hit != UINT32_MAX && top_hit < g_state.avm1_movieclips.size()) {
            g_state.pressed_v14_buttons.push_back(top_hit);
            g_state.avm1_movieclips[top_hit].button_state = 2;
            if (v14_fire_button_actions(top_hit, F3D_CLIP_EVENT_PRESS, 0) != 0) return -1;
        }
    }
    if (f3d_pointer_released(g_state.pointer_was_down, g_state.input)) {
        if (v14_fire_clips_event(snap.clips_paint_order, F3D_CLIP_EVENT_MOUSE_UP, 0) != 0)
            return -1;
        std::vector<uint32_t> released_clips;
        std::vector<uint32_t> released_outside_clips;
        for (uint32_t clip_id : g_state.pressed_v14_clips) {
            if (std::find(clip_hits.begin(), clip_hits.end(), clip_id) != clip_hits.end()) {
                released_clips.push_back(clip_id);
            } else {
                released_outside_clips.push_back(clip_id);
            }
        }
        g_state.pressed_v14_clips.clear();
        if (v14_fire_clips_event(released_clips, F3D_CLIP_EVENT_RELEASE, 0) != 0 ||
            v14_fire_clips_event(released_outside_clips,
                                 F3D_CLIP_EVENT_RELEASE_OUTSIDE, 0) != 0) return -1;
        const auto pressed_copy = g_state.pressed_v14_buttons;
        g_state.pressed_v14_buttons.clear();
        for (uint32_t btn_id : pressed_copy) {
            if (btn_id >= g_state.avm1_movieclips.size()) continue;
            if (btn_id == top_hit) {
                g_state.avm1_movieclips[btn_id].button_state = 1;
                if (v14_fire_button_actions(btn_id, F3D_CLIP_EVENT_RELEASE, 0) != 0) return -1;
            } else {
                g_state.avm1_movieclips[btn_id].button_state = 0;
                if (v14_fire_button_actions(btn_id, F3D_CLIP_EVENT_RELEASE_OUTSIDE, 0) != 0)
                    return -1;
            }
        }
    }
    if (g_state.input.pointer_x != g_state.pointer_last_x ||
        g_state.input.pointer_y != g_state.pointer_last_y) {
        if (v14_fire_clips_event(snap.clips_paint_order, F3D_CLIP_EVENT_MOUSE_MOVE, 0) != 0)
            return -1;
    }

    for (uint32_t btn_id : snap.buttons_paint_order) {
        if (btn_id >= g_state.avm1_movieclips.size()) continue;
        const bool is_pressed = !g_state.pressed_v14_buttons.empty() &&
                                g_state.pressed_v14_buttons[0] == btn_id;
        if (is_pressed && btn_id == top_hit) {
            g_state.avm1_movieclips[btn_id].button_state = 2;
        } else if (btn_id == top_hit && !g_state.input.pointer_down) {
            g_state.avm1_movieclips[btn_id].button_state = 1;
        } else {
            g_state.avm1_movieclips[btn_id].button_state = 0;
        }
    }
    return 0;
}

void v14_emit_graphic(const F3DGraphicDef &g, const F3DMatrix2D &m,
                      const F3DColorTransform &cx)
{
    uint32_t color = g.is_bitmap ? 0xFFFFFFFFu : g.solid_color;
    color = v14_apply_cxform(color, cx);
    uint32_t alpha = color & 0xFFu;
    if (alpha == 0) return;

    const double x0 = g.x_min / 20.0;
    const double y0 = g.y_min / 20.0;
    const double x1 = g.x_max / 20.0;
    const double y1 = g.y_max / 20.0;
    const double sx[4] = {x0, x1, x0, x1};
    const double sy[4] = {y0, y0, y1, y1};

    F3DRect rect = {};
    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();
    for (int i = 0; i < 4; ++i) {
        const double tx = (double)m.a * sx[i] + (double)m.c * sy[i] + (double)m.tx;
        const double ty = (double)m.b * sx[i] + (double)m.d * sy[i] + (double)m.ty;
        rect.points[i * 2] = (float)tx;
        rect.points[i * 2 + 1] = (float)ty;
        min_x = std::min(min_x, tx);
        min_y = std::min(min_y, ty);
        max_x = std::max(max_x, tx);
        max_y = std::max(max_y, ty);
    }
    min_x = std::max(-10000000.0, std::min(10000000.0, min_x));
    max_x = std::max(-10000000.0, std::min(10000000.0, max_x));
    min_y = std::max(-10000000.0, std::min(10000000.0, min_y));
    max_y = std::max(-10000000.0, std::min(10000000.0, max_y));
    rect.x = (int32_t)floor(min_x);
    rect.y = (int32_t)floor(min_y);
    rect.width = std::max<int32_t>(1, (int32_t)ceil(max_x) - rect.x);
    rect.height = std::max<int32_t>(1, (int32_t)ceil(max_y) - rect.y);
    rect.color = color;
    rect.is_bitmap = g.is_bitmap;
    rect.bitmap_format = g.bitmap_format;
    rect.bitmap_id = g.bitmap_id;
    rect.is_polygon = (fabsf(m.b) > 1e-4f || fabsf(m.c) > 1e-4f ||
                       m.a < 0.0f || m.d < 0.0f) ? 1 : 0;
    if (rect.is_bitmap) {
        f3d_platform_draw_bitmap(rect.bitmap_id, rect.bitmap_format, &rect,
                                 bitmap_asset_root(rect.bitmap_id),
                                 bitmap_asset_file_id(rect.bitmap_id));
    } else {
        f3d_platform_draw_rect(&rect);
    }
}

void v14_emit_edittext(const AVM1MovieClip &node, const F3DEditTextDef &et,
                       const F3DMatrix2D &m, const F3DColorTransform &cx)
{
    std::string text = (node.kind == 4) ? v14_evaluate_edittext(node) : et.initial_text;
    if (et.flags & 32) {
        text.assign(avm1_utf16_units(text).size(), '*');
    }
    if (text.empty() && !(et.flags & 1)) return;
    uint32_t color = v14_apply_cxform(et.color, cx);
    if ((color & 0xFFu) == 0) return;

    const double x0 = et.x_min / 20.0;
    const double y0 = et.y_min / 20.0;
    const double x1 = et.x_max / 20.0;
    const double y1 = et.y_max / 20.0;
    const double sx[4] = {x0, x1, x0, x1};
    const double sy[4] = {y0, y0, y1, y1};
    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();
    for (int i = 0; i < 4; ++i) {
        const double tx = (double)m.a * sx[i] + (double)m.c * sy[i] + (double)m.tx;
        const double ty = (double)m.b * sx[i] + (double)m.d * sy[i] + (double)m.ty;
        min_x = std::min(min_x, tx);
        min_y = std::min(min_y, ty);
        max_x = std::max(max_x, tx);
        max_y = std::max(max_y, ty);
    }
    F3DTextDraw td = {};
    td.x = (int32_t)floor(min_x);
    td.y = (int32_t)floor(min_y);
    td.width = std::max<int32_t>(1, (int32_t)ceil(max_x - min_x));
    td.height = std::max<int32_t>(1, (int32_t)ceil(max_y - min_y));
    const float font_height = node.text_props.font_height_is_set
        ? node.text_props.font_height : et.font_height;
    const float leading = node.text_props.leading_is_set
        ? node.text_props.leading : et.leading;
    const char *font_face = node.text_props.font_is_set
        ? node.text_props.font.c_str() : et.font_face.c_str();
    const float text_scale = hypotf(m.c, m.d);
    td.font_height = std::max(4.0f, font_height * text_scale);
    td.leading = leading * text_scale;
    td.color = color;
    td.align = et.align;
    td.flags = et.flags;
    td.focused = v14_clip_is_focused(node) ? 1 : 0;
    td.scroll_v = std::max<int32_t>(1, node.text_props.scroll_v);
    td.bold = node.text_props.bold ? 1 : 0;
    td.italic = node.text_props.italic ? 1 : 0;
    td.underline = node.text_props.underline ? 1 : 0;
    td.font_face = font_face;
    td.text = text.c_str();
    f3d_platform_draw_text(&td);
}

void v14_emit_draw_state(const AVM1DrawState &ds, const F3DMatrix2D &m, const F3DColorTransform &cx)
{
    for (const AVM1DrawQuad &q : ds.quads) {
        uint32_t color = v14_apply_cxform(q.color, cx);
        if ((color & 0xFFu) == 0) continue;
        F3DRect rect = {};
        double min_x = std::numeric_limits<double>::infinity();
        double min_y = std::numeric_limits<double>::infinity();
        double max_x = -std::numeric_limits<double>::infinity();
        double max_y = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < 4; ++i) {
            double tx = (double)m.a * q.x[i] + (double)m.c * q.y[i] + (double)m.tx;
            double ty = (double)m.b * q.x[i] + (double)m.d * q.y[i] + (double)m.ty;
            rect.points[i * 2] = (float)tx;
            rect.points[i * 2 + 1] = (float)ty;
            min_x = std::min(min_x, tx);
            min_y = std::min(min_y, ty);
            max_x = std::max(max_x, tx);
            max_y = std::max(max_y, ty);
        }
        rect.x = (int32_t)floor(min_x);
        rect.y = (int32_t)floor(min_y);
        rect.width = std::max<int32_t>(1, (int32_t)ceil(max_x) - rect.x);
        rect.height = std::max<int32_t>(1, (int32_t)ceil(max_y) - rect.y);
        rect.color = color;
        rect.is_polygon = 1;
        f3d_platform_draw_rect(&rect);
    }
}

void v14_emit_dynamic_text(const AVM1MovieClip &node, const F3DMatrix2D &m, const F3DColorTransform &cx)
{
    F3DEditTextDef et = {};
    et.x_min = 0;
    et.y_min = 0;
    et.x_max = (int32_t)llround(node.text_props.width * 20.0);
    et.y_max = (int32_t)llround(node.text_props.height * 20.0);
    et.font_height = node.text_props.font_height;
    et.leading = node.text_props.leading;
    et.font_face = node.text_props.font;
    et.color = node.text_props.color;
    et.align = node.text_props.align;
    et.flags = node.text_props.border ? 1 : 0;
    if (node.text_props.multiline) et.flags |= 2;
    if (node.text_props.word_wrap) et.flags |= 4;
    et.variable = node.text_props.variable;
    if (node.text_props.background) {
        F3DRect bg = {};
        bg.x = (int32_t)floor(m.tx);
        bg.y = (int32_t)floor(m.ty);
        bg.width = std::max<int32_t>(1, (int32_t)ceil(node.text_props.width * hypotf(m.a, m.b)));
        bg.height = std::max<int32_t>(1, (int32_t)ceil(node.text_props.height * hypotf(m.c, m.d)));
        bg.color = v14_apply_cxform(node.text_props.background_color, cx);
        if ((bg.color & 0xFFu) != 0) f3d_platform_draw_rect(&bg);
    }
    v14_emit_edittext(node, et, m, cx);
}

void v14_emit_button_sprite(const AVM1MovieClip &owner, const F3DSpriteDef &sdef,
                            const F3DMatrix2D &m, const F3DColorTransform &cx, int depth_guard,
                            bool clip_enabled, int32_t clip_x, int32_t clip_y,
                            int32_t clip_w, int32_t clip_h)
{
    if (depth_guard > 8 || sdef.frames.empty()) return;
    // Only animate button sprites that have no frame-0 ActionScript (like stop());
    // otherwise multi-frame skin/state sprites would strobe rapidly on every tick.
    const bool allow_anim = sdef.frames.size() > 1 && sdef.frames[0].action_scripts.empty();
    const size_t frame_idx = allow_anim
        ? ((size_t)g_state.v14_button_anim_tick % sdef.frames.size())
        : 0;
    std::vector<const F3DPlacementDef *> items;
    for (const F3DPlacementDef &p : sdef.frames[frame_idx].placements) {
        if (p.character_id != 0) items.push_back(&p);
    }
    std::sort(items.begin(), items.end(),
              [](const F3DPlacementDef *a, const F3DPlacementDef *b) {
                  return a->depth < b->depth;
              });
    struct BtnMaskBounds {
        uint16_t depth;
        uint16_t clip_depth;
        bool valid;
        int32_t left;
        int32_t top;
        int32_t right;
        int32_t bottom;
    };
    std::vector<BtnMaskBounds> masks;
    for (const F3DPlacementDef *p : items) {
        if (p->clip_depth <= p->depth) continue;
        const F3DMatrix2D pm = v14_compose_matrix(m, p->matrix);
        double ml = 0, mt = 0, mr = 0, mb = 0;
        bool found = false;
        if (const F3DGraphicDef *g = v14_find_graphic(p->character_id)) {
            const double xs[4] = {g->x_min / 20.0, g->x_max / 20.0, g->x_min / 20.0, g->x_max / 20.0};
            const double ys[4] = {g->y_min / 20.0, g->y_min / 20.0, g->y_max / 20.0, g->y_max / 20.0};
            ml = mt = std::numeric_limits<double>::infinity();
            mr = mb = -std::numeric_limits<double>::infinity();
            for (int i = 0; i < 4; ++i) {
                const double tx = (double)pm.a * xs[i] + (double)pm.c * ys[i] + (double)pm.tx;
                const double ty = (double)pm.b * xs[i] + (double)pm.d * ys[i] + (double)pm.ty;
                ml = std::min(ml, tx); mr = std::max(mr, tx);
                mt = std::min(mt, ty); mb = std::max(mb, ty);
            }
            found = ml <= mr && mt <= mb;
        }
        masks.push_back({
            p->depth, p->clip_depth, found,
            (int32_t)floor(ml), (int32_t)floor(mt),
            (int32_t)ceil(mr), (int32_t)ceil(mb)
        });
    }
    bool cur_clip_enabled = clip_enabled;
    int32_t cur_x = clip_x, cur_y = clip_y, cur_w = clip_w, cur_h = clip_h;
    for (const F3DPlacementDef *p : items) {
        if (p->clip_depth > p->depth) continue;
        bool item_clip_enabled = clip_enabled;
        int32_t ix = clip_x, iy = clip_y, iw = clip_w, ih = clip_h;
        for (const BtnMaskBounds &mask : masks) {
            if (mask.depth >= p->depth || p->depth > mask.clip_depth) continue;
            if (!mask.valid) {
                item_clip_enabled = true;
                iw = 0; ih = 0;
                break;
            }
            if (!item_clip_enabled) {
                ix = mask.left; iy = mask.top;
                iw = std::max<int32_t>(0, mask.right - mask.left);
                ih = std::max<int32_t>(0, mask.bottom - mask.top);
                item_clip_enabled = true;
            } else {
                const int32_t r = std::min(ix + iw, mask.right);
                const int32_t b = std::min(iy + ih, mask.bottom);
                ix = std::max(ix, mask.left);
                iy = std::max(iy, mask.top);
                iw = std::max<int32_t>(0, r - ix);
                ih = std::max<int32_t>(0, b - iy);
            }
        }
        if (item_clip_enabled && (iw <= 0 || ih <= 0)) continue;
        if (item_clip_enabled != cur_clip_enabled ||
            (item_clip_enabled && (ix != cur_x || iy != cur_y || iw != cur_w || ih != cur_h))) {
            f3d_platform_set_clip_rect(item_clip_enabled, ix, iy, iw, ih);
            cur_clip_enabled = item_clip_enabled;
            cur_x = ix; cur_y = iy; cur_w = iw; cur_h = ih;
        }
        const F3DMatrix2D pm = v14_compose_matrix(m, p->matrix);
        const F3DColorTransform pcx = v14_compose_cxform(cx, p->cxform);
        if (const F3DGraphicDef *g = v14_find_graphic(p->character_id)) {
            v14_emit_graphic(*g, pm, pcx);
        } else if (const F3DEditTextDef *et = v14_find_edit_text(p->character_id)) {
            v14_emit_edittext(owner, *et, pm, pcx);
        } else if (const F3DSpriteDef *child_sdef = v14_find_sprite(p->character_id)) {
            v14_emit_button_sprite(owner, *child_sdef, pm, pcx, depth_guard + 1,
                                   item_clip_enabled, ix, iy, iw, ih);
            cur_clip_enabled = item_clip_enabled;
            cur_x = ix; cur_y = iy; cur_w = iw; cur_h = ih;
        }
    }
    if (cur_clip_enabled != clip_enabled ||
        (cur_clip_enabled && (cur_x != clip_x || cur_y != clip_y ||
                              cur_w != clip_w || cur_h != clip_h))) {
        f3d_platform_set_clip_rect(clip_enabled, clip_x, clip_y, clip_w, clip_h);
    }
}

void v14_render_node(uint32_t clip_id, const F3DMatrix2D &parent_m,
                     const F3DColorTransform &parent_cx,
                     const std::vector<std::vector<uint32_t>> &children_of,
                     bool clip_enabled, int32_t clip_x, int32_t clip_y,
                     int32_t clip_w, int32_t clip_h)
{
    if (clip_id >= g_state.avm1_movieclips.size()) return;
    const AVM1MovieClip &node = g_state.avm1_movieclips[clip_id];
    if (!node.visible || node.removed || node.is_runtime_mask) return;

    const bool parent_clip_enabled = clip_enabled;
    const int32_t parent_clip_x = clip_x, parent_clip_y = clip_y;
    const int32_t parent_clip_w = clip_w, parent_clip_h = clip_h;
    if (node.runtime_mask_clip_id > 0 &&
        node.runtime_mask_clip_id < g_state.avm1_movieclips.size() &&
        !g_state.avm1_movieclips[node.runtime_mask_clip_id].removed) {
        double ml = 0, mt = 0, mr = 0, mb = 0;
        if (!v14_compute_clip_bounds(node.runtime_mask_clip_id, true, true, &ml, &mt, &mr, &mb)) {
            return;
        }
        const int32_t m_left = (int32_t)floor(ml);
        const int32_t m_top = (int32_t)floor(mt);
        const int32_t m_right = (int32_t)ceil(mr);
        const int32_t m_bottom = (int32_t)ceil(mb);
        if (!clip_enabled) {
            clip_x = m_left; clip_y = m_top;
            clip_w = std::max<int32_t>(0, m_right - m_left);
            clip_h = std::max<int32_t>(0, m_bottom - m_top);
            clip_enabled = true;
        } else {
            const int32_t r = std::min(clip_x + clip_w, m_right);
            const int32_t b = std::min(clip_y + clip_h, m_bottom);
            clip_x = std::max(clip_x, m_left);
            clip_y = std::max(clip_y, m_top);
            clip_w = std::max<int32_t>(0, r - clip_x);
            clip_h = std::max<int32_t>(0, b - clip_y);
        }
        if (clip_w <= 0 || clip_h <= 0) return;
        f3d_platform_set_clip_rect(clip_enabled, clip_x, clip_y, clip_w, clip_h);
    }

    const F3DMatrix2D local_m = v14_clip_local_matrix(node);
    F3DMatrix2D world_m =
        (clip_id == 0) ? local_m : v14_compose_matrix(parent_m, local_m);
    if (!node.properties.empty()) {
    auto sr_it = node.properties.find("scrollRect");
    if (sr_it != node.properties.end() && sr_it->second.type == AVM1ValueType::Object &&
        sr_it->second.object_id < g_state.avm1_objects.size()) {
        const auto &sr_props = g_state.avm1_objects[sr_it->second.object_id].properties;
        auto sr_num = [&](const char *k) -> double {
            auto f = sr_props.find(k);
            return f != sr_props.end() ? avm1_to_number(f->second) : 0.0;
        };
        const double sx = sr_num("x"), sy = sr_num("y");
        const double sw = sr_num("width"), sh = sr_num("height");
        if (isfinite(sx) && isfinite(sy) && isfinite(sw) && isfinite(sh) && sw >= 0.0 && sh >= 0.0) {
            const double cx[4] = {sx, sx + sw, sx + sw, sx};
            const double cy[4] = {sy, sy, sy + sh, sy + sh};
            double min_sx = std::numeric_limits<double>::infinity();
            double min_sy = std::numeric_limits<double>::infinity();
            double max_sx = -std::numeric_limits<double>::infinity();
            double max_sy = -std::numeric_limits<double>::infinity();
            for (int ci = 0; ci < 4; ++ci) {
                const double px = world_m.a * cx[ci] + world_m.c * cy[ci] + world_m.tx;
                const double py = world_m.b * cx[ci] + world_m.d * cy[ci] + world_m.ty;
                min_sx = std::min(min_sx, px);
                min_sy = std::min(min_sy, py);
                max_sx = std::max(max_sx, px);
                max_sy = std::max(max_sy, py);
            }
            const int32_t s_left = (int32_t)floor(min_sx);
            const int32_t s_top = (int32_t)floor(min_sy);
            const int32_t s_right = (int32_t)ceil(max_sx);
            const int32_t s_bottom = (int32_t)ceil(max_sy);
            if (!clip_enabled) {
                clip_x = s_left; clip_y = s_top;
                clip_w = std::max<int32_t>(0, s_right - s_left);
                clip_h = std::max<int32_t>(0, s_bottom - s_top);
                clip_enabled = true;
            } else {
                const int32_t r = std::min(clip_x + clip_w, s_right);
                const int32_t b = std::min(clip_y + clip_h, s_bottom);
                clip_x = std::max(clip_x, s_left);
                clip_y = std::max(clip_y, s_top);
                clip_w = std::max<int32_t>(0, r - clip_x);
                clip_h = std::max<int32_t>(0, b - clip_y);
            }
            if (clip_w <= 0 || clip_h <= 0) {
                f3d_platform_set_clip_rect(parent_clip_enabled, parent_clip_x,
                                           parent_clip_y, parent_clip_w, parent_clip_h);
                return;
            }
            f3d_platform_set_clip_rect(clip_enabled, clip_x, clip_y, clip_w, clip_h);
            world_m.tx -= (float)(world_m.a * sx + world_m.c * sy);
            world_m.ty -= (float)(world_m.b * sx + world_m.d * sy);
        }
    }
    }
    F3DColorTransform local_cx = node.placement_cxform;
    if (node.alpha_override) {
        const double alpha_ratio = std::max(0.0, std::min(100.0, node.alpha)) / 100.0;
        local_cx.ma = (int16_t)std::max(-32768, std::min(32767,
            (int)llround(256.0 * alpha_ratio)));
        local_cx.aa = 0;
    }
    if (!node.properties.empty()) {
    auto flt_it = node.properties.find("filters");
    if (flt_it != node.properties.end() && flt_it->second.type == AVM1ValueType::Object &&
        flt_it->second.object_id < g_state.avm1_objects.size()) {
        const AVM1Object &arr = g_state.avm1_objects[flt_it->second.object_id];
        for (size_t fi = 0; fi < 4; ++fi) {
            char ib[8];
            snprintf(ib, sizeof(ib), "%zu", fi);
            auto elem = arr.properties.find(ib);
            if (elem == arr.properties.end() || elem->second.type != AVM1ValueType::Object ||
                elem->second.object_id >= g_state.avm1_objects.size()) continue;
            const AVM1Object &fobj = g_state.avm1_objects[elem->second.object_id];
            if (fobj.native_class == "ColorMatrixFilter") {
                auto mat_p = fobj.properties.find("matrix");
                if (mat_p != fobj.properties.end() && mat_p->second.type == AVM1ValueType::Object &&
                    mat_p->second.object_id < g_state.avm1_objects.size()) {
                    const auto &mp = g_state.avm1_objects[mat_p->second.object_id].properties;
                    auto m_at = [&](const char *k, double def) {
                        auto it = mp.find(k);
                        return it != mp.end() ? avm1_to_number(it->second) : def;
                    };
                    const double r_gain = m_at("0", 1.0) + m_at("1", 0.0) + m_at("2", 0.0) + m_at("3", 0.0);
                    const double g_gain = m_at("5", 0.0) + m_at("6", 1.0) + m_at("7", 0.0) + m_at("8", 0.0);
                    const double b_gain = m_at("10", 0.0) + m_at("11", 0.0) + m_at("12", 1.0) + m_at("13", 0.0);
                    const double a_gain = m_at("15", 0.0) + m_at("16", 0.0) + m_at("17", 0.0) + m_at("18", 1.0);
                    local_cx.mr = (int16_t)std::max(-32768, std::min(32767, (int)llround(local_cx.mr * r_gain)));
                    local_cx.mg = (int16_t)std::max(-32768, std::min(32767, (int)llround(local_cx.mg * g_gain)));
                    local_cx.mb = (int16_t)std::max(-32768, std::min(32767, (int)llround(local_cx.mb * b_gain)));
                    local_cx.ma = (int16_t)std::max(-32768, std::min(32767, (int)llround(local_cx.ma * a_gain)));
                    local_cx.ar = (int16_t)std::max(-32768, std::min(32767, (int)(local_cx.ar + m_at("4", 0.0))));
                    local_cx.ag = (int16_t)std::max(-32768, std::min(32767, (int)(local_cx.ag + m_at("9", 0.0))));
                    local_cx.ab = (int16_t)std::max(-32768, std::min(32767, (int)(local_cx.ab + m_at("14", 0.0))));
                    local_cx.aa = (int16_t)std::max(-32768, std::min(32767, (int)(local_cx.aa + m_at("19", 0.0))));
                }
            }
        }
    }
    }
    const F3DColorTransform world_cx = v14_compose_cxform(parent_cx, local_cx);

    static uint8_t s_v14_blend_mode = F3D_BLEND_NORMAL;
    const uint8_t prev_blend_mode = s_v14_blend_mode;
    uint8_t node_blend_mode = node.blend_mode <= F3D_BLEND_HARDLIGHT
        ? node.blend_mode : prev_blend_mode;
    if (node_blend_mode == F3D_BLEND_NORMAL && prev_blend_mode != F3D_BLEND_NORMAL) {
        node_blend_mode = prev_blend_mode;
    }
    if (!node.properties.empty()) {
        auto bm_it = node.properties.find("blendMode");
        if (bm_it != node.properties.end()) {
            std::string bm;
            if (bm_it->second.type == AVM1ValueType::Number) {
                const int bm_num = (int)bm_it->second.number;
                if (bm_num >= F3D_BLEND_NORMAL && bm_num <= F3D_BLEND_HARDLIGHT) {
                    node_blend_mode = (uint8_t)bm_num;
                }
            } else if (avm1_to_string(bm_it->second, &bm)) {
                if (bm == "normal") node_blend_mode = F3D_BLEND_NORMAL;
                else if (bm == "layer") node_blend_mode = F3D_BLEND_LAYER;
                else if (bm == "multiply") node_blend_mode = F3D_BLEND_MULTIPLY;
                else if (bm == "screen") node_blend_mode = F3D_BLEND_SCREEN;
                else if (bm == "lighten") node_blend_mode = F3D_BLEND_LIGHTEN;
                else if (bm == "darken") node_blend_mode = F3D_BLEND_DARKEN;
                else if (bm == "difference") node_blend_mode = F3D_BLEND_DIFFERENCE;
                else if (bm == "add") node_blend_mode = F3D_BLEND_ADD;
                else if (bm == "subtract") node_blend_mode = F3D_BLEND_SUBTRACT;
                else if (bm == "invert") node_blend_mode = F3D_BLEND_INVERT;
                else if (bm == "alpha") node_blend_mode = F3D_BLEND_ALPHA;
                else if (bm == "erase") node_blend_mode = F3D_BLEND_ERASE;
                else if (bm == "overlay") node_blend_mode = F3D_BLEND_OVERLAY;
                else if (bm == "hardlight") node_blend_mode = F3D_BLEND_HARDLIGHT;
            }
        }
    }
    if (node_blend_mode != prev_blend_mode) {
        s_v14_blend_mode = node_blend_mode;
        f3d_platform_set_blend_mode(node_blend_mode);
    }

    if (node.kind == 3) {
        if (const F3DGraphicDef *g = v14_find_graphic(node.character_id)) {
            v14_emit_graphic(*g, world_m, world_cx);
        }
    } else if (node.kind == 4) {
        if (node.text_props.is_dynamic) {
            v14_emit_dynamic_text(node, world_m, world_cx);
        } else if (const F3DEditTextDef *et = v14_find_edit_text(node.character_id)) {
            v14_emit_edittext(node, *et, world_m, world_cx);
        }
    } else if (node.kind == 2) {
        if (const F3DButtonDef *bdef = v14_find_button(node.character_id)) {
            const uint8_t state_bit = (node.button_state == 2)
                ? 0x04 : ((node.button_state == 1) ? 0x02 : 0x01);
            std::vector<const F3DButtonRecordDef *> recs;
            for (const F3DButtonRecordDef &rec : bdef->records) {
                if (rec.state_mask & state_bit) recs.push_back(&rec);
            }
            if (recs.empty() && state_bit != 0x01) {
                for (const F3DButtonRecordDef &rec : bdef->records) {
                    if (rec.state_mask & 0x01) recs.push_back(&rec);
                }
            }
            std::sort(recs.begin(), recs.end(),
                      [](const F3DButtonRecordDef *a, const F3DButtonRecordDef *b) {
                          return a->depth < b->depth;
                      });
            for (const F3DButtonRecordDef *rec : recs) {
                const F3DMatrix2D rm = v14_compose_matrix(world_m, rec->matrix);
                const F3DColorTransform rcx = v14_compose_cxform(world_cx, rec->cxform);
                if (const F3DGraphicDef *g = v14_find_graphic(rec->character_id)) {
                    v14_emit_graphic(*g, rm, rcx);
                } else if (const F3DEditTextDef *et = v14_find_edit_text(rec->character_id)) {
                    v14_emit_edittext(node, *et, rm, rcx);
                } else if (const F3DSpriteDef *sdef = v14_find_sprite(rec->character_id)) {
                    v14_emit_button_sprite(node, *sdef, rm, rcx, 0,
                                           clip_enabled, clip_x, clip_y, clip_w, clip_h);
                }
            }
        }
    } else {
        if (!node.draw_state.quads.empty()) {
            v14_emit_draw_state(node.draw_state, world_m, world_cx);
        }
        if (node.attached_bitmap.type == AVM1ValueType::Object &&
            node.attached_bitmap.object_id < g_state.avm1_objects.size()) {
            const AVM1Object &bobj = g_state.avm1_objects[node.attached_bitmap.object_id];
            if (bobj.native_class == "BitmapData" && bobj.native_int >= 0 &&
                (size_t)bobj.native_int < g_state.bitmap_datas.size()) {
                const AVM1BitmapData &bmp = g_state.bitmap_datas[(size_t)bobj.native_int];
                if (!bmp.disposed && bmp.backing_bitmap_id != 0) {
                    F3DGraphicDef gd = {};
                    gd.x_min = 0;
                    gd.y_min = 0;
                    gd.x_max = bmp.width * 20;
                    gd.y_max = bmp.height * 20;
                    gd.is_bitmap = 1;
                    gd.bitmap_id = bmp.backing_bitmap_id;
                    gd.bitmap_format = bmp.backing_bitmap_format;
                    v14_emit_graphic(gd, world_m, world_cx);
                }
            }
        }
        struct ClipMaskBounds {
            uint32_t clip_id;
            int32_t depth;
            uint16_t clip_depth;
            bool bounds_computed;
            bool bounds_valid;
            int32_t left;
            int32_t top;
            int32_t right;
            int32_t bottom;
        };
        std::vector<ClipMaskBounds> masks;
        for (uint32_t sibling_id : children_of[clip_id]) {
            if (sibling_id >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &sibling = g_state.avm1_movieclips[sibling_id];
            if (sibling.clip_depth > (uint16_t)std::max<int32_t>(0, sibling.depth)) {
                masks.push_back({
                    sibling_id, sibling.depth, sibling.clip_depth,
                    false, false, 0, 0, 0, 0,
                });
            }
        }
        static int s_stencil_mask_recursion = 0;
        for (uint32_t child_id : children_of[clip_id]) {
            if (child_id >= g_state.avm1_movieclips.size()) continue;
            const AVM1MovieClip &child = g_state.avm1_movieclips[child_id];
            bool child_clip_enabled = clip_enabled;
            int32_t child_x = clip_x, child_y = clip_y;
            int32_t child_w = clip_w, child_h = clip_h;
            std::vector<uint32_t> active_mask_ids;
            for (ClipMaskBounds &mask : masks) {
                if (mask.depth >= child.depth || child.depth > mask.clip_depth) continue;
                if (!mask.bounds_computed) {
                    mask.bounds_computed = true;
                    double l = 0, t = 0, r = 0, b = 0;
                    if (v14_compute_clip_bounds(mask.clip_id, true, true, &l, &t, &r, &b)) {
                        mask.left = (int32_t)floor(l);
                        mask.top = (int32_t)floor(t);
                        mask.right = (int32_t)ceil(r);
                        mask.bottom = (int32_t)ceil(b);
                        mask.bounds_valid = true;
                    }
                }
                if (!mask.bounds_valid) {
                    child_clip_enabled = true;
                    child_w = 0;
                    child_h = 0;
                    break;
                }
                active_mask_ids.push_back(mask.clip_id);
                if (!child_clip_enabled) {
                    child_x = mask.left; child_y = mask.top;
                    child_w = mask.right - mask.left;
                    child_h = mask.bottom - mask.top;
                    child_clip_enabled = true;
                } else {
                    int32_t right = std::min(child_x + child_w, mask.right);
                    int32_t bottom = std::min(child_y + child_h, mask.bottom);
                    child_x = std::max(child_x, mask.left);
                    child_y = std::max(child_y, mask.top);
                    child_w = std::max<int32_t>(0, right - child_x);
                    child_h = std::max<int32_t>(0, bottom - child_y);
                }
            }
            if (child.clip_depth > (uint16_t)std::max<int32_t>(0, child.depth)) continue;
            if (child_clip_enabled && (child_w <= 0 || child_h <= 0)) continue;
            if (child_clip_enabled != clip_enabled ||
                (child_clip_enabled && (child_x != clip_x || child_y != clip_y ||
                                        child_w != clip_w || child_h != clip_h))) {
                f3d_platform_set_clip_rect(child_clip_enabled, child_x, child_y, child_w, child_h);
            }
            const bool use_stencil = f3d_platform_supports_stencil() &&
                                     !active_mask_ids.empty() &&
                                     s_stencil_mask_recursion == 0;
            if (use_stencil) {
                ++s_stencil_mask_recursion;
                for (uint32_t mask_id : active_mask_ids) {
                    f3d_platform_stencil_begin_mask();
                    v14_render_node(mask_id, world_m, world_cx, children_of,
                                    child_clip_enabled, child_x, child_y, child_w, child_h);
                    f3d_platform_stencil_apply_mask();
                }
            }
            v14_render_node(child_id, world_m, world_cx, children_of,
                            child_clip_enabled, child_x, child_y, child_w, child_h);
            if (use_stencil) {
                for (size_t mi = active_mask_ids.size(); mi > 0; --mi) {
                    f3d_platform_stencil_end_mask();
                    v14_render_node(active_mask_ids[mi - 1], world_m, world_cx, children_of,
                                    child_clip_enabled, child_x, child_y, child_w, child_h);
                    f3d_platform_stencil_close_mask();
                }
                --s_stencil_mask_recursion;
            }
        }
        f3d_platform_set_clip_rect(clip_enabled, clip_x, clip_y, clip_w, clip_h);
    }
    if (clip_enabled != parent_clip_enabled ||
        (clip_enabled && (clip_x != parent_clip_x || clip_y != parent_clip_y ||
                          clip_w != parent_clip_w || clip_h != parent_clip_h))) {
        f3d_platform_set_clip_rect(parent_clip_enabled, parent_clip_x, parent_clip_y,
                                   parent_clip_w, parent_clip_h);
    }
    if (s_v14_blend_mode != prev_blend_mode) {
        s_v14_blend_mode = prev_blend_mode;
        f3d_platform_set_blend_mode(prev_blend_mode);
    }
}

void v14_render_tree()
{
    static V14TreeSnapshot snap;
    v14_build_tree_snapshot(&snap);
    const F3DMatrix2D id_m = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    const F3DColorTransform id_cx = {256, 256, 256, 256, 0, 0, 0, 0};
    f3d_platform_set_clip_rect(false, 0, 0, 0, 0);
    f3d_platform_set_blend_mode(F3D_BLEND_NORMAL);
    v14_render_node(0, id_m, id_cx, snap.children_of, false, 0, 0, 0, 0);
    f3d_platform_set_blend_mode(F3D_BLEND_NORMAL);
    f3d_platform_set_clip_rect(false, 0, 0, 0, 0);
}

static int run_impl(void)
{
    if (!g_state.initialized || !g_state.movie_loaded) {
        set_error("Le moteur doit être initialisé avec un film avant f3d_run");
        return -1;
    }
    if (g_state.hooks.on_init) {
        g_state.hooks.on_init();
    }
    if (process_pending_frame() != 0) {
        finish_run();
        g_state.initialized = false;
        return -1;
    }
    for (uint32_t nested_depth = 0;
         nested_depth < 8 && !g_pending_nested_movie_path.empty();
         ++nested_depth) {
        // Loader.complete/init callbacks belong to the parent preloader. Let
        // them run before a preconverted game SWF becomes the active timeline.
        if (g_avm2_vm) g_avm2_vm->dispatch_pending_events();
        std::string nested_path = std::move(g_pending_nested_movie_path);
        g_pending_nested_movie_path.clear();
        if (load_movie_impl(nested_path.c_str()) != 0 || process_pending_frame() != 0) {
            finish_run();
            g_state.initialized = false;
            return -1;
        }
    }
    persist_live_compat_report();

    double frame_duration_ms = 1000.0 / std::max(1.0f, g_state.movie_frame_rate);
    double frame_remainder_ms = 0.0;
    uint32_t compat_flush_frames = 0;
    std::vector<int32_t> active_clip_lookup(g_state.avm1_movieclips.size(), -1);
    while (!g_state.input.quit) {
        if (process_pending_frame() != 0) {
            finish_run();
            g_state.initialized = false;
            return -1;
        }
        if (!g_pending_nested_movie_path.empty()) {
            uint32_t nested_depth = 0;
            while (nested_depth++ < 8 && !g_pending_nested_movie_path.empty()) {
                if (g_avm2_vm) g_avm2_vm->dispatch_pending_events();
                std::string nested_path = std::move(g_pending_nested_movie_path);
                g_pending_nested_movie_path.clear();
                if (load_movie_impl(nested_path.c_str()) != 0 || process_pending_frame() != 0) {
                    finish_run();
                    g_state.initialized = false;
                    return -1;
                }
            }
            active_clip_lookup.assign(g_state.avm1_movieclips.size(), -1);
            frame_duration_ms = 1000.0 / std::max(1.0f, g_state.movie_frame_rate);
            frame_remainder_ms = 0.0;
        }
        f3d_platform_poll(&g_state.input);
        if (g_state.input.quit) break;
        if (f3d_platform_is_paused()) {
            const uint32_t background =
                g_state.current_frame < g_state.frames.size()
                    ? g_state.frames[g_state.current_frame].background_color
                    : 0x000000FFu;
            f3d_platform_begin_frame(background);
            f3d_platform_set_runtime_timings(
                0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
            f3d_platform_end_frame();
            f3d_platform_sleep(16);
            continue;
        }
        const uint32_t action_start = f3d_platform_milliseconds();
        g_state.avm1_frame_instruction_count = 0;
        g_state.avm1_frame_script_call_count = 0;
        g_state.avm1_frame_vm_time_ms = 0;
        g_state.avm1_frame_input_time_ms = 0;
        g_state.avm1_frame_update_time_ms = 0;
        g_state.avm1_frame_max_script_instructions = 0;
        g_state.avm1_frame_max_script_context = 0;
        g_state.avm1_frame_max_script_frame = 0;
        if (dispatch_input_listeners() != 0) {
            finish_run();
            g_state.initialized = false;
            return -1;
        }
        if (g_state.has_v14_tree) {
            if (v14_dispatch_input_events() != 0) {
                finish_run();
                g_state.initialized = false;
                return -1;
            }
        } else {
            std::vector<uint16_t> pointer_hits = pointer_hit_contexts();
        std::vector<uint16_t> roll_over_contexts;
        std::vector<uint16_t> roll_out_contexts;
        for (uint16_t context_id : pointer_hits) {
            if (std::find(g_state.hovered_clip_contexts.begin(),
                          g_state.hovered_clip_contexts.end(), context_id) ==
                g_state.hovered_clip_contexts.end()) roll_over_contexts.push_back(context_id);
        }
        for (uint16_t context_id : g_state.hovered_clip_contexts) {
            if (std::find(pointer_hits.begin(), pointer_hits.end(), context_id) ==
                pointer_hits.end()) roll_out_contexts.push_back(context_id);
        }
        if (!roll_over_contexts.empty() &&
            dispatch_clip_events(F3D_CLIP_EVENT_ROLL_OVER,
                                 &roll_over_contexts, true) != 0) return -1;
        if (!roll_out_contexts.empty() &&
            dispatch_clip_events(F3D_CLIP_EVENT_ROLL_OUT,
                                 &roll_out_contexts, false, false, 0, true) != 0) return -1;
        g_state.hovered_clip_contexts = pointer_hits;
        if (g_state.pointer_was_down && g_state.input.pointer_down) {
            std::vector<uint16_t> drag_over_contexts;
            std::vector<uint16_t> drag_out_contexts;
            for (uint16_t context_id : pointer_hits) {
                if (std::find(g_state.drag_hovered_clip_contexts.begin(),
                              g_state.drag_hovered_clip_contexts.end(), context_id) ==
                    g_state.drag_hovered_clip_contexts.end()) drag_over_contexts.push_back(context_id);
            }
            for (uint16_t context_id : g_state.drag_hovered_clip_contexts) {
                if (std::find(pointer_hits.begin(), pointer_hits.end(), context_id) ==
                    pointer_hits.end()) drag_out_contexts.push_back(context_id);
            }
            if (!drag_over_contexts.empty() &&
                dispatch_clip_events(F3D_CLIP_EVENT_DRAG_OVER,
                                     &drag_over_contexts, true) != 0) return -1;
            if (!drag_out_contexts.empty() &&
                dispatch_clip_events(F3D_CLIP_EVENT_DRAG_OUT,
                                     &drag_out_contexts, false, false, 0, true) != 0) return -1;
        }
        if (g_state.input.pointer_down) g_state.drag_hovered_clip_contexts = pointer_hits;
        else g_state.drag_hovered_clip_contexts.clear();
        for (unsigned code = 1; code < 256; ++code) {
            if (g_state.input.key_pressed[code] &&
                dispatch_clip_events(F3D_CLIP_EVENT_KEY_DOWN |
                                     F3D_CLIP_EVENT_KEY_PRESS, NULL, false, false,
                                     (uint8_t)code) != 0) return -1;
            if (g_state.input.key_released[code] &&
                dispatch_clip_events(F3D_CLIP_EVENT_KEY_UP, NULL, false, false,
                                     (uint8_t)code) != 0) return -1;
        }
        if (g_state.input.pointer_pressed) {
            if (dispatch_clip_events(F3D_CLIP_EVENT_MOUSE_DOWN, NULL, false) != 0) return -1;
            if (dispatch_clip_events(F3D_CLIP_EVENT_PRESS, NULL, true, true) != 0) return -1;
        }
        if (f3d_pointer_released(g_state.pointer_was_down, g_state.input)) {
            if (dispatch_clip_events(F3D_CLIP_EVENT_MOUSE_UP, NULL, false) != 0) return -1;
            if (dispatch_clip_events(F3D_CLIP_EVENT_RELEASE,
                                     &g_state.pressed_clip_contexts, true) != 0) return -1;
            if (dispatch_clip_events(F3D_CLIP_EVENT_RELEASE_OUTSIDE,
                                     &g_state.pressed_clip_contexts, false, false, 0, true) != 0) return -1;
            g_state.pressed_clip_contexts.clear();
        }
        if (g_state.input.pointer_x != g_state.pointer_last_x ||
            g_state.input.pointer_y != g_state.pointer_last_y) {
            if (dispatch_clip_events(F3D_CLIP_EVENT_MOUSE_MOVE, NULL, true) != 0) return -1;
        }
        }
        g_state.pointer_last_x = g_state.input.pointer_x;
        g_state.pointer_last_y = g_state.input.pointer_y;
        g_state.pointer_was_down = g_state.input.pointer_down;
        if (g_state.drag_clip_id >= 0) {
            if ((size_t)g_state.drag_clip_id >= g_state.avm1_movieclips.size() ||
                g_state.avm1_movieclips[(size_t)g_state.drag_clip_id].removed) {
                g_state.drag_clip_id = -1;
            } else {
                AVM1MovieClip &clip = g_state.avm1_movieclips[(size_t)g_state.drag_clip_id];
                double px = (double)g_state.input.pointer_x;
                double py = (double)g_state.input.pointer_y;
                if (g_state.has_v14_tree &&
                    clip.parent_id < g_state.avm1_movieclips.size()) {
                    const F3DMatrix2D inv = v14_invert_matrix(v14_clip_world_matrix(clip.parent_id));
                    const double nx = inv.a * px + inv.c * py + inv.tx;
                    const double ny = inv.b * px + inv.d * py + inv.ty;
                    px = nx;
                    py = ny;
                }
                double x = px + g_state.drag_offset_x;
                double y = py + g_state.drag_offset_y;
                if (g_state.drag_has_bounds) {
                    x = std::max(g_state.drag_min_x, std::min(g_state.drag_max_x, x));
                    y = std::max(g_state.drag_min_y, std::min(g_state.drag_max_y, y));
                }
                clip.x = x; clip.y = y; clip.x_override = clip.y_override = true;
            }
        }
        if (g_state.input.pointer_pressed && g_state.hooks.on_click) {
            g_state.hooks.on_click(g_state.input.pointer_x, g_state.input.pointer_y);
        }
        g_state.avm1_frame_input_time_ms =
            f3d_platform_milliseconds() - action_start;
        if (process_pending_frame() != 0) {
            finish_run();
            g_state.initialized = false;
            return -1;
        }

        bool child_playing = false;
        if (!g_state.playing && !g_state.has_v14_tree) {
            if (!g_state.frames.empty() && g_state.current_frame < g_state.frames.size()) {
                for (uint16_t context_id : g_state.frames[g_state.current_frame].active_contexts) {
                    if (context_id < g_state.avm1_movieclips.size() &&
                        g_state.avm1_movieclips[context_id].playing) {
                        child_playing = true;
                        break;
                    }
                }
            }
            if (!child_playing) {
                for (size_t id = g_state.clip_contexts.size(); id < g_state.avm1_movieclips.size(); ++id) {
                    if (g_state.avm1_movieclips[id].dynamic &&
                        !g_state.avm1_movieclips[id].removed && g_state.avm1_movieclips[id].playing) {
                        child_playing = true;
                        break;
                    }
                }
            }
        }
        uint32_t now = f3d_platform_milliseconds();
        if (g_state.playing || child_playing || g_state.has_v14_tree) {
            uint32_t elapsed = (uint32_t)(now - g_state.last_frame_time);
            double total_ms = (double)elapsed + frame_remainder_ms;
            if (total_ms >= frame_duration_ms) {
                uint32_t steps = (uint32_t)(total_ms / frame_duration_ms);
                if (steps > 2) {
                    steps = 2;
                    g_state.last_frame_time = now;
                    frame_remainder_ms = 0.0;
                } else {
                    g_state.last_frame_time = now;
                    frame_remainder_ms = total_ms - (double)steps * frame_duration_ms;
                }
                for (uint32_t step = 0; step < steps; ++step) {
                    if (g_state.playing && !g_state.root_frame_held && !g_state.root_frame_actions_pending) {
                        g_state.current_frame = (g_state.current_frame + 1) % g_state.frames.size();
                        g_state.root_frame_actions_pending = true;
                    }
                    if (g_state.hooks.on_frame) {
                        g_state.hooks.on_frame();
                    }
                    g_state.frame_actions_pending = true;
                    g_state.animation_tick_pending = true;
                    if (process_pending_frame() != 0) {
                        finish_run();
                        g_state.initialized = false;
                        return -1;
                    }
                    if ((!g_state.playing && !child_playing && !g_state.has_v14_tree) ||
                        g_state.frame_actions_pending) {
                        break;
                    }
                }
            }
        }

        const F3DFrame &frame = g_state.frames[g_state.current_frame];
        const uint32_t action_time =
            f3d_platform_milliseconds() - action_start;
        g_state.avm1_frame_update_time_ms =
            action_time > g_state.avm1_frame_input_time_ms
                ? action_time - g_state.avm1_frame_input_time_ms : 0;
        f3d_platform_begin_frame(frame.background_color);
        const uint32_t render_start = f3d_platform_milliseconds();
        auto render_scene = [&]() {
        if (g_state.has_v14_tree) {
            v14_render_tree();
        } else {
        const AVM1MovieClip &root_clip = g_state.avm1_movieclips[0];
        if (root_clip.visible) {
            const double radians = root_clip.rotation * 3.14159265358979323846 / 180.0;
            const double cosine = cos(radians);
            const double sine = sin(radians);
            const double sx = root_clip.xscale / 100.0;
            const double sy = root_clip.yscale / 100.0;
            if (active_clip_lookup.size() < g_state.avm1_movieclips.size())
                active_clip_lookup.resize(g_state.avm1_movieclips.size(), -1);
            std::fill(active_clip_lookup.begin(), active_clip_lookup.end(), -1);
            static std::vector<F3DFrame::ActiveClip> render_active_clips;
            render_active_clips.assign(frame.active_clips.begin(),
                                       frame.active_clips.end());
            for (size_t active_index = 0; active_index < render_active_clips.size(); ++active_index) {
                uint16_t context_id = render_active_clips[active_index].context_id;
                if (context_id < active_clip_lookup.size()) {
                    active_clip_lookup[context_id] = (int32_t)active_index;
                }
            }
            static std::vector<F3DRect> dynamic_symbol_rectangles;
            dynamic_symbol_rectangles.clear();
            for (size_t id = 1; id < g_state.avm1_movieclips.size(); ++id) {
                AVM1MovieClip &clip = g_state.avm1_movieclips[id];
                if (!clip.dynamic) continue;
                if (clip.standalone_symbol) {
                    const F3DSymbol *symbol = find_symbol(clip.character_id);
                    if (!symbol || symbol->frames.empty() || id > 0xFFFF) continue;
                    double parent_x = 0, parent_y = 0, parent_xscale = 100, parent_yscale = 100;
                    if (clip.parent_id < active_clip_lookup.size() &&
                        active_clip_lookup[clip.parent_id] >= 0) {
                        const F3DFrame::ActiveClip &parent_active = render_active_clips[
                            (size_t)active_clip_lookup[clip.parent_id]];
                        parent_x = parent_active.origin_x +
                            parent_active.local_x * parent_active.parent_xscale / 100.0;
                        parent_y = parent_active.origin_y +
                            parent_active.local_y * parent_active.parent_yscale / 100.0;
                        parent_xscale = parent_active.parent_xscale *
                            parent_active.local_xscale / 100.0;
                        parent_yscale = parent_active.parent_yscale *
                            parent_active.local_yscale / 100.0;
                    }
                    F3DFrame::ActiveClip dynamic_active = {};
                    dynamic_active.context_id = (uint16_t)id;
                    dynamic_active.origin_x = (float)parent_x;
                    dynamic_active.origin_y = (float)parent_y;
                    dynamic_active.local_x = 0;
                    dynamic_active.local_y = 0;
                    dynamic_active.local_xscale = 100;
                    dynamic_active.local_yscale = 100;
                    dynamic_active.parent_xscale = (float)parent_xscale;
                    dynamic_active.parent_yscale = (float)parent_yscale;
                    dynamic_active.frame_index = clip.current_frame;
                    active_clip_lookup[id] = (int32_t)render_active_clips.size();
                    render_active_clips.push_back(dynamic_active);
                    const F3DSymbolFrame &symbol_frame = symbol->frames[
                        clip.current_frame % symbol->frames.size()];
                    for (const F3DRect &source_rect : symbol_frame.rectangles) {
                        F3DRect rect = source_rect;
                        const double x0 = parent_x + source_rect.x * parent_xscale / 100.0;
                        const double x1 = parent_x +
                            (source_rect.x + source_rect.width) * parent_xscale / 100.0;
                        const double y0 = parent_y + source_rect.y * parent_yscale / 100.0;
                        const double y1 = parent_y +
                            (source_rect.y + source_rect.height) * parent_yscale / 100.0;
                        rect.x = (int32_t)floor(std::min(x0, x1));
                        rect.y = (int32_t)floor(std::min(y0, y1));
                        rect.width = std::max<int32_t>(1,
                            (int32_t)ceil(std::max(x0, x1)) - rect.x);
                        rect.height = std::max<int32_t>(1,
                            (int32_t)ceil(std::max(y0, y1)) - rect.y);
                        rect.context_id = (uint16_t)id;
                        dynamic_symbol_rectangles.push_back(rect);
                    }
                } else if (clip.character_id == 0 &&
                           (clip.parent_id == 0 ||
                            (clip.parent_id < active_clip_lookup.size() &&
                             active_clip_lookup[clip.parent_id] >= 0))) {
                    F3DFrame::ActiveClip parent_active = {};
                    parent_active.parent_xscale = parent_active.parent_yscale = 100;
                    parent_active.local_xscale = parent_active.local_yscale = 100;
                    if (clip.parent_id && clip.parent_id < active_clip_lookup.size()) {
                        parent_active = render_active_clips[
                            (size_t)active_clip_lookup[clip.parent_id]];
                    }
                    F3DFrame::ActiveClip dynamic_active = {};
                    dynamic_active.context_id = (uint16_t)id;
                    dynamic_active.origin_x = parent_active.origin_x;
                    dynamic_active.origin_y = parent_active.origin_y;
                    dynamic_active.local_x = (float)clip.x;
                    dynamic_active.local_y = (float)clip.y;
                    dynamic_active.local_xscale = (float)clip.xscale;
                    dynamic_active.local_yscale = (float)clip.yscale;
                    dynamic_active.parent_xscale = parent_active.parent_xscale *
                        parent_active.local_xscale / 100.0f;
                    dynamic_active.parent_yscale = parent_active.parent_yscale *
                        parent_active.local_yscale / 100.0f;
                    dynamic_active.frame_index = clip.current_frame;
                    active_clip_lookup[id] = (int32_t)render_active_clips.size();
                    render_active_clips.push_back(dynamic_active);
                } else if (clip.source_context_id < active_clip_lookup.size()) {
                    active_clip_lookup[id] = active_clip_lookup[clip.source_context_id];
                }
            }
            static std::vector<F3DRect> selected_frame_rectangles;
            selected_frame_rectangles.clear();
            for (uint16_t context_id : frame.active_contexts) {
                if (context_id == 0 || context_id >= g_state.avm1_movieclips.size() ||
                    active_clip_lookup[context_id] < 0) continue;
                const AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
                const F3DFrame::ActiveClip &current_active = render_active_clips[
                    (size_t)active_clip_lookup[context_id]];
                const F3DFrame *source_frame = NULL;
                const F3DFrame::ActiveClip *source_active = NULL;
                if (context_id < g_state.clip_contexts.size()) {
                    const auto &visual_frames =
                        g_state.clip_contexts[context_id].visual_frames;
                    auto visual = std::lower_bound(
                        visual_frames.begin(), visual_frames.end(), clip.current_frame,
                        [](const std::pair<uint32_t, uint32_t> &entry, uint32_t frame_index) {
                            return entry.first < frame_index;
                        });
                    if (visual != visual_frames.end() && visual->first == clip.current_frame &&
                        visual->second < g_state.frames.size()) {
                        source_frame = &g_state.frames[visual->second];
                        for (const F3DFrame::ActiveClip &active : source_frame->active_clips) {
                            if (active.context_id == context_id &&
                                active.frame_index == clip.current_frame) {
                                source_active = &active;
                                break;
                            }
                        }
                    }
                }
                if (!source_frame || !source_active) {
                    source_frame = &frame;
                    source_active = &current_active;
                }
                const int32_t dx = (int32_t)lround(current_active.local_x - source_active->local_x);
                const int32_t dy = (int32_t)lround(current_active.local_y - source_active->local_y);
                for (const F3DRect &rect : source_frame->rectangles) {
                    if (rect.context_id != context_id) continue;
                    F3DRect selected = rect;
                    selected.x += dx;
                    selected.y += dy;
                    selected_frame_rectangles.push_back(selected);
                }
            }
            struct RenderItem {
                const F3DRect *rect;
                uint16_t replaced_context;
                uint16_t replacement_context;
            };
            static std::vector<RenderItem> render_rectangles;
            render_rectangles.clear();
            render_rectangles.reserve(frame.rectangles.size() + selected_frame_rectangles.size());
            auto append_render_item = [&](const F3DRect &rect, uint16_t replaced,
                                          uint16_t replacement) {
                render_rectangles.push_back({&rect, replaced, replacement});
            };
            static std::vector<std::pair<uint16_t, uint16_t>> dynamic_sources;
            dynamic_sources.clear();
            for (size_t id = 1; id < g_state.avm1_movieclips.size() && id <= 0xFFFF; ++id) {
                const AVM1MovieClip &duplicate = g_state.avm1_movieclips[id];
                if (duplicate.dynamic && !duplicate.standalone_symbol &&
                    !duplicate.removed && duplicate.visible)
                    dynamic_sources.emplace_back(duplicate.source_context_id, (uint16_t)id);
            }
            std::sort(dynamic_sources.begin(), dynamic_sources.end());
            auto add_base_rectangles = [&](const std::vector<F3DRect> &rectangles,
                                           bool root_only) {
                for (const F3DRect &rect : rectangles) {
                    if (root_only && rect.context_id != 0) continue;
                    append_render_item(rect, 0, 0);
                    uint16_t context = rect.context_id;
                    for (size_t depth = 0; context && depth < 32 &&
                         context < g_state.avm1_movieclips.size(); ++depth) {
                        const auto range = std::equal_range(
                            dynamic_sources.begin(), dynamic_sources.end(),
                            std::make_pair(context, (uint16_t)0),
                            [](const std::pair<uint16_t, uint16_t> &left,
                               const std::pair<uint16_t, uint16_t> &right) {
                                return left.first < right.first;
                            });
                        for (auto duplicate = range.first; duplicate != range.second; ++duplicate) {
                            append_render_item(rect, context, duplicate->second);
                        }
                        context = (uint16_t)g_state.avm1_movieclips[context].parent_id;
                    }
                }
            };
            add_base_rectangles(frame.rectangles, true);
            add_base_rectangles(selected_frame_rectangles, false);
            add_base_rectangles(dynamic_symbol_rectangles, false);
            const bool reorder_depths = std::any_of(
                g_state.avm1_movieclips.begin(), g_state.avm1_movieclips.end(),
                [](const AVM1MovieClip &clip) { return clip.depth_override; });
            if (reorder_depths) {
                struct OrderedRect {
                    RenderItem item;
                    std::array<int32_t, 33> key;
                    uint8_t key_size;
                };
                static std::vector<OrderedRect> ordered;
                ordered.clear();
                ordered.reserve(frame.rectangles.size());
                for (const RenderItem &item : render_rectangles) {
                    const F3DRect &rect = *item.rect;
                    OrderedRect entry = {};
                    entry.item = item;
                    uint16_t chain[32] = {};
                    size_t chain_count = 0;
                    uint16_t context_id = rect.context_id;
                    while (context_id != 0 && context_id < g_state.avm1_movieclips.size() &&
                           chain_count < 32) {
                        const uint16_t effective_context = context_id == item.replaced_context
                            ? item.replacement_context : context_id;
                        chain[chain_count++] = effective_context;
                        context_id = (uint16_t)g_state.avm1_movieclips[effective_context].parent_id;
                    }
                    if (context_id != 0) continue;
                    while (chain_count) {
                        const AVM1MovieClip &clip = g_state.avm1_movieclips[chain[--chain_count]];
                        entry.key[entry.key_size++] = clip.depth;
                    }
                    entry.key[entry.key_size++] = rect.depth;
                    ordered.push_back(entry);
                }
                std::stable_sort(ordered.begin(), ordered.end(),
                    [](const OrderedRect &left, const OrderedRect &right) {
                        const size_t common = std::min(left.key_size, right.key_size);
                        for (size_t i = 0; i < common; ++i) {
                            if (left.key[i] != right.key[i]) return left.key[i] < right.key[i];
                        }
                        return left.key_size < right.key_size;
                    });
                render_rectangles.clear();
                for (const OrderedRect &entry : ordered) render_rectangles.push_back(entry.item);
            }
            for (const RenderItem &item : render_rectangles) {
                const F3DRect &source = *item.rect;
                uint16_t chain[33] = {};
                size_t chain_count = 0;
                uint16_t current_context = source.context_id;
                while (current_context != 0 && current_context < g_state.avm1_movieclips.size() &&
                       chain_count < 32) {
                    const uint16_t effective_context = current_context == item.replaced_context
                        ? item.replacement_context : current_context;
                    chain[chain_count++] = effective_context;
                    current_context = (uint16_t)g_state.avm1_movieclips[effective_context].parent_id;
                }
                if (current_context != 0) continue;
                for (size_t i = 0; i < chain_count / 2; ++i) {
                    std::swap(chain[i], chain[chain_count - 1 - i]);
                }
                struct ClipLayer {
                    double pivot_x, pivot_y, scale_x, scale_y, rotation, dx, dy;
                } layers[32] = {};
                double accumulated_xscale = 1.0;
                double accumulated_yscale = 1.0;
                double alpha_scale = 1.0;
                bool visible = true;
                size_t layer_count = 0;
                auto apply_layer = [](double *px, double *py, const ClipLayer &layer) {
                    double x = (*px - layer.pivot_x) * layer.scale_x;
                    double y = (*py - layer.pivot_y) * layer.scale_y;
                    if (layer.rotation != 0.0) {
                        const double angle = layer.rotation * 3.14159265358979323846 / 180.0;
                        const double rotated_x = cos(angle) * x - sin(angle) * y;
                        const double rotated_y = sin(angle) * x + cos(angle) * y;
                        x = rotated_x;
                        y = rotated_y;
                    }
                    *px = layer.pivot_x + x + layer.dx;
                    *py = layer.pivot_y + y + layer.dy;
                };
                for (size_t i = 0; i < chain_count; ++i) {
                    const uint16_t context_id = chain[i];
                    if (context_id >= active_clip_lookup.size() ||
                        active_clip_lookup[context_id] < 0 ||
                        context_id >= g_state.avm1_movieclips.size()) {
                        visible = false;
                        break;
                    }
                    const F3DFrame::ActiveClip &active = render_active_clips[
                        (size_t)active_clip_lookup[context_id]];
                    const AVM1MovieClip &clip = g_state.avm1_movieclips[context_id];
                    if (!clip.visible || clip.removed) {
                        visible = false;
                        break;
                    }
                    double pivot_x = active.origin_x;
                    double pivot_y = active.origin_y;
                    for (size_t ancestor = 0; ancestor < layer_count; ++ancestor) {
                        apply_layer(&pivot_x, &pivot_y, layers[ancestor]);
                    }
                    ClipLayer &layer = layers[layer_count++];
                    layer.pivot_x = pivot_x;
                    layer.pivot_y = pivot_y;
                    layer.scale_x = clip.xscale_override && fabs(active.local_xscale) > 1e-9
                        ? std::max(-1000.0, std::min(1000.0,
                            clip.xscale / active.local_xscale)) : 1.0;
                    layer.scale_y = clip.yscale_override && fabs(active.local_yscale) > 1e-9
                        ? std::max(-1000.0, std::min(1000.0,
                            clip.yscale / active.local_yscale)) : 1.0;
                    layer.rotation = clip.rotation_override ? clip.rotation : 0.0;
                    layer.dx = clip.x_override
                        ? (clip.x - active.local_x) * active.parent_xscale / 100.0 * accumulated_xscale
                        : 0.0;
                    layer.dy = clip.y_override
                        ? (clip.y - active.local_y) * active.parent_yscale / 100.0 * accumulated_yscale
                        : 0.0;
                    if (clip.alpha_override) alpha_scale *= clip.alpha / 100.0;
                    accumulated_xscale *= layer.scale_x;
                    accumulated_yscale *= layer.scale_y;
                }
                if (!visible) continue;
                double source_x = (double)source.x;
                double source_y = (double)source.y;
                double source_right = source_x + (double)source.width;
                double source_bottom = source_y + (double)source.height;
                double x[4] = {source_x, source_right, source_x, source_right};
                double y[4] = {source_y, source_y, source_bottom, source_bottom};
                for (int corner = 0; corner < 4; ++corner) {
                    for (size_t layer = 0; layer < layer_count; ++layer) {
                        apply_layer(&x[corner], &y[corner], layers[layer]);
                    }
                }
                double child_min_x = *std::min_element(x, x + 4);
                double child_max_x = *std::max_element(x, x + 4);
                double child_min_y = *std::min_element(y, y + 4);
                double child_max_y = *std::max_element(y, y + 4);
                child_min_x = std::max(-10000000.0, std::min(10000000.0, child_min_x));
                child_max_x = std::max(-10000000.0, std::min(10000000.0, child_max_x));
                child_min_y = std::max(-10000000.0, std::min(10000000.0, child_min_y));
                child_max_y = std::max(-10000000.0, std::min(10000000.0, child_max_y));
                uint32_t child_alpha = (uint32_t)((source.color & 0xFF) *
                    std::max(0.0, std::min(1.0, alpha_scale)));
                F3DRect child_rect = source;
                child_rect.x = (int32_t)floor(child_min_x);
                child_rect.y = (int32_t)floor(child_min_y);
                child_rect.width = std::max<int32_t>(1, (int32_t)ceil(child_max_x) - child_rect.x);
                child_rect.height = std::max<int32_t>(1, (int32_t)ceil(child_max_y) - child_rect.y);
                child_rect.color = (source.color & 0xFFFFFF00) | child_alpha;
                double root_x[4], root_y[4];
                for (int corner = 0; corner < 4; ++corner) {
                    root_x[corner] = x[corner] * sx;
                    root_y[corner] = y[corner] * sy;
                }
                double min_x = std::numeric_limits<double>::infinity();
                double min_y = std::numeric_limits<double>::infinity();
                double max_x = -std::numeric_limits<double>::infinity();
                double max_y = -std::numeric_limits<double>::infinity();
                for (int corner = 0; corner < 4; ++corner) {
                    double tx = cosine * root_x[corner] - sine * root_y[corner] + root_clip.x;
                    double ty = sine * root_x[corner] + cosine * root_y[corner] + root_clip.y;
                    min_x = std::min(min_x, tx);
                    min_y = std::min(min_y, ty);
                    max_x = std::max(max_x, tx);
                    max_y = std::max(max_y, ty);
                }
                min_x = std::max(-10000000.0, std::min(10000000.0, min_x));
                max_x = std::max(-10000000.0, std::min(10000000.0, max_x));
                min_y = std::max(-10000000.0, std::min(10000000.0, min_y));
                max_y = std::max(-10000000.0, std::min(10000000.0, max_y));
                F3DRect transformed = child_rect;
                bool has_rotation = root_clip.rotation != 0.0;
                for (size_t layer = 0; layer < layer_count; ++layer)
                    has_rotation = has_rotation || layers[layer].rotation != 0.0;
                transformed.is_polygon = has_rotation ? 1 : 0;
                for (int corner = 0; corner < 4; ++corner) {
                    transformed.points[corner * 2] = (float)(cosine * root_x[corner] - sine * root_y[corner] + root_clip.x);
                    transformed.points[corner * 2 + 1] = (float)(sine * root_x[corner] + cosine * root_y[corner] + root_clip.y);
                }
                transformed.x = (int32_t)floor(min_x);
                transformed.y = (int32_t)floor(min_y);
                transformed.width = std::max<int32_t>(
                    1, (int32_t)ceil(max_x) - transformed.x);
                transformed.height = std::max<int32_t>(
                    1, (int32_t)ceil(max_y) - transformed.y);
                uint32_t alpha = (transformed.color & 0xFF) *
                    (uint32_t)std::max(0.0, std::min(100.0, root_clip.alpha)) / 100;
                transformed.color = (transformed.color & 0xFFFFFF00) | alpha;
                if (transformed.is_bitmap) {
                    f3d_platform_draw_bitmap(
                        transformed.bitmap_id, transformed.bitmap_format, &transformed,
                        bitmap_asset_root(transformed.bitmap_id),
                        bitmap_asset_file_id(transformed.bitmap_id));
                } else {
                    f3d_platform_draw_rect(&transformed);
                }
            }
        }
        std::vector<std::vector<uint32_t>> &dynamic_children =
            g_render_dynamic_children;
        dynamic_children.resize(g_state.avm1_movieclips.size());
        for (auto &children : dynamic_children) children.clear();
        for (size_t i = 1; i < g_state.avm1_movieclips.size(); ++i) {
            const AVM1MovieClip &clip = g_state.avm1_movieclips[i];
            if (!clip.removed && clip.parent_id < dynamic_children.size()) {
                dynamic_children[clip.parent_id].push_back((uint32_t)i);
            }
        }
        for (auto &children : dynamic_children) {
            if (children.size() <= 1) continue;
            std::sort(children.begin(), children.end(), [](uint32_t left, uint32_t right) {
                const int32_t left_depth = g_state.avm1_movieclips[left].depth;
                const int32_t right_depth = g_state.avm1_movieclips[right].depth;
                return left_depth != right_depth
                    ? left_depth < right_depth : left < right;
            });
        }
        auto draw_dynamic_tree = [&](auto &self, uint32_t clip_id) -> void {
            if (clip_id >= g_state.avm1_movieclips.size()) return;
            const AVM1MovieClip &clip = g_state.avm1_movieclips[clip_id];
            if (clip.removed || !clip.visible) return;
            if (!clip.draw_state.quads.empty() ||
                (clip.kind == 4 && clip.text_props.is_dynamic)) {
                const F3DMatrix2D wm = v14_clip_world_matrix(clip_id);
                const F3DColorTransform cx = {
                    256, 256, 256,
                    (int16_t)llround(256.0 * clip.alpha / 100.0),
                    0, 0, 0, 0
                };
                if (!clip.draw_state.quads.empty())
                    v14_emit_draw_state(clip.draw_state, wm, cx);
                if (clip.kind == 4 && clip.text_props.is_dynamic)
                    v14_emit_dynamic_text(clip, wm, cx);
            }
            for (uint32_t child_id : dynamic_children[clip_id])
                self(self, child_id);
        };
        draw_dynamic_tree(draw_dynamic_tree, 0);
        }
        if (g_avm2_vm) {
            static std::vector<f3d_avm2::Avm2VM::DisplayNode> avm2_nodes;
            g_avm2_vm->collect_display_list(avm2_nodes);
            auto transform_avm2_rect = [](F3DRect r, double x, double y,
                                          double scale_x, double scale_y,
                                          double rotation) {
                const double a = rotation * (3.14159265358979323846 / 180.0);
                const double c = std::cos(a), s = std::sin(a);
                const double lx[4] = {r.x * scale_x, (r.x + r.width) * scale_x,
                                      r.x * scale_x, (r.x + r.width) * scale_x};
                const double ly[4] = {r.y * scale_y, r.y * scale_y,
                                      (r.y + r.height) * scale_y, (r.y + r.height) * scale_y};
                double min_x = std::numeric_limits<double>::infinity();
                double min_y = std::numeric_limits<double>::infinity();
                double max_x = -std::numeric_limits<double>::infinity();
                double max_y = -std::numeric_limits<double>::infinity();
                for (int i = 0; i < 4; ++i) {
                    const double tx = x + lx[i] * c - ly[i] * s;
                    const double ty = y + lx[i] * s + ly[i] * c;
                    r.points[i * 2] = static_cast<float>(tx);
                    r.points[i * 2 + 1] = static_cast<float>(ty);
                    min_x = std::min(min_x, tx); min_y = std::min(min_y, ty);
                    max_x = std::max(max_x, tx); max_y = std::max(max_y, ty);
                }
                r.x = static_cast<int32_t>(std::floor(min_x));
                r.y = static_cast<int32_t>(std::floor(min_y));
                r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_x)) - r.x);
                r.height = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_y)) - r.y);
                r.is_polygon = std::abs(rotation) > 1e-6 ? 1 : 0;
                return r;
            };
            for (const auto &node : avm2_nodes) {
                if (node.symbol_id != 0) {
                    const uint32_t alpha_u8 = static_cast<uint32_t>(
                        std::max(0.0, std::min(1.0, node.alpha)) * 255.0);
                    if (const F3DSymbol *sym = find_symbol(node.symbol_id)) {
                        if (!sym->frames.empty()) {
                            const size_t fi = node.current_frame > 0
                                ? std::min<size_t>(node.current_frame - 1, sym->frames.size() - 1)
                                : 0;
                            for (const F3DRect &src : sym->frames[fi].rectangles) {
                                F3DRect r = transform_avm2_rect(src, node.x, node.y,
                                                               node.scale_x, node.scale_y, node.rotation);
                                r.color = (r.color & 0xFFFFFF00u) | ((r.color & 0xFFu) * alpha_u8 / 255u);
                                if (r.is_bitmap) {
                                    f3d_platform_draw_bitmap(
                                        r.bitmap_id, r.bitmap_format, &r,
                                        bitmap_asset_root(r.bitmap_id),
                                        bitmap_asset_file_id(r.bitmap_id));
                                } else {
                                    f3d_platform_draw_rect(&r);
                                }
                            }
                        }
                    } else if (const F3DGraphicDef *gd = v14_find_graphic(node.symbol_id)) {
                        F3DRect r{};
                        r.x = static_cast<int32_t>(std::floor(gd->x_min / 20.0));
                        r.y = static_cast<int32_t>(std::floor(gd->y_min / 20.0));
                        r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil((gd->x_max - gd->x_min) / 20.0)));
                        r.height = std::max<int32_t>(1, static_cast<int32_t>(std::ceil((gd->y_max - gd->y_min) / 20.0)));
                        r.color = (gd->solid_color & 0xFFFFFF00u) | ((gd->solid_color & 0xFFu) * alpha_u8 / 255u);
                        r = transform_avm2_rect(r, node.x, node.y, node.scale_x, node.scale_y, node.rotation);
                        if (gd->is_bitmap) {
                            r.is_bitmap = 1;
                            r.bitmap_id = gd->bitmap_id;
                            r.bitmap_format = gd->bitmap_format;
                            f3d_platform_draw_bitmap(
                                r.bitmap_id, r.bitmap_format, &r,
                                bitmap_asset_root(r.bitmap_id),
                                bitmap_asset_file_id(r.bitmap_id));
                        } else {
                            f3d_platform_draw_rect(&r);
                        }
                    }
                }
                if (node.bitmap_data && node.bitmap_data->bd_width > 0 &&
                    node.bitmap_data->bd_height > 0 &&
                    !node.bitmap_data->bd_pixels.empty()) {
                    const uint32_t alpha_u8 = static_cast<uint32_t>(
                        std::max(0.0, std::min(1.0, node.alpha)) * 255.0);
                    F3DRect r{};
                    r.x = 0;
                    r.y = 0;
                    r.width = static_cast<int32_t>(node.bitmap_data->bd_width);
                    r.height = static_cast<int32_t>(node.bitmap_data->bd_height);
                    r.color = 0xFFFFFF00u | alpha_u8;
                    r = transform_avm2_rect(r, node.x, node.y,
                                            node.scale_x, node.scale_y, node.rotation);
                    f3d_platform_draw_argb_bitmap(
                        reinterpret_cast<uintptr_t>(node.bitmap_data.get()),
                        node.bitmap_data->bd_version,
                        node.bitmap_data->bd_width,
                        node.bitmap_data->bd_height,
                        node.bitmap_data->bd_pixels.data(),
                        &r);
                }
                auto emit_avm2_tri = [&](double x0, double y0, double x1, double y1,
                                         double x2, double y2, uint32_t color) {
                    const double rad = node.rotation * (3.14159265358979323846 / 180.0);
                    const double c = std::cos(rad), s = std::sin(rad);
                    const double lx[4] = {x0, x1, x2, x2};
                    const double ly[4] = {y0, y1, y2, y2};
                    F3DRect r{};
                    double min_x = std::numeric_limits<double>::infinity();
                    double min_y = std::numeric_limits<double>::infinity();
                    double max_x = -std::numeric_limits<double>::infinity();
                    double max_y = -std::numeric_limits<double>::infinity();
                    for (int i = 0; i < 4; ++i) {
                        const double sx = lx[i] * node.scale_x;
                        const double sy = ly[i] * node.scale_y;
                        const double tx = node.x + sx * c - sy * s;
                        const double ty = node.y + sx * s + sy * c;
                        r.points[i * 2] = static_cast<float>(tx);
                        r.points[i * 2 + 1] = static_cast<float>(ty);
                        min_x = std::min(min_x, tx); min_y = std::min(min_y, ty);
                        max_x = std::max(max_x, tx); max_y = std::max(max_y, ty);
                    }
                    r.x = static_cast<int32_t>(std::floor(min_x));
                    r.y = static_cast<int32_t>(std::floor(min_y));
                    r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_x)) - r.x);
                    r.height = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_y)) - r.y);
                    r.is_polygon = 1;
                    r.color = color;
                    f3d_platform_draw_rect(&r);
                };
                const uint32_t node_alpha_u8 = static_cast<uint32_t>(
                    std::max(0.0, std::min(1.0, node.alpha)) * 255.0);
                auto tint_rgba = [&](uint32_t rgba) -> uint32_t {
                    return (rgba & 0xFFFFFF00u) | (((rgba & 0xFFu) * node_alpha_u8) / 255u);
                };
                auto lerp_rgba = [](uint32_t c0, uint32_t c1, float t) -> uint32_t {
                    const float it = 1.0f - t;
                    const uint32_t r = static_cast<uint32_t>(((c0 >> 24) & 0xFFu) * it + ((c1 >> 24) & 0xFFu) * t);
                    const uint32_t g = static_cast<uint32_t>(((c0 >> 16) & 0xFFu) * it + ((c1 >> 16) & 0xFFu) * t);
                    const uint32_t b = static_cast<uint32_t>(((c0 >> 8) & 0xFFu) * it + ((c1 >> 8) & 0xFFu) * t);
                    const uint32_t a = static_cast<uint32_t>((c0 & 0xFFu) * it + (c1 & 0xFFu) * t);
                    return (r << 24) | (g << 16) | (b << 8) | a;
                };
                for (const auto &g : node.gfx) {
                    const uint32_t gfx_color = tint_rgba(g.color);
                    if (g.kind == f3d_avm2::Avm2Object::GfxCommand::Rect) {
                        if (g.bitmap_data && g.bitmap_data->bd_width > 0 &&
                            g.bitmap_data->bd_height > 0 && !g.bitmap_data->bd_pixels.empty()) {
                            F3DRect r{};
                            r.x = static_cast<int32_t>(g.x);
                            r.y = static_cast<int32_t>(g.y);
                            r.width = static_cast<int32_t>(g.w);
                            r.height = static_cast<int32_t>(g.h);
                            r.color = 0xFFFFFF00u | node_alpha_u8;
                            r = transform_avm2_rect(r, node.x, node.y, node.scale_x, node.scale_y, node.rotation);
                            if (r.width > 0 && r.height > 0) {
                                f3d_platform_draw_argb_bitmap(
                                    reinterpret_cast<uintptr_t>(g.bitmap_data.get()),
                                    g.bitmap_data->bd_version,
                                    g.bitmap_data->bd_width,
                                    g.bitmap_data->bd_height,
                                    g.bitmap_data->bd_pixels.data(),
                                    &r);
                            }
                        } else if (g.is_gradient && g.w > 0 && g.h > 0) {
                            const uint32_t c0 = tint_rgba(g.color);
                            const uint32_t c1 = tint_rgba(g.color_end);
                            if (g.is_radial_gradient) {
                                const int rings = 6;
                                const int segments = 16;
                                const double two_pi = 6.28318530717958647692;
                                const double cx = g.x + g.w * 0.5;
                                const double cy = g.y + g.h * 0.5;
                                for (int ri = rings; ri >= 1; --ri) {
                                    const double frac = static_cast<double>(ri) / rings;
                                    const double rx = g.w * 0.5 * frac;
                                    const double ry = g.h * 0.5 * frac;
                                    const uint32_t col = lerp_rgba(c0, c1, static_cast<float>(frac));
                                    for (int i = 0; i < segments; ++i) {
                                        const double a0 = two_pi * i / segments;
                                        const double a1 = two_pi * (i + 1) / segments;
                                        emit_avm2_tri(cx, cy,
                                                      cx + std::cos(a0) * rx, cy + std::sin(a0) * ry,
                                                      cx + std::cos(a1) * rx, cy + std::sin(a1) * ry,
                                                      col);
                                    }
                                }
                            } else {
                                const int strips = 8;
                                const double sw = g.w / strips;
                                for (int si = 0; si < strips; ++si) {
                                    F3DRect r{};
                                    r.x = static_cast<int32_t>(std::floor(g.x + si * sw));
                                    r.y = static_cast<int32_t>(g.y);
                                    r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(sw)));
                                    r.height = static_cast<int32_t>(g.h);
                                    r.color = lerp_rgba(c0, c1, static_cast<float>(si) / (strips - 1));
                                    r = transform_avm2_rect(r, node.x, node.y, node.scale_x, node.scale_y, node.rotation);
                                    f3d_platform_draw_rect(&r);
                                }
                            }
                        } else {
                            F3DRect r{};
                            r.x = static_cast<int32_t>(g.x);
                            r.y = static_cast<int32_t>(g.y);
                            r.width = static_cast<int32_t>(g.w);
                            r.height = static_cast<int32_t>(g.h);
                            r.color = gfx_color;
                            r = transform_avm2_rect(r, node.x, node.y, node.scale_x, node.scale_y, node.rotation);
                            if (r.width > 0 && r.height > 0) {
                                f3d_platform_draw_rect(&r);
                            }
                        }
                    } else if (g.kind == f3d_avm2::Avm2Object::GfxCommand::Circle) {
                        const double rx = g.w * 0.5;
                        const double ry = g.h * 0.5;
                        const double cx = g.x + rx;
                        const double cy = g.y + ry;
                        if (rx > 0.25 && ry > 0.25) {
                            const int segments = 16;
                            const double two_pi = 6.28318530717958647692;
                            for (int i = 0; i < segments; ++i) {
                                const double a0 = two_pi * i / segments;
                                const double a1 = two_pi * (i + 1) / segments;
                                emit_avm2_tri(cx, cy,
                                              cx + std::cos(a0) * rx, cy + std::sin(a0) * ry,
                                              cx + std::cos(a1) * rx, cy + std::sin(a1) * ry,
                                              gfx_color);
                            }
                        }
                    } else if (g.kind == f3d_avm2::Avm2Object::GfxCommand::Line) {
                        const double dx = g.w - g.x;
                        const double dy = g.h - g.y;
                        const double len = std::sqrt(dx * dx + dy * dy);
                        if (len > 1e-4) {
                            const double half_t = std::max(0.5, g.thickness * 0.5);
                            const double nx = (-dy / len) * half_t;
                            const double ny = (dx / len) * half_t;
                            const double rad = node.rotation * (3.14159265358979323846 / 180.0);
                            const double c = std::cos(rad), s = std::sin(rad);
                            const double lx[4] = {g.x + nx, g.w + nx, g.w - nx, g.x - nx};
                            const double ly[4] = {g.y + ny, g.h + ny, g.h - ny, g.y - ny};
                            F3DRect r{};
                            double min_x = std::numeric_limits<double>::infinity();
                            double min_y = std::numeric_limits<double>::infinity();
                            double max_x = -std::numeric_limits<double>::infinity();
                            double max_y = -std::numeric_limits<double>::infinity();
                            for (int i = 0; i < 4; ++i) {
                                const double sx = lx[i] * node.scale_x;
                                const double sy = ly[i] * node.scale_y;
                                const double tx = node.x + sx * c - sy * s;
                                const double ty = node.y + sx * s + sy * c;
                                r.points[i * 2] = static_cast<float>(tx);
                                r.points[i * 2 + 1] = static_cast<float>(ty);
                                min_x = std::min(min_x, tx); min_y = std::min(min_y, ty);
                                max_x = std::max(max_x, tx); max_y = std::max(max_y, ty);
                            }
                            r.x = static_cast<int32_t>(std::floor(min_x));
                            r.y = static_cast<int32_t>(std::floor(min_y));
                            r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_x)) - r.x);
                            r.height = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_y)) - r.y);
                            r.is_polygon = 1;
                            r.color = gfx_color;
                            f3d_platform_draw_rect(&r);
                        }
                    } else if (g.kind == f3d_avm2::Avm2Object::GfxCommand::Polygon && g.points.size() == 4) {
                        if (g.bitmap_data && g.bitmap_data->bd_width > 0 &&
                            g.bitmap_data->bd_height > 0 && !g.bitmap_data->bd_pixels.empty()) {
                            F3DRect r{};
                            r.x = static_cast<int32_t>(g.x);
                            r.y = static_cast<int32_t>(g.y);
                            r.width = static_cast<int32_t>(g.w);
                            r.height = static_cast<int32_t>(g.h);
                            r.color = 0xFFFFFF00u | node_alpha_u8;
                            r = transform_avm2_rect(r, node.x, node.y, node.scale_x, node.scale_y, node.rotation);
                            f3d_platform_draw_argb_bitmap(
                                reinterpret_cast<uintptr_t>(g.bitmap_data.get()),
                                g.bitmap_data->bd_version,
                                g.bitmap_data->bd_width,
                                g.bitmap_data->bd_height,
                                g.bitmap_data->bd_pixels.data(),
                                &r);
                        } else {
                            const double rad = node.rotation * (3.14159265358979323846 / 180.0);
                            const double c = std::cos(rad), s = std::sin(rad);
                            F3DRect r{};
                            double min_x = std::numeric_limits<double>::infinity();
                            double min_y = std::numeric_limits<double>::infinity();
                            double max_x = -std::numeric_limits<double>::infinity();
                            double max_y = -std::numeric_limits<double>::infinity();
                            for (int i = 0; i < 4; ++i) {
                                const double sx = g.points[i].first * node.scale_x;
                                const double sy = g.points[i].second * node.scale_y;
                                const double tx = node.x + sx * c - sy * s;
                                const double ty = node.y + sx * s + sy * c;
                                r.points[i * 2] = static_cast<float>(tx);
                                r.points[i * 2 + 1] = static_cast<float>(ty);
                                min_x = std::min(min_x, tx); min_y = std::min(min_y, ty);
                                max_x = std::max(max_x, tx); max_y = std::max(max_y, ty);
                            }
                            r.x = static_cast<int32_t>(std::floor(min_x));
                            r.y = static_cast<int32_t>(std::floor(min_y));
                            r.width = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_x)) - r.x);
                            r.height = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(max_y)) - r.y);
                            r.is_polygon = 1;
                            r.color = gfx_color;
                            f3d_platform_draw_rect(&r);
                        }
                    } else if (g.kind == f3d_avm2::Avm2Object::GfxCommand::Polygon && g.points.size() >= 3) {
                        for (size_t i = 1; i + 1 < g.points.size(); ++i) {
                            emit_avm2_tri(g.points[0].first, g.points[0].second,
                                          g.points[i].first, g.points[i].second,
                                          g.points[i + 1].first, g.points[i + 1].second,
                                          gfx_color);
                        }
                    }
                }
                if (!node.text.empty()) {
                    const uint32_t alpha_u8 = static_cast<uint32_t>(
                        std::max(0.0, std::min(1.0, node.alpha)) * 255.0);
                    F3DTextDraw td{};
                    td.x = static_cast<int32_t>(node.x);
                    td.y = static_cast<int32_t>(node.y);
                    td.width = node.width > 1.0 ? static_cast<int32_t>(node.width) : 300;
                    td.height = node.height > 1.0 ? static_cast<int32_t>(node.height) : 30;
                    td.font_height = node.font_size > 1.0f ? node.font_size : 12.0f;
                    td.color = (node.text_color & 0xFFFFFF00u) | alpha_u8;
                    td.align = node.text_align;
                    td.bold = node.text_bold;
                    td.italic = node.text_italic;
                    td.underline = node.text_underline;
                    td.text = node.text.c_str();
                    td.font_face = node.font_face.empty() ? "Arial" : node.font_face.c_str();
                    f3d_platform_draw_text(&td);
                }
            }
        }
        };
        if (g_avm2_vm) {
            const double px = static_cast<double>(g_state.input.pointer_x);
            const double py = static_cast<double>(g_state.input.pointer_y);
            const bool pdown = g_state.input.pointer_down != 0;
            g_avm2_vm->set_pointer(px, py, pdown);
            if (g_avm2_has_pointer_position &&
                (px != g_avm2_prev_pointer_x || py != g_avm2_prev_pointer_y)) {
                g_avm2_vm->dispatch_mouse_event("mouseMove", px, py);
            }
            g_avm2_prev_pointer_x = px;
            g_avm2_prev_pointer_y = py;
            g_avm2_has_pointer_position = true;
            if (pdown && !g_avm2_prev_pointer_down) {
                g_avm2_vm->dispatch_mouse_event("mouseDown", px, py);
            } else if (!pdown && g_avm2_prev_pointer_down) {
                g_avm2_vm->dispatch_mouse_event("mouseUp", px, py);
                g_avm2_vm->dispatch_mouse_event("click", px, py);
            }
            g_avm2_prev_pointer_down = pdown;
            for (uint32_t k = 0; k < 256; ++k) {
                const uint8_t cur = g_state.input.key_down[k] ? 1 : 0;
                if (cur && !g_avm2_prev_key_down[k]) {
                    g_avm2_vm->dispatch_keyboard_event("keyDown", k);
                } else if (!cur && g_avm2_prev_key_down[k]) {
                    g_avm2_vm->dispatch_keyboard_event("keyUp", k);
                }
                g_avm2_prev_key_down[k] = cur;
            }
            const uint32_t now_ms = f3d_platform_milliseconds();
            g_avm2_vm->dispatch_pending_events();
            g_avm2_vm->tick_timers(static_cast<double>(now_ms));
            double fps = g_state.config.frame_rate > 1.0f
                ? static_cast<double>(g_state.config.frame_rate)
                : 30.0;
            if (auto st = g_avm2_vm->stage()) {
                auto fr_it = st->props.find("frameRate");
                if (fr_it != st->props.end()) {
                    const double stage_fps = fr_it->second.to_number();
                    if (stage_fps >= 1.0 && stage_fps <= 120.0) fps = stage_fps;
                }
            }
            const double step_ms = 1000.0 / fps;
            if (g_avm2_last_step_ms == 0) {
                g_avm2_last_step_ms = now_ms;
                g_avm2_step_accum_ms = 0.0;
                g_avm2_vm->dispatch_enter_frame(static_cast<double>(now_ms));
            } else {
                const uint32_t delta = now_ms >= g_avm2_last_step_ms
                    ? (now_ms - g_avm2_last_step_ms) : 0u;
                g_avm2_last_step_ms = now_ms;
                g_avm2_step_accum_ms = std::min(g_avm2_step_accum_ms + static_cast<double>(delta), step_ms * 2.0);
                int steps = 0;
                while (g_avm2_step_accum_ms >= step_ms && steps < 2) {
                    g_avm2_step_accum_ms -= step_ms;
                    g_avm2_vm->dispatch_enter_frame(static_cast<double>(now_ms));
                    ++steps;
                }
                if (steps == 2 && g_avm2_step_accum_ms >= step_ms) {
                    g_avm2_step_accum_ms = 0.0;
                }
            }
        }
        render_scene();
        if (f3d_platform_begin_zoom_pass(frame.background_color)) {
            render_scene();
        }
        const uint32_t render_time =
            f3d_platform_milliseconds() - render_start;
        const uint32_t log_instr = g_avm2_vm
            ? static_cast<uint32_t>(std::min<uint64_t>(g_avm2_vm->stats().instructions_executed, UINT32_MAX))
            : g_state.avm1_frame_instruction_count;
        const uint32_t log_calls = g_avm2_vm
            ? static_cast<uint32_t>(std::min<uint64_t>(g_avm2_vm->stats().calls_executed, UINT32_MAX))
            : g_state.avm1_frame_script_call_count;
        f3d_platform_set_runtime_timings(
            action_time, render_time, log_instr,
            log_calls,
            g_state.avm1_frame_max_script_instructions,
            g_state.avm1_frame_max_script_context,
            g_state.avm1_frame_max_script_frame,
            g_state.avm1_frame_vm_time_ms,
            g_state.avm1_frame_input_time_ms,
            g_state.avm1_frame_update_time_ms,
            static_cast<uint32_t>(std::min<size_t>(
                g_state.avm1_movieclips.size(), UINT32_MAX)),
            static_cast<uint32_t>(std::min<size_t>(
                frame.active_contexts.size(), UINT32_MAX)));
        f3d_platform_end_frame();
        if (++compat_flush_frames >= 120) {
            compat_flush_frames = 0;
            persist_live_compat_report();
        }
#ifndef __3DS__
        f3d_platform_sleep(1);
#endif
    }

    finish_run();
    g_state.initialized = false;
    return 0;
}

// Toute defaillance fatale est affichee (stderr) et ecrite dans last-error.sav :
// la 3DS n'a pas de console, et l'hote Windows ne montrait que le code -1.
static int report_failure(const char *stage, int status)
{
    if (status != 0) {
        fprintf(stderr, "Flash3DS [%s] : %s\n", stage, g_last_error[0] ? g_last_error : "(erreur sans message)");
        if (valid_game_id(g_state.config.game_id)) {
            std::string text = std::string(stage) + ": " + g_last_error + "\n";
            f3d_save_write("last-error", text.data(), text.size());
        }
    }
    return status;
}

extern "C" int f3d_init(const F3DConfig *config)
{
    return report_failure("f3d_init", init_impl(config));
}

extern "C" int f3d_load_movie(const char *path)
{
    return report_failure("f3d_load_movie", load_movie_impl(path));
}

extern "C" int f3d_run(void)
{
    return report_failure("f3d_run", run_impl());
}

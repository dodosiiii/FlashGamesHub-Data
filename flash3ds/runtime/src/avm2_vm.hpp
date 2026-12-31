#ifndef FLASH3DS_AVM2_VM_HPP
#define FLASH3DS_AVM2_VM_HPP

#include "avm2_abc.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace f3d_avm2 {

class Avm2VM;
struct Avm2Object;
struct Avm2Class;
struct Avm2Function;

enum class Avm2ValueType : uint8_t {
    Undefined = 0,
    Null,
    Bool,
    Int,
    UInt,
    Number,
    String,
    Object,
    Function,
    Class,
};

struct Avm2Value {
    Avm2ValueType type = Avm2ValueType::Undefined;
    union {
        bool b;
        int32_t i;
        uint32_t u;
        double d;
    } num = {false};
    std::string str;
    std::shared_ptr<Avm2Object> obj;
    std::shared_ptr<Avm2Function> fn;
    std::shared_ptr<Avm2Class> cls;

    static Avm2Value make_undefined() { return Avm2Value{}; }
    static Avm2Value make_null() { Avm2Value v; v.type = Avm2ValueType::Null; return v; }
    static Avm2Value make_bool(bool x) { Avm2Value v; v.type = Avm2ValueType::Bool; v.num.b = x; return v; }
    static Avm2Value make_int(int32_t x) { Avm2Value v; v.type = Avm2ValueType::Int; v.num.i = x; return v; }
    static Avm2Value make_uint(uint32_t x) { Avm2Value v; v.type = Avm2ValueType::UInt; v.num.u = x; return v; }
    static Avm2Value make_number(double x) { Avm2Value v; v.type = Avm2ValueType::Number; v.num.d = x; return v; }
    static Avm2Value make_string(std::string x) { Avm2Value v; v.type = Avm2ValueType::String; v.str = std::move(x); return v; }
    static Avm2Value make_object(std::shared_ptr<Avm2Object> x) {
        Avm2Value v;
        if (!x) { v.type = Avm2ValueType::Null; }
        else { v.type = Avm2ValueType::Object; v.obj = std::move(x); }
        return v;
    }
    static Avm2Value make_function(std::shared_ptr<Avm2Function> x) {
        Avm2Value v;
        if (!x) { v.type = Avm2ValueType::Null; }
        else { v.type = Avm2ValueType::Function; v.fn = std::move(x); }
        return v;
    }
    static Avm2Value make_class(std::shared_ptr<Avm2Class> x) {
        Avm2Value v;
        if (!x) { v.type = Avm2ValueType::Null; }
        else { v.type = Avm2ValueType::Class; v.cls = std::move(x); }
        return v;
    }

    bool is_null_or_undefined() const {
        return type == Avm2ValueType::Undefined || type == Avm2ValueType::Null;
    }
    bool is_numeric() const {
        return type == Avm2ValueType::Int || type == Avm2ValueType::UInt || type == Avm2ValueType::Number;
    }
    bool to_bool() const;
    double to_number() const;
    int32_t to_int() const;
    uint32_t to_uint() const;
    std::string to_string() const;
    const char *type_of() const;
    bool strict_equals(const Avm2Value &other) const;
    bool abstract_equals(const Avm2Value &other) const;
};

using NativeFn = std::function<Avm2Value(Avm2VM &, const Avm2Value &this_val, const std::vector<Avm2Value> &args)>;

struct Avm2TraitBinding {
    uint8_t kind = 0; // TRAIT_*
    uint32_t slot_id = 0;
    const AbcFile *abc = nullptr;
    uint32_t method_index = 0;
    bool has_getter = false;
    bool has_setter = false;
    const AbcFile *getter_abc = nullptr;
    uint32_t getter_method = 0;
    const AbcFile *setter_abc = nullptr;
    uint32_t setter_method = 0;
    NativeFn native_get;
    NativeFn native_set;
    NativeFn native_method;
    Avm2Value default_val;
};

struct Avm2Object {
    std::shared_ptr<Avm2Class> cls;
    std::unordered_map<std::string, Avm2Value> props;
    std::vector<Avm2Value> slots;
    // Array backing storage when is_array is true
    bool is_array = false;
    std::vector<Avm2Value> array_items;
    // ByteArray backing storage
    bool is_byte_array = false;
    std::vector<uint8_t> bytes;
    size_t byte_pos = 0;
    bool big_endian = true;
    // Dictionary backing storage (key -> value by stringified key)
    bool is_dictionary = false;
    // BitmapData backing storage (ARGB32)
    bool is_bitmap_data = false;
    uint32_t bd_width = 0;
    uint32_t bd_height = 0;
    bool bd_transparent = true;
    uint32_t bd_version = 1;
    std::vector<uint32_t> bd_pixels;
    // GC mark flag for cycle collection
    mutable bool gc_marked = false;
    // DisplayObject fields
    bool is_display_object = false;
    std::string name;
    double x = 0.0, y = 0.0;
    double scale_x = 1.0, scale_y = 1.0;
    double rotation = 0.0;
    double alpha = 1.0;
    bool visible = true;
    double width = 0.0, height = 0.0;
    uint32_t current_frame = 1;
    uint32_t total_frames = 1;
    bool playing = true;
    // 1-based SWF timeline frame range when placed from timeline.bin (0 = always active).
    uint32_t timeline_first_frame = 0;
    uint32_t timeline_last_frame = 0;
    std::unordered_map<std::string, uint32_t> frame_labels;
    std::weak_ptr<Avm2Object> parent;
    std::vector<std::shared_ptr<Avm2Object>> children;
    // MovieClip.addFrameScript callbacks (1-based frame -> function)
    std::unordered_map<uint32_t, std::shared_ptr<Avm2Function>> frame_scripts;
    // EventDispatcher listeners: event_type -> list of listener values
    std::unordered_map<std::string, std::vector<Avm2Value>> listeners;
    // TextField
    std::string text;
    // Graphics draw commands recorded by flash.display.Graphics
    struct GfxCommand {
        enum Kind : uint8_t { Rect = 0, Line = 1, Circle = 2, Polygon = 3 };
        Kind kind = Rect;
        double x = 0, y = 0, w = 0, h = 0;
        double thickness = 1.0;
        uint32_t color = 0xFFFFFFFFu;
        uint32_t color_end = 0xFFFFFFFFu;
        bool is_gradient = false;
        bool is_radial_gradient = false;
        double alpha = 1.0;
        std::shared_ptr<Avm2Object> bitmap_data;
        std::vector<std::pair<double, double>> points;
    };
    bool gfx_has_fill = false;
    bool gfx_fill_is_gradient = false;
    bool gfx_fill_is_radial = false;
    uint32_t gfx_fill_color = 0xFFFFFFFFu;
    uint32_t gfx_fill_color_end = 0xFFFFFFFFu;
    double gfx_fill_alpha = 1.0;
    std::shared_ptr<Avm2Object> gfx_fill_bitmap;
    bool gfx_has_line = false;
    uint32_t gfx_line_color = 0x000000FFu;
    double gfx_line_thickness = 1.0;
    double gfx_pen_x = 0.0;
    double gfx_pen_y = 0.0;
    std::vector<std::pair<double, double>> gfx_path;
    std::vector<GfxCommand> gfx_commands;
    // Sound / Timer
    double volume = 1.0;
    uint32_t sound_instance_id = 0;
    double timer_delay_ms = 1000.0;
    double timer_last_tick_ms = 0.0;
    int32_t timer_repeat = 0;
    int32_t timer_count = 0;
    bool timer_running = false;
    // Character ID from SymbolClass (0 = none)
    uint16_t symbol_id = 0;
    // Generic native tag for built-in types
    std::string native_tag;
};

struct Avm2Function {
    std::string name;
    bool is_native = false;
    NativeFn native_fn;
    const AbcFile *abc = nullptr;
    uint32_t method_index = 0;
    std::vector<std::shared_ptr<Avm2Object>> captured_scope;
    std::shared_ptr<Avm2Class> owner_class;
    bool is_bound = false;
    Avm2Value bound_this;
};

struct Avm2Class {
    std::string name;
    std::string package;
    std::string full_name;
    std::shared_ptr<Avm2Class> super_class;
    const AbcFile *abc = nullptr;
    uint32_t instance_index = 0;
    bool is_abc_class = false;
    bool is_interface = false;
    bool initialized = false;
    bool is_display_class = false;
    bool is_array_class = false;
    bool is_byte_array_class = false;
    bool is_dictionary_class = false;

    std::shared_ptr<Avm2Function> iinit;
    std::shared_ptr<Avm2Function> cinit;
    NativeFn native_ctor;

    std::unordered_map<std::string, Avm2TraitBinding> instance_traits;
    std::unordered_map<std::string, Avm2TraitBinding> static_traits;
    std::shared_ptr<Avm2Object> static_object;
    std::vector<std::shared_ptr<Avm2Object>> captured_scope;
    uint32_t max_instance_slot = 0;
    uint32_t max_static_slot = 0;
    uint16_t symbol_id = 0;

    bool is_subclass_of(const Avm2Class *other) const;
    const Avm2TraitBinding *find_instance_trait(const std::string &prop_name) const;
    const Avm2TraitBinding *find_static_trait(const std::string &prop_name) const;
};

struct Avm2Stats {
    uint64_t instructions_executed = 0;
    uint64_t calls_executed = 0;
    uint64_t scripts_run = 0;
    uint64_t classes_registered = 0;
    uint64_t exceptions_thrown = 0;
    uint64_t exceptions_caught = 0;
};

class Avm2VM {
public:
    Avm2VM();
    ~Avm2VM();

    void register_builtins();
    bool load_package(const F3d2Package &pkg, std::string &error);
    bool run_scripts(std::string &error);
    std::shared_ptr<Avm2Object> instantiate_document_class(
        std::string &error, bool dispatch_added_events = true);
    void dispatch_enter_frame(double now_ms = -1.0);
    bool dispatch_event(const std::shared_ptr<Avm2Object> &target, const std::string &type,
                        const std::shared_ptr<Avm2Object> &event = nullptr);
    void queue_event(const std::shared_ptr<Avm2Object> &target, const std::string &type,
                     const std::shared_ptr<Avm2Object> &event = nullptr);
    void dispatch_pending_events();
    void dispatch_mouse_event(const std::string &type, double x, double y);
    void dispatch_keyboard_event(const std::string &type, uint32_t key_code);

    std::shared_ptr<Avm2Class> find_class(const std::string &name) const;
    std::shared_ptr<Avm2Class> resolve_class(const std::string &name);
    std::shared_ptr<Avm2Class> register_native_class(
        const std::string &pkg, const std::string &name,
        std::shared_ptr<Avm2Class> super_cls = nullptr);
    void add_native_method(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn);
    void add_native_static_method(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn);
    void add_native_getter(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn);
    void add_native_setter(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn);

    std::shared_ptr<Avm2Object> create_object(std::shared_ptr<Avm2Class> cls);
    std::shared_ptr<Avm2Object> create_array(std::vector<Avm2Value> items = {});
    std::shared_ptr<Avm2Object> create_event(const std::string &type, bool bubbles = false);

    Avm2Value call_function(const std::shared_ptr<Avm2Function> &fn,
                            const Avm2Value &this_val,
                            const std::vector<Avm2Value> &args);
    Avm2Value construct_class(const std::shared_ptr<Avm2Class> &cls,
                              const std::vector<Avm2Value> &args);

    Avm2Value get_property(const Avm2Value &obj_val, const std::string &name);
    void set_property(const Avm2Value &obj_val, const std::string &name, const Avm2Value &val);
    Avm2Value call_property(const Avm2Value &obj_val, const std::string &name,
                            const std::vector<Avm2Value> &args);

    void throw_exception(const Avm2Value &val);
    bool has_exception() const { return has_exception_; }
    const Avm2Value &current_exception() const { return exception_val_; }
    void clear_exception() { has_exception_ = false; exception_val_ = Avm2Value::make_undefined(); }

    void set_step_limit(uint64_t limit) { step_limit_ = limit; }
    void reset_steps() { stats_.instructions_executed = 0; step_limit_hit_ = false; }
    bool step_limit_hit() const { return step_limit_hit_; }
    bool read_local_asset(const std::string &url, std::vector<uint8_t> &out) const;
    void set_base_url(std::string url) { base_url_ = std::move(url); }
    const std::string &base_url() const { return base_url_; }

    void record_compat(const std::string &api);
    void log_debug(const std::string &message) const;
    std::string compat_report() const;
    const std::map<std::string, uint32_t> &compat_counts() const { return compat_; }

    const Avm2Stats &stats() const { return stats_; }
    std::shared_ptr<Avm2Object> global() const { return global_; }
    std::shared_ptr<Avm2Object> stage() const { return stage_; }
    std::shared_ptr<Avm2Object> root() const { return root_; }
    const std::vector<std::string> &trace_output() const { return trace_log_; }
    void add_trace(const std::string &line) { trace_log_.push_back(line); log_debug("trace: " + line); }

    const std::vector<F3d2SymbolClass> &symbol_classes() const { return symbol_classes_; }
    const std::vector<F3d2BinaryData> &binary_data() const { return binary_data_; }

    // Save/load hooks (optional, bridged to Flash3DS save manager)
    std::function<bool(const std::string &key, std::vector<uint8_t> &out)> save_reader;
    // Optional local asset reader for offline URLLoader.load (relative romfs paths only).
    std::function<bool(const std::string &url, std::vector<uint8_t> &out)> file_reader;
    std::function<void(const std::string &message)> debug_logger;
    std::function<bool(const std::string &key, const uint8_t *data, size_t len)> save_writer;
    // Optional host hook for preconverted SWFs loaded through Loader.load/loadBytes.
    std::function<void(const std::string &timeline_path)> nested_movie_request;

    // Audio hooks (optional, bridged to Flash3DS platform audio mixer)
    std::function<uint32_t(uint16_t sound_id, uint16_t loops, uint8_t volume)> sound_player;
    std::function<void(uint32_t instance_id)> sound_stopper;
    std::function<void()> sound_stop_all;

    // Optional hook fired BEFORE a DisplayObject's constructor (iinit) runs when it has a
    // non-zero SWF symbol_id, so the runtime can populate named timeline children (TextField,
    // SimpleButton, nested MovieClips, frame labels) from timeline.bin (like FlashPorter's SwfTimeline.create).
    std::function<void(const std::shared_ptr<Avm2Object> &obj, uint16_t symbol_id)> on_symbol_created;

    // Called after the document root is attached to Stage but before its
    // constructor runs, so timeline instance fields are available to iinit.
    std::function<void(const std::shared_ptr<Avm2Object> &root)> on_document_root_created;

    // Optional hook when the document root MovieClip changes frame or play state
    std::function<void(uint32_t frame_1based, bool playing)> on_root_timeline_changed;
    void sync_root_timeline(const std::shared_ptr<Avm2Object> &mc) {
        if (mc && mc == root_ && on_root_timeline_changed) {
            on_root_timeline_changed(mc->current_frame, mc->playing);
        }
    }

    // Pointer state (synced from Flash3DS host/3DS input)
    void set_pointer(double x, double y, bool down) { pointer_x_ = x; pointer_y_ = y; pointer_down_ = down; }
    double pointer_x() const { return pointer_x_; }
    double pointer_y() const { return pointer_y_; }
    bool pointer_down() const { return pointer_down_; }

    // For unit tests: execute a raw AbcFile directly
    bool run_abc(const AbcFile &abc, std::string &error);

    // Run a MovieClip frame script for its current_frame (if registered)
    void run_frame_script(const std::shared_ptr<Avm2Object> &mc);

    // Attach a named timeline instance (from SWF PlaceObject2) onto a DisplayObjectContainer
    std::shared_ptr<Avm2Object> ensure_named_child(
        const std::shared_ptr<Avm2Object> &parent,
        const std::string &name,
        uint16_t symbol_id,
        double x, double y, double w, double h);

    // Provide real SWF frame count for each SymbolClass MovieClip
    void set_symbol_frame_count(uint16_t symbol_id, uint32_t frame_count);
    void set_frame_label(const std::shared_ptr<Avm2Object> &obj,
                         const std::string &label, uint32_t frame_1based);

    // Flatten the AS3 DisplayObject tree into renderable commands
    struct DisplayNode {
        uint16_t symbol_id = 0;
        double x = 0.0;
        double y = 0.0;
        double scale_x = 1.0;
        double scale_y = 1.0;
        double rotation = 0.0;
        double alpha = 1.0;
        double width = 0.0;
        double height = 0.0;
        uint32_t current_frame = 1;
        std::string text;
        std::string font_face = "Arial";
        float font_size = 12.0f;
        uint32_t text_color = 0xFFFFFFFFu;
        uint8_t text_align = 0;
        uint8_t text_bold = 0;
        uint8_t text_italic = 0;
        uint8_t text_underline = 0;
        std::string name;
        std::shared_ptr<Avm2Object> bitmap_data;
        std::vector<Avm2Object::GfxCommand> gfx;
    };
    void collect_display_list(std::vector<DisplayNode> &out) const;

    // Timer / setTimeout / setInterval management
    void register_timer(const std::shared_ptr<Avm2Object> &t);
    uint32_t schedule_callback(const std::shared_ptr<Avm2Function> &fn,
                               double delay_ms, bool repeat,
                               const std::vector<Avm2Value> &args);
    void clear_scheduled(uint32_t id);
    void tick_timers(double now_ms);

    // Lightweight cycle collector (breaks reference cycles for unreachable objects)
    size_t collect_cycles();
    // Live object counts grouped by class name (inspired by flashporter/as3/as3gc_census.c)
    std::map<std::string, size_t> memory_census() const;
    size_t tracked_object_count() const { return tracked_objects_.size(); }

    // Hit-test topmost DisplayObject at stage coordinates
    std::shared_ptr<Avm2Object> hit_test(double x, double y) const;

private:
    struct PendingEvent {
        std::shared_ptr<Avm2Object> target;
        std::string type;
        std::shared_ptr<Avm2Object> event;
    };
    struct ScriptRef {
        const AbcFile *abc = nullptr;
        uint32_t script_index = 0;
    };
    void index_scripts(const AbcFile &abc);
    void ensure_script_for_name(const std::string &name);
    void run_script(const AbcFile &abc, uint32_t script_index);
    void collect_display_node(const std::shared_ptr<Avm2Object> &obj,
                              double px, double py, double psx, double psy,
                              double prot, double palpha,
                              std::unordered_set<const Avm2Object *> &visited,
                              std::vector<DisplayNode> &out) const;

    Avm2Value execute_method(const AbcFile &abc, uint32_t method_index,
                             const Avm2Value &this_val,
                             const std::vector<Avm2Value> &args,
                             const std::vector<std::shared_ptr<Avm2Object>> &captured_scope,
                             std::shared_ptr<Avm2Class> owner_class);
    Avm2Value resolve_const_value(const AbcFile &abc, uint32_t vindex, uint8_t vkind) const;
    std::shared_ptr<Avm2Object> find_property_owner(
        const std::string &name,
        const std::vector<std::shared_ptr<Avm2Object>> &scope_stack) const;
    Avm2Value get_lex(const std::string &name,
                      const std::vector<std::shared_ptr<Avm2Object>> &scope_stack);
    void register_class_from_abc(const AbcFile &abc, uint32_t class_index,
                                 const std::vector<std::shared_ptr<Avm2Object>> &scope_stack);
    void ensure_class_initialized(const std::shared_ptr<Avm2Class> &cls);

    std::shared_ptr<Avm2Object> global_;
    std::shared_ptr<Avm2Object> stage_;
    std::shared_ptr<Avm2Object> root_;
    std::shared_ptr<Avm2Class> cls_string_;
    std::shared_ptr<Avm2Class> cls_number_;
    std::shared_ptr<Avm2Class> cls_boolean_;
    std::shared_ptr<Avm2Class> cls_function_;
    uint32_t frames_since_gc_ = 0;
    std::unordered_map<std::string, std::shared_ptr<Avm2Class>> classes_;
    std::unordered_map<std::string, std::shared_ptr<Avm2Class>> short_class_names_;
    std::unordered_map<std::string, uint16_t> symbol_to_id_;
    std::unordered_map<uint16_t, uint32_t> symbol_frame_counts_;
    std::unordered_set<uint16_t> populating_symbols_;
    std::unordered_map<std::string, ScriptRef> script_index_by_name_;
    // key = abc pointer + script_index -> 0=not run, 1=running, 2=done
    std::map<std::pair<const AbcFile *, uint32_t>, uint8_t> script_state_;
    std::vector<F3d2SymbolClass> symbol_classes_;
    std::vector<F3d2BinaryData> binary_data_;
    std::vector<AbcFile> abc_files_;
    std::string base_url_;
    struct ScheduledCallback {
        uint32_t id = 0;
        std::shared_ptr<Avm2Function> fn;
        std::vector<Avm2Value> args;
        double delay_ms = 0.0;
        double last_tick_ms = 0.0;
        bool repeat = false;
        bool cancelled = false;
    };
    std::vector<std::weak_ptr<Avm2Object>> active_timers_;
    std::vector<ScheduledCallback> scheduled_callbacks_;
    std::vector<PendingEvent> pending_events_;
    uint32_t next_schedule_id_ = 1;
    std::vector<std::weak_ptr<Avm2Object>> tracked_objects_;
    std::map<std::string, uint32_t> compat_;
    std::vector<std::string> trace_log_;
    std::vector<std::string> execution_context_;
    Avm2Stats stats_;

    double pointer_x_ = 0.0;
    double pointer_y_ = 0.0;
    bool pointer_down_ = false;
    double frame_interval_ms_ = 1000.0 / 30.0;
    double last_enter_frame_ms_ = -1.0;
    std::weak_ptr<Avm2Object> pointer_hover_target_;
    std::weak_ptr<Avm2Object> pointer_press_target_;
    bool has_exception_ = false;
    Avm2Value exception_val_;
    uint64_t step_limit_ = 5000000;
    bool step_limit_hit_ = false;
    uint32_t call_depth_ = 0;
    static constexpr uint32_t kMaxCallDepth = 128;
};

// Implemented in avm2_builtins.cpp
void install_avm2_builtins(Avm2VM &vm);

} // namespace f3d_avm2

#endif // FLASH3DS_AVM2_VM_HPP

#ifndef FLASH3DS_AVM2_VM_HPP
#define FLASH3DS_AVM2_VM_HPP

#include "avm2_abc.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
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
    std::weak_ptr<Avm2Object> parent;
    std::vector<std::shared_ptr<Avm2Object>> children;
    // EventDispatcher listeners: event_type -> list of listener values
    std::unordered_map<std::string, std::vector<Avm2Value>> listeners;
    // TextField
    std::string text;
    // Sound / Timer
    double volume = 1.0;
    double timer_delay_ms = 1000.0;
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
    std::shared_ptr<Avm2Object> instantiate_document_class(std::string &error);
    void dispatch_enter_frame();
    void dispatch_event(const std::shared_ptr<Avm2Object> &target, const std::string &type);
    void dispatch_mouse_event(const std::string &type, double x, double y);
    void dispatch_keyboard_event(const std::string &type, uint32_t key_code);

    std::shared_ptr<Avm2Class> find_class(const std::string &name) const;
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

    void record_compat(const std::string &api);
    std::string compat_report() const;
    const std::map<std::string, uint32_t> &compat_counts() const { return compat_; }

    const Avm2Stats &stats() const { return stats_; }
    std::shared_ptr<Avm2Object> global() const { return global_; }
    std::shared_ptr<Avm2Object> stage() const { return stage_; }
    std::shared_ptr<Avm2Object> root() const { return root_; }
    const std::vector<std::string> &trace_output() const { return trace_log_; }
    void add_trace(const std::string &line) { trace_log_.push_back(line); }

    const std::vector<F3d2SymbolClass> &symbol_classes() const { return symbol_classes_; }
    const std::vector<F3d2BinaryData> &binary_data() const { return binary_data_; }

    // Save/load hooks (optional, bridged to Flash3DS save manager)
    std::function<bool(const std::string &key, std::vector<uint8_t> &out)> save_reader;
    std::function<bool(const std::string &key, const uint8_t *data, size_t len)> save_writer;

    // For unit tests: execute a raw AbcFile directly
    bool run_abc(const AbcFile &abc, std::string &error);

private:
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
    std::unordered_map<std::string, std::shared_ptr<Avm2Class>> classes_;
    std::unordered_map<std::string, std::shared_ptr<Avm2Class>> short_class_names_;
    std::unordered_map<std::string, uint16_t> symbol_to_id_;
    std::vector<F3d2SymbolClass> symbol_classes_;
    std::vector<F3d2BinaryData> binary_data_;
    std::vector<AbcFile> abc_files_;
    std::map<std::string, uint32_t> compat_;
    std::vector<std::string> trace_log_;
    Avm2Stats stats_;

    bool has_exception_ = false;
    Avm2Value exception_val_;
    uint64_t step_limit_ = 2000000;
    bool step_limit_hit_ = false;
    uint32_t call_depth_ = 0;
    static constexpr uint32_t kMaxCallDepth = 128;
};

// Implemented in avm2_builtins.cpp
void install_avm2_builtins(Avm2VM &vm);

} // namespace f3d_avm2

#endif // FLASH3DS_AVM2_VM_HPP

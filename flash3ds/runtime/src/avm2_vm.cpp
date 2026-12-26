#include "avm2_vm.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace f3d_avm2 {

// --- Avm2Value helpers ---

bool Avm2Value::to_bool() const {
    switch (type) {
        case Avm2ValueType::Undefined:
        case Avm2ValueType::Null:
            return false;
        case Avm2ValueType::Bool:
            return num.b;
        case Avm2ValueType::Int:
            return num.i != 0;
        case Avm2ValueType::UInt:
            return num.u != 0;
        case Avm2ValueType::Number:
            return num.d != 0.0 && !std::isnan(num.d);
        case Avm2ValueType::String:
            return !str.empty();
        case Avm2ValueType::Object:
        case Avm2ValueType::Function:
        case Avm2ValueType::Class:
            return true;
    }
    return false;
}

double Avm2Value::to_number() const {
    switch (type) {
        case Avm2ValueType::Undefined:
            return std::numeric_limits<double>::quiet_NaN();
        case Avm2ValueType::Null:
            return 0.0;
        case Avm2ValueType::Bool:
            return num.b ? 1.0 : 0.0;
        case Avm2ValueType::Int:
            return static_cast<double>(num.i);
        case Avm2ValueType::UInt:
            return static_cast<double>(num.u);
        case Avm2ValueType::Number:
            return num.d;
        case Avm2ValueType::String: {
            if (str.empty()) return 0.0;
            char *end = nullptr;
            double v = std::strtod(str.c_str(), &end);
            if (end == str.c_str()) return std::numeric_limits<double>::quiet_NaN();
            return v;
        }
        default:
            return std::numeric_limits<double>::quiet_NaN();
    }
}

int32_t Avm2Value::to_int() const {
    switch (type) {
        case Avm2ValueType::Int:
            return num.i;
        case Avm2ValueType::UInt:
            return static_cast<int32_t>(num.u);
        case Avm2ValueType::Bool:
            return num.b ? 1 : 0;
        default: {
            double d = to_number();
            if (!std::isfinite(d)) return 0;
            return static_cast<int32_t>(static_cast<int64_t>(std::trunc(d)));
        }
    }
}

uint32_t Avm2Value::to_uint() const {
    return static_cast<uint32_t>(to_int());
}

std::string Avm2Value::to_string() const {
    char buf[64];
    switch (type) {
        case Avm2ValueType::Undefined:
            return "undefined";
        case Avm2ValueType::Null:
            return "null";
        case Avm2ValueType::Bool:
            return num.b ? "true" : "false";
        case Avm2ValueType::Int:
            std::snprintf(buf, sizeof(buf), "%d", num.i);
            return buf;
        case Avm2ValueType::UInt:
            std::snprintf(buf, sizeof(buf), "%u", num.u);
            return buf;
        case Avm2ValueType::Number:
            if (std::isnan(num.d)) return "NaN";
            if (std::isinf(num.d)) return num.d > 0 ? "Infinity" : "-Infinity";
            if (num.d == std::trunc(num.d) && std::fabs(num.d) < 1e15) {
                std::snprintf(buf, sizeof(buf), "%.0f", num.d);
            } else {
                std::snprintf(buf, sizeof(buf), "%.15g", num.d);
            }
            return buf;
        case Avm2ValueType::String:
            return str;
        case Avm2ValueType::Object:
            if (obj && obj->is_array) {
                std::string out;
                for (size_t i = 0; i < obj->array_items.size(); ++i) {
                    if (i > 0) out += ',';
                    if (!obj->array_items[i].is_null_or_undefined()) {
                        out += obj->array_items[i].to_string();
                    }
                }
                return out;
            }
            if (obj && obj->cls) {
                return "[object " + obj->cls->name + "]";
            }
            return "[object Object]";
        case Avm2ValueType::Function:
            return "[function Function]";
        case Avm2ValueType::Class:
            if (cls) return "[class " + cls->name + "]";
            return "[class Class]";
    }
    return "";
}

const char *Avm2Value::type_of() const {
    switch (type) {
        case Avm2ValueType::Undefined: return "undefined";
        case Avm2ValueType::Null: return "object";
        case Avm2ValueType::Bool: return "boolean";
        case Avm2ValueType::Int:
        case Avm2ValueType::UInt:
        case Avm2ValueType::Number: return "number";
        case Avm2ValueType::String: return "string";
        case Avm2ValueType::Object:
        case Avm2ValueType::Class: return "object";
        case Avm2ValueType::Function: return "function";
    }
    return "undefined";
}

bool Avm2Value::strict_equals(const Avm2Value &other) const {
    if (is_numeric() && other.is_numeric()) {
        return to_number() == other.to_number();
    }
    if (type != other.type) return false;
    switch (type) {
        case Avm2ValueType::Undefined:
        case Avm2ValueType::Null: return true;
        case Avm2ValueType::Bool: return num.b == other.num.b;
        case Avm2ValueType::String: return str == other.str;
        case Avm2ValueType::Object: return obj.get() == other.obj.get();
        case Avm2ValueType::Function: return fn.get() == other.fn.get();
        case Avm2ValueType::Class: return cls.get() == other.cls.get();
        default: return false;
    }
}

bool Avm2Value::abstract_equals(const Avm2Value &other) const {
    if (is_null_or_undefined() && other.is_null_or_undefined()) return true;
    if (is_null_or_undefined() || other.is_null_or_undefined()) return false;
    if (is_numeric() && other.is_numeric()) return to_number() == other.to_number();
    if (type == Avm2ValueType::Bool) return Avm2Value::make_number(to_number()).abstract_equals(other);
    if (other.type == Avm2ValueType::Bool) return abstract_equals(Avm2Value::make_number(other.to_number()));
    if (type == Avm2ValueType::String && other.is_numeric()) return to_number() == other.to_number();
    if (is_numeric() && other.type == Avm2ValueType::String) return to_number() == other.to_number();
    return strict_equals(other);
}

// --- Avm2Class helpers ---

bool Avm2Class::is_subclass_of(const Avm2Class *other) const {
    if (!other) return false;
    const Avm2Class *cur = this;
    while (cur) {
        if (cur == other) return true;
        cur = cur->super_class.get();
    }
    return false;
}

const Avm2TraitBinding *Avm2Class::find_instance_trait(const std::string &prop_name) const {
    const Avm2Class *cur = this;
    while (cur) {
        auto it = cur->instance_traits.find(prop_name);
        if (it != cur->instance_traits.end()) return &it->second;
        cur = cur->super_class.get();
    }
    return nullptr;
}

const Avm2TraitBinding *Avm2Class::find_static_trait(const std::string &prop_name) const {
    auto it = static_traits.find(prop_name);
    if (it != static_traits.end()) return &it->second;
    return nullptr;
}

// --- Avm2VM ---

Avm2VM::Avm2VM() {
    global_ = std::make_shared<Avm2Object>();
    register_builtins();
    stage_ = create_object(find_class("flash.display.Stage"));
    if (stage_) {
        stage_->is_display_object = true;
        stage_->name = "stage";
    }
}

Avm2VM::~Avm2VM() = default;

void Avm2VM::register_builtins() {
    install_avm2_builtins(*this);
}

std::shared_ptr<Avm2Class> Avm2VM::register_native_class(
    const std::string &pkg, const std::string &name,
    std::shared_ptr<Avm2Class> super_cls) {
    auto cls = std::make_shared<Avm2Class>();
    cls->name = name;
    cls->package = pkg;
    cls->full_name = pkg.empty() ? name : (pkg + "." + name);
    cls->super_class = std::move(super_cls);
    cls->initialized = true;
    cls->static_object = std::make_shared<Avm2Object>();
    cls->static_object->cls = cls;

    classes_[cls->full_name] = cls;
    if (!pkg.empty()) {
        classes_[pkg + ":" + name] = cls;
    }
    short_class_names_[name] = cls;
    global_->props[name] = Avm2Value::make_class(cls);
    stats_.classes_registered++;
    return cls;
}

void Avm2VM::add_native_method(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn) {
    Avm2TraitBinding tb;
    tb.kind = TRAIT_Method;
    tb.native_method = std::move(fn);
    cls->instance_traits[name] = std::move(tb);
}

void Avm2VM::add_native_static_method(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn) {
    Avm2TraitBinding tb;
    tb.kind = TRAIT_Method;
    tb.native_method = std::move(fn);
    cls->static_traits[name] = std::move(tb);
}

void Avm2VM::add_native_getter(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn) {
    auto &tb = cls->instance_traits[name];
    tb.kind = TRAIT_Getter;
    tb.native_get = std::move(fn);
}

void Avm2VM::add_native_setter(std::shared_ptr<Avm2Class> cls, const std::string &name, NativeFn fn) {
    auto &tb = cls->instance_traits[name];
    tb.kind = tb.native_get ? TRAIT_Getter : TRAIT_Setter;
    tb.native_set = std::move(fn);
}

std::shared_ptr<Avm2Class> Avm2VM::find_class(const std::string &name) const {
    auto it = classes_.find(name);
    if (it != classes_.end()) return it->second;
    std::string normalized = name;
    for (char &c : normalized) {
        if (c == ':') c = '.';
    }
    it = classes_.find(normalized);
    if (it != classes_.end()) return it->second;
    auto sit = short_class_names_.find(name);
    if (sit != short_class_names_.end()) return sit->second;
    auto pos = normalized.rfind('.');
    if (pos != std::string::npos) {
        sit = short_class_names_.find(normalized.substr(pos + 1));
        if (sit != short_class_names_.end()) return sit->second;
    }
    return nullptr;
}

std::shared_ptr<Avm2Object> Avm2VM::create_object(std::shared_ptr<Avm2Class> cls) {
    auto obj = std::make_shared<Avm2Object>();
    obj->cls = cls;
    if (cls) {
        if (cls->is_array_class) obj->is_array = true;
        if (cls->is_byte_array_class) obj->is_byte_array = true;
        if (cls->is_dictionary_class) obj->is_dictionary = true;
        if (cls->is_display_class) obj->is_display_object = true;
        obj->symbol_id = cls->symbol_id;
        // Allocate slots from inheritance chain
        uint32_t max_slot = 0;
        const Avm2Class *cur = cls.get();
        while (cur) {
            if (cur->max_instance_slot > max_slot) max_slot = cur->max_instance_slot;
            cur = cur->super_class.get();
        }
        if (max_slot > 0) obj->slots.resize(max_slot + 1, Avm2Value::make_undefined());
    }
    return obj;
}

std::shared_ptr<Avm2Object> Avm2VM::create_array(std::vector<Avm2Value> items) {
    auto arr = create_object(find_class("Array"));
    arr->is_array = true;
    arr->array_items = std::move(items);
    return arr;
}

std::shared_ptr<Avm2Object> Avm2VM::create_event(const std::string &type, bool bubbles) {
    auto ev = create_object(find_class("flash.events.Event"));
    ev->props["type"] = Avm2Value::make_string(type);
    ev->props["bubbles"] = Avm2Value::make_bool(bubbles);
    ev->props["cancelable"] = Avm2Value::make_bool(false);
    return ev;
}

void Avm2VM::record_compat(const std::string &api) {
    compat_[api]++;
}

std::string Avm2VM::compat_report() const {
    std::ostringstream oss;
    for (const auto &kv : compat_) {
        oss << kv.second << '\t' << kv.first << '\n';
    }
    return oss.str();
}

void Avm2VM::throw_exception(const Avm2Value &val) {
    has_exception_ = true;
    exception_val_ = val;
    stats_.exceptions_thrown++;
}

bool Avm2VM::load_package(const F3d2Package &pkg, std::string &error) {
    symbol_classes_ = pkg.symbol_classes;
    binary_data_ = pkg.binary_data;
    abc_files_ = pkg.abc_files;
    symbol_to_id_.clear();
    for (const auto &sc : symbol_classes_) {
        symbol_to_id_[sc.name] = sc.character_id;
    }

    if (stage_) {
        stage_->width = static_cast<double>(pkg.width);
        stage_->height = static_cast<double>(pkg.height);
        stage_->props["stageWidth"] = Avm2Value::make_number(stage_->width);
        stage_->props["stageHeight"] = Avm2Value::make_number(stage_->height);
        stage_->props["frameRate"] = Avm2Value::make_number(pkg.frame_rate);
    }

    if (abc_files_.empty()) {
        error = "F3D2 package contains no ABC blocks";
        return false;
    }
    return true;
}

Avm2Value Avm2VM::resolve_const_value(const AbcFile &abc, uint32_t vindex, uint8_t vkind) const {
    if (vindex == 0 && vkind == 0) return Avm2Value::make_undefined();
    switch (vkind) {
        case CONSTANT_Int:
            return Avm2Value::make_int(vindex < abc.ints.size() ? abc.ints[vindex] : 0);
        case CONSTANT_UInt:
            return Avm2Value::make_uint(vindex < abc.uints.size() ? abc.uints[vindex] : 0);
        case CONSTANT_Double:
            return Avm2Value::make_number(vindex < abc.doubles.size() ? abc.doubles[vindex] : 0.0);
        case CONSTANT_Utf8:
            return Avm2Value::make_string(abc.get_string(vindex));
        case CONSTANT_True:
            return Avm2Value::make_bool(true);
        case CONSTANT_False:
            return Avm2Value::make_bool(false);
        case CONSTANT_Null:
            return Avm2Value::make_null();
        case CONSTANT_Undefined:
        default:
            return Avm2Value::make_undefined();
    }
}

void Avm2VM::register_class_from_abc(
    const AbcFile &abc, uint32_t class_index,
    const std::vector<std::shared_ptr<Avm2Object>> &scope_stack) {
    if (class_index >= abc.instances.size() || class_index >= abc.classes.size()) return;
    const AbcInstanceInfo &inst = abc.instances[class_index];
    const AbcClassInfo &cinfo = abc.classes[class_index];

    std::string cls_name = abc.multiname_name(inst.name);
    std::string ns_name;
    if (inst.name < abc.multinames.size()) {
        const AbcMultiname &mn = abc.multinames[inst.name];
        if (mn.kind == MN_QName || mn.kind == MN_QNameA) {
            ns_name = abc.namespace_name(mn.ns);
        }
    }
    std::string full_name = ns_name.empty() ? cls_name : (ns_name + "." + cls_name);

    auto cls = std::make_shared<Avm2Class>();
    cls->name = cls_name;
    cls->package = ns_name;
    cls->full_name = full_name;
    cls->abc = &abc;
    cls->instance_index = class_index;
    cls->is_abc_class = true;
    cls->is_interface = (inst.flags & CLASS_Interface) != 0;
    cls->captured_scope = scope_stack;
    cls->static_object = std::make_shared<Avm2Object>();
    cls->static_object->cls = cls;

    if (inst.super_name != 0) {
        std::string super_q = abc.multiname_qname(inst.super_name);
        std::string super_short = abc.multiname_name(inst.super_name);
        cls->super_class = find_class(super_q);
        if (!cls->super_class) cls->super_class = find_class(super_short);
    }
    if (cls->super_class) {
        cls->is_display_class = cls->super_class->is_display_class;
    }

    auto sym_it = symbol_to_id_.find(full_name);
    if (sym_it == symbol_to_id_.end()) sym_it = symbol_to_id_.find(cls_name);
    if (sym_it != symbol_to_id_.end()) cls->symbol_id = sym_it->second;

    // Constructor & class init
    auto iinit = std::make_shared<Avm2Function>();
    iinit->name = cls_name;
    iinit->abc = &abc;
    iinit->method_index = inst.iinit;
    iinit->captured_scope = scope_stack;
    iinit->owner_class = cls;
    cls->iinit = iinit;

    auto cinit = std::make_shared<Avm2Function>();
    cinit->name = cls_name + "$cinit";
    cinit->abc = &abc;
    cinit->method_index = cinfo.cinit;
    cinit->captured_scope = scope_stack;
    cinit->owner_class = cls;
    cls->cinit = cinit;

    // Instance traits
    uint32_t next_slot = cls->super_class ? cls->super_class->max_instance_slot + 1 : 1;
    for (const auto &tr : inst.traits) {
        std::string tname = abc.multiname_name(tr.name);
        if (tname.empty()) continue;
        Avm2TraitBinding tb;
        tb.kind = tr.kind;
        tb.abc = &abc;
        if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
            tb.slot_id = tr.slot_id != 0 ? tr.slot_id : next_slot++;
            if (tb.slot_id > cls->max_instance_slot) cls->max_instance_slot = tb.slot_id;
            tb.default_val = resolve_const_value(abc, tr.vindex, tr.vkind);
        } else if (tr.kind == TRAIT_Method || tr.kind == TRAIT_Getter || tr.kind == TRAIT_Setter) {
            tb.method_index = tr.method_or_class;
        }
        cls->instance_traits[tname] = std::move(tb);
    }

    // Static traits
    uint32_t next_s_slot = 1;
    for (const auto &tr : cinfo.traits) {
        std::string tname = abc.multiname_name(tr.name);
        if (tname.empty()) continue;
        Avm2TraitBinding tb;
        tb.kind = tr.kind;
        tb.abc = &abc;
        if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
            tb.slot_id = tr.slot_id != 0 ? tr.slot_id : next_s_slot++;
            if (tb.slot_id > cls->max_static_slot) cls->max_static_slot = tb.slot_id;
            tb.default_val = resolve_const_value(abc, tr.vindex, tr.vkind);
        } else if (tr.kind == TRAIT_Method || tr.kind == TRAIT_Getter || tr.kind == TRAIT_Setter) {
            tb.method_index = tr.method_or_class;
        }
        cls->static_traits[tname] = std::move(tb);
    }
    if (cls->max_static_slot > 0) {
        cls->static_object->slots.resize(cls->max_static_slot + 1, Avm2Value::make_undefined());
        for (const auto &kv : cls->static_traits) {
            if ((kv.second.kind == TRAIT_Slot || kv.second.kind == TRAIT_Const) &&
                kv.second.slot_id < cls->static_object->slots.size()) {
                cls->static_object->slots[kv.second.slot_id] = kv.second.default_val;
            }
        }
    }

    classes_[full_name] = cls;
    if (!ns_name.empty()) classes_[ns_name + ":" + cls_name] = cls;
    short_class_names_[cls_name] = cls;
    global_->props[cls_name] = Avm2Value::make_class(cls);
    stats_.classes_registered++;

    // Run cinit
    if (!cls->initialized && cls->cinit && !cls->is_interface) {
        cls->initialized = true;
        call_function(cls->cinit, Avm2Value::make_class(cls), {});
    }
}

bool Avm2VM::run_abc(const AbcFile &abc, std::string &error) {
    (void)error;
    for (const auto &sc : abc.scripts) {
        // Pre-bind script slot/class traits on global
        for (const auto &tr : sc.traits) {
            std::string tname = abc.multiname_name(tr.name);
            if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
                if (tr.slot_id > 0) {
                    if (global_->slots.size() <= tr.slot_id) global_->slots.resize(tr.slot_id + 1);
                    global_->slots[tr.slot_id] = resolve_const_value(abc, tr.vindex, tr.vkind);
                }
            } else if (tr.kind == TRAIT_Class) {
                if (tr.slot_id > 0 && global_->slots.size() <= tr.slot_id) {
                    global_->slots.resize(tr.slot_id + 1);
                }
            }
            (void)tname;
        }
        reset_steps();
        execute_method(abc, sc.init, Avm2Value::make_object(global_), {}, {global_}, nullptr);
        stats_.scripts_run++;
        if (has_exception_) {
            record_compat("AVM2.uncaught_exception:" + exception_val_.to_string());
            clear_exception();
        }
    }
    return true;
}

bool Avm2VM::run_scripts(std::string &error) {
    for (const auto &abc : abc_files_) {
        if (!run_abc(abc, error)) return false;
    }
    return true;
}

std::shared_ptr<Avm2Object> Avm2VM::instantiate_document_class(std::string &error) {
    std::string doc_name;
    for (const auto &sc : symbol_classes_) {
        if (sc.character_id == 0) {
            doc_name = sc.name;
            break;
        }
    }
    if (doc_name.empty()) {
        error = "No document class (SymbolClass id=0) found";
        return nullptr;
    }
    auto cls = find_class(doc_name);
    if (!cls) {
        error = "Document class not registered: " + doc_name;
        record_compat("AVM2.missing_doc_class:" + doc_name);
        return nullptr;
    }
    reset_steps();
    Avm2Value inst = construct_class(cls, {});
    if (inst.type == Avm2ValueType::Object && inst.obj) {
        root_ = inst.obj;
        root_->is_display_object = true;
        if (stage_) {
            stage_->children.push_back(root_);
            root_->parent = stage_;
            dispatch_event(root_, "addedToStage");
        }
        return root_;
    }
    return nullptr;
}

void Avm2VM::dispatch_event(const std::shared_ptr<Avm2Object> &target, const std::string &type) {
    if (!target) return;
    auto it = target->listeners.find(type);
    if (it == target->listeners.end() || it->second.empty()) return;
    auto ev = create_event(type);
    ev->props["target"] = Avm2Value::make_object(target);
    ev->props["currentTarget"] = Avm2Value::make_object(target);
    auto copy = it->second;
    for (const auto &listener : copy) {
        if (listener.type == Avm2ValueType::Function && listener.fn) {
            reset_steps();
            call_function(listener.fn, Avm2Value::make_object(target), {Avm2Value::make_object(ev)});
            if (has_exception_) {
                record_compat("AVM2.event_exception:" + type);
                clear_exception();
            }
        }
    }
}

void Avm2VM::dispatch_enter_frame() {
    if (root_) dispatch_event(root_, "enterFrame");
    if (stage_) dispatch_event(stage_, "enterFrame");
}

void Avm2VM::dispatch_mouse_event(const std::string &type, double x, double y) {
    auto ev = create_event(type, true);
    ev->props["stageX"] = Avm2Value::make_number(x);
    ev->props["stageY"] = Avm2Value::make_number(y);
    ev->props["localX"] = Avm2Value::make_number(x);
    ev->props["localY"] = Avm2Value::make_number(y);
    auto target = stage_ ? stage_ : root_;
    if (!target) return;
    auto it = target->listeners.find(type);
    if (it == target->listeners.end()) return;
    auto copy = it->second;
    for (const auto &listener : copy) {
        if (listener.type == Avm2ValueType::Function && listener.fn) {
            reset_steps();
            call_function(listener.fn, Avm2Value::make_object(target), {Avm2Value::make_object(ev)});
            if (has_exception_) clear_exception();
        }
    }
}

void Avm2VM::dispatch_keyboard_event(const std::string &type, uint32_t key_code) {
    auto ev = create_event(type, true);
    ev->props["keyCode"] = Avm2Value::make_uint(key_code);
    auto target = stage_ ? stage_ : root_;
    if (!target) return;
    auto it = target->listeners.find(type);
    if (it == target->listeners.end()) return;
    auto copy = it->second;
    for (const auto &listener : copy) {
        if (listener.type == Avm2ValueType::Function && listener.fn) {
            reset_steps();
            call_function(listener.fn, Avm2Value::make_object(target), {Avm2Value::make_object(ev)});
            if (has_exception_) clear_exception();
        }
    }
}

Avm2Value Avm2VM::get_property(const Avm2Value &obj_val, const std::string &name) {
    if (obj_val.is_null_or_undefined()) {
        record_compat("AVM2.get_on_null:" + name);
        return Avm2Value::make_undefined();
    }
    if (obj_val.type == Avm2ValueType::String) {
        if (name == "length") return Avm2Value::make_int(static_cast<int32_t>(obj_val.str.size()));
        auto scls = find_class("String");
        if (scls) {
            if (const auto *tb = scls->find_instance_trait(name)) {
                if (tb->native_method) {
                    auto fn = std::make_shared<Avm2Function>();
                    fn->name = name;
                    fn->is_native = true;
                    fn->native_fn = tb->native_method;
                    fn->is_bound = true;
                    fn->bound_this = obj_val;
                    return Avm2Value::make_function(fn);
                }
            }
        }
        return Avm2Value::make_undefined();
    }
    if (obj_val.type == Avm2ValueType::Class && obj_val.cls) {
        auto cls = obj_val.cls;
        if (const auto *tb = cls->find_static_trait(name)) {
            if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                if (cls->static_object && tb->slot_id < cls->static_object->slots.size()) {
                    return cls->static_object->slots[tb->slot_id];
                }
                return tb->default_val;
            }
            if (tb->kind == TRAIT_Method) {
                auto fn = std::make_shared<Avm2Function>();
                fn->name = name;
                if (tb->native_method) {
                    fn->is_native = true;
                    fn->native_fn = tb->native_method;
                } else {
                    fn->abc = tb->abc;
                    fn->method_index = tb->method_index;
                    fn->captured_scope = cls->captured_scope;
                }
                fn->is_bound = true;
                fn->bound_this = obj_val;
                return Avm2Value::make_function(fn);
            }
            if (tb->kind == TRAIT_Getter && tb->abc) {
                return execute_method(*tb->abc, tb->method_index, obj_val, {}, cls->captured_scope, cls);
            }
        }
        if (cls->static_object) {
            auto it = cls->static_object->props.find(name);
            if (it != cls->static_object->props.end()) return it->second;
        }
        return Avm2Value::make_undefined();
    }
    if (obj_val.type == Avm2ValueType::Object && obj_val.obj) {
        auto &obj = obj_val.obj;
        // Array index or length
        if (obj->is_array) {
            if (name == "length") return Avm2Value::make_uint(static_cast<uint32_t>(obj->array_items.size()));
            if (!name.empty() && name[0] >= '0' && name[0] <= '9') {
                char *end = nullptr;
                unsigned long idx = std::strtoul(name.c_str(), &end, 10);
                if (end && *end == '\0' && idx < obj->array_items.size()) {
                    return obj->array_items[idx];
                }
            }
        }
        if (obj->is_byte_array && name == "length") {
            return Avm2Value::make_uint(static_cast<uint32_t>(obj->bytes.size()));
        }
        if (obj->is_byte_array && name == "position") {
            return Avm2Value::make_uint(static_cast<uint32_t>(obj->byte_pos));
        }
        if (obj->cls) {
            if (const auto *tb = obj->cls->find_instance_trait(name)) {
                if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                    if (tb->slot_id < obj->slots.size()) return obj->slots[tb->slot_id];
                    return tb->default_val;
                }
                if (tb->kind == TRAIT_Getter || (tb->native_get && tb->kind == TRAIT_Setter)) {
                    if (tb->native_get) return tb->native_get(*this, obj_val, {});
                    if (tb->abc) {
                        return execute_method(*tb->abc, tb->method_index, obj_val, {},
                                              obj->cls->captured_scope, obj->cls);
                    }
                }
                if (tb->kind == TRAIT_Method) {
                    auto fn = std::make_shared<Avm2Function>();
                    fn->name = name;
                    if (tb->native_method) {
                        fn->is_native = true;
                        fn->native_fn = tb->native_method;
                    } else {
                        fn->abc = tb->abc;
                        fn->method_index = tb->method_index;
                        fn->captured_scope = obj->cls->captured_scope;
                        fn->owner_class = obj->cls;
                    }
                    fn->is_bound = true;
                    fn->bound_this = obj_val;
                    return Avm2Value::make_function(fn);
                }
            }
        }
        auto it = obj->props.find(name);
        if (it != obj->props.end()) return it->second;
        return Avm2Value::make_undefined();
    }
    return Avm2Value::make_undefined();
}

void Avm2VM::set_property(const Avm2Value &obj_val, const std::string &name, const Avm2Value &val) {
    if (obj_val.is_null_or_undefined()) {
        record_compat("AVM2.set_on_null:" + name);
        return;
    }
    if (obj_val.type == Avm2ValueType::Class && obj_val.cls) {
        auto cls = obj_val.cls;
        if (const auto *tb = cls->find_static_trait(name)) {
            if ((tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) && cls->static_object) {
                if (tb->slot_id >= cls->static_object->slots.size()) {
                    cls->static_object->slots.resize(tb->slot_id + 1, Avm2Value::make_undefined());
                }
                cls->static_object->slots[tb->slot_id] = val;
                return;
            }
        }
        if (cls->static_object) cls->static_object->props[name] = val;
        return;
    }
    if (obj_val.type == Avm2ValueType::Object && obj_val.obj) {
        auto &obj = obj_val.obj;
        if (obj->is_array) {
            if (name == "length") {
                obj->array_items.resize(static_cast<size_t>(val.to_uint()), Avm2Value::make_undefined());
                return;
            }
            if (!name.empty() && name[0] >= '0' && name[0] <= '9') {
                char *end = nullptr;
                unsigned long idx = std::strtoul(name.c_str(), &end, 10);
                if (end && *end == '\0' && idx < 1000000UL) {
                    if (idx >= obj->array_items.size()) {
                        obj->array_items.resize(idx + 1, Avm2Value::make_undefined());
                    }
                    obj->array_items[idx] = val;
                    return;
                }
            }
        }
        if (obj->is_byte_array && name == "position") {
            obj->byte_pos = static_cast<size_t>(val.to_uint());
            return;
        }
        if (obj->cls) {
            if (const auto *tb = obj->cls->find_instance_trait(name)) {
                if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                    if (tb->slot_id >= obj->slots.size()) {
                        obj->slots.resize(tb->slot_id + 1, Avm2Value::make_undefined());
                    }
                    obj->slots[tb->slot_id] = val;
                    return;
                }
                if (tb->native_set) {
                    tb->native_set(*this, obj_val, {val});
                    return;
                }
                if (tb->kind == TRAIT_Setter && tb->abc) {
                    execute_method(*tb->abc, tb->method_index, obj_val, {val},
                                   obj->cls->captured_scope, obj->cls);
                    return;
                }
            }
        }
        obj->props[name] = val;
    }
}

Avm2Value Avm2VM::call_property(const Avm2Value &obj_val, const std::string &name,
                                const std::vector<Avm2Value> &args) {
    if (obj_val.is_null_or_undefined()) {
        record_compat("AVM2.call_on_null:" + name);
        return Avm2Value::make_undefined();
    }
    Avm2Value prop = get_property(obj_val, name);
    if (prop.type == Avm2ValueType::Function && prop.fn) {
        return call_function(prop.fn, obj_val, args);
    }
    if (prop.type == Avm2ValueType::Class && prop.cls) {
        return construct_class(prop.cls, args);
    }
    record_compat("AVM2.missing_method:" + name);
    return Avm2Value::make_undefined();
}

Avm2Value Avm2VM::call_function(const std::shared_ptr<Avm2Function> &fn,
                                const Avm2Value &this_val,
                                const std::vector<Avm2Value> &args) {
    if (!fn) return Avm2Value::make_undefined();
    stats_.calls_executed++;
    if (call_depth_ >= kMaxCallDepth) {
        record_compat("AVM2.stack_overflow");
        return Avm2Value::make_undefined();
    }
    call_depth_++;
    Avm2Value receiver = fn->is_bound ? fn->bound_this : this_val;
    Avm2Value res;
    if (fn->is_native && fn->native_fn) {
        res = fn->native_fn(*this, receiver, args);
    } else if (fn->abc) {
        res = execute_method(*fn->abc, fn->method_index, receiver, args,
                             fn->captured_scope, fn->owner_class);
    }
    call_depth_--;
    return res;
}

Avm2Value Avm2VM::construct_class(const std::shared_ptr<Avm2Class> &cls,
                                  const std::vector<Avm2Value> &args) {
    if (!cls) return Avm2Value::make_undefined();
    auto obj = create_object(cls);
    // Initialize default instance slot values
    const Avm2Class *cur = cls.get();
    while (cur) {
        for (const auto &kv : cur->instance_traits) {
            if ((kv.second.kind == TRAIT_Slot || kv.second.kind == TRAIT_Const) &&
                kv.second.slot_id < obj->slots.size()) {
                obj->slots[kv.second.slot_id] = kv.second.default_val;
            }
        }
        cur = cur->super_class.get();
    }
    Avm2Value obj_val = Avm2Value::make_object(obj);
    if (cls->native_ctor) {
        Avm2Value r = cls->native_ctor(*this, obj_val, args);
        if (r.type == Avm2ValueType::Object && r.obj) return r;
    } else if (cls->iinit) {
        call_function(cls->iinit, obj_val, args);
    }
    return obj_val;
}

std::shared_ptr<Avm2Object> Avm2VM::find_property_owner(
    const std::string &name,
    const std::vector<std::shared_ptr<Avm2Object>> &scope_stack) const {
    for (int i = static_cast<int>(scope_stack.size()) - 1; i >= 0; --i) {
        const auto &sc = scope_stack[static_cast<size_t>(i)];
        if (!sc) continue;
        if (sc->props.find(name) != sc->props.end()) return sc;
        if (sc->cls) {
            if (sc->cls->find_instance_trait(name)) return sc;
            if (sc->cls->find_static_trait(name)) return sc;
        }
    }
    if (global_->props.find(name) != global_->props.end()) return global_;
    return global_;
}

Avm2Value Avm2VM::get_lex(const std::string &name,
                          const std::vector<std::shared_ptr<Avm2Object>> &scope_stack) {
    auto owner = find_property_owner(name, scope_stack);
    Avm2Value val = get_property(Avm2Value::make_object(owner), name);
    if (val.type == Avm2ValueType::Undefined) {
        auto cls = find_class(name);
        if (cls) return Avm2Value::make_class(cls);
        record_compat("AVM2.unresolved_lex:" + name);
    }
    return val;
}

Avm2Value Avm2VM::execute_method(
    const AbcFile &abc, uint32_t method_index,
    const Avm2Value &this_val,
    const std::vector<Avm2Value> &args,
    const std::vector<std::shared_ptr<Avm2Object>> &captured_scope,
    std::shared_ptr<Avm2Class> owner_class) {
    if (method_index >= abc.methods.size()) return Avm2Value::make_undefined();
    const AbcMethodInfo &mi = abc.methods[method_index];
    if (mi.body_index < 0 || static_cast<size_t>(mi.body_index) >= abc.bodies.size()) {
        return Avm2Value::make_undefined();
    }
    const AbcMethodBody &body = abc.bodies[static_cast<size_t>(mi.body_index)];
    const uint8_t *code = body.code.data();
    size_t code_len = body.code.size();

    std::vector<Avm2Value> locals(std::max<uint32_t>(body.local_count, 1 + static_cast<uint32_t>(args.size()) + 1),
                                  Avm2Value::make_undefined());
    locals[0] = this_val;
    for (size_t i = 0; i < args.size() && i + 1 < locals.size(); ++i) {
        locals[i + 1] = args[i];
    }

    std::vector<Avm2Value> stack;
    stack.reserve(body.max_stack + 4);
    std::vector<std::shared_ptr<Avm2Object>> scope = captured_scope;

    auto pop = [&]() -> Avm2Value {
        if (stack.empty()) return Avm2Value::make_undefined();
        Avm2Value v = std::move(stack.back());
        stack.pop_back();
        return v;
    };
    auto push = [&](Avm2Value v) {
        stack.push_back(std::move(v));
    };
    auto pop_args = [&](uint32_t argc) -> std::vector<Avm2Value> {
        std::vector<Avm2Value> out(argc);
        for (int32_t i = static_cast<int32_t>(argc) - 1; i >= 0; --i) {
            out[static_cast<size_t>(i)] = pop();
        }
        return out;
    };
    auto resolve_mn = [&](uint32_t idx) -> std::string {
        if (idx >= abc.multinames.size()) return "*";
        const AbcMultiname &mn = abc.multinames[idx];
        if (mn.kind == MN_MultinameL || mn.kind == MN_MultinameLA ||
            mn.kind == MN_RTQNameL || mn.kind == MN_RTQNameLA) {
            return pop().to_string();
        }
        return abc.multiname_name(idx);
    };
    auto try_catch = [&](size_t fail_ip) -> bool {
        for (const auto &ex : body.exceptions) {
            if (fail_ip >= ex.from && fail_ip < ex.to) {
                stats_.exceptions_caught++;
                stack.clear();
                push(exception_val_);
                clear_exception();
                return true;
            }
        }
        return false;
    };

    size_t ip = 0;
    while (ip < code_len) {
        if (has_exception_) {
            size_t fail_ip = ip;
            bool caught = false;
            for (const auto &ex : body.exceptions) {
                if (fail_ip >= ex.from && fail_ip < ex.to) {
                    stats_.exceptions_caught++;
                    stack.clear();
                    push(exception_val_);
                    clear_exception();
                    ip = ex.target;
                    caught = true;
                    break;
                }
            }
            if (!caught) return Avm2Value::make_undefined();
            continue;
        }
        if (++stats_.instructions_executed > step_limit_) {
            step_limit_hit_ = true;
            record_compat("AVM2.step_limit_hit");
            return Avm2Value::make_undefined();
        }

        size_t op_ip = ip;
        uint8_t op = code[ip++];
        switch (op) {
            case 0x01: // bkpt
            case 0x02: // nop
            case 0x09: // label
                break;
            case 0x03: { // throw
                Avm2Value ex = pop();
                throw_exception(ex);
                if (try_catch(op_ip)) {
                    for (const auto &ei : body.exceptions) {
                        if (op_ip >= ei.from && op_ip < ei.to) {
                            ip = ei.target;
                            break;
                        }
                    }
                } else {
                    return Avm2Value::make_undefined();
                }
                break;
            }
            case 0x04: { // getsuper
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                push(get_property(obj, nm));
                break;
            }
            case 0x05: { // setsuper
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                Avm2Value val = pop();
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                set_property(obj, nm, val);
                break;
            }
            case 0x06: { uint32_t u = 0; read_u30(code, code_len, ip, u); break; } // dxns
            case 0x07: pop(); break; // dxnslate
            case 0x08: { // kill
                uint32_t reg = 0; read_u30(code, code_len, ip, reg);
                if (reg < locals.size()) locals[reg] = Avm2Value::make_undefined();
                break;
            }
            case 0x0C: { // ifnlt
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!(a.to_number() < b.to_number())) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x0D: { // ifnle
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!(a.to_number() <= b.to_number())) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x0E: { // ifngt
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!(a.to_number() > b.to_number())) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x0F: { // ifnge
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!(a.to_number() >= b.to_number())) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x10: { // jump
                int32_t off = 0; read_s24(code, code_len, ip, off);
                ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x11: { // iftrue
                int32_t off = 0; read_s24(code, code_len, ip, off);
                if (pop().to_bool()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x12: { // iffalse
                int32_t off = 0; read_s24(code, code_len, ip, off);
                if (!pop().to_bool()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x13: { // ifeq
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.abstract_equals(b)) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x14: { // ifne
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!a.abstract_equals(b)) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x15: { // iflt
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.to_number() < b.to_number()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x16: { // ifle
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.to_number() <= b.to_number()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x17: { // ifgt
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.to_number() > b.to_number()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x18: { // ifge
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.to_number() >= b.to_number()) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x19: { // ifstricteq
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (a.strict_equals(b)) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x1A: { // ifstrictne
                int32_t off = 0; read_s24(code, code_len, ip, off);
                Avm2Value b = pop(), a = pop();
                if (!a.strict_equals(b)) ip = static_cast<size_t>(static_cast<intptr_t>(ip) + off);
                break;
            }
            case 0x1B: { // lookupswitch
                size_t base_ip = op_ip;
                int32_t def_off = 0; read_s24(code, code_len, ip, def_off);
                uint32_t case_count = 0; read_u30(code, code_len, ip, case_count);
                std::vector<int32_t> offsets(case_count + 1);
                for (uint32_t i = 0; i <= case_count; ++i) read_s24(code, code_len, ip, offsets[i]);
                int32_t idx = pop().to_int();
                int32_t chosen = (idx >= 0 && static_cast<uint32_t>(idx) <= case_count) ? offsets[static_cast<size_t>(idx)] : def_off;
                ip = static_cast<size_t>(static_cast<intptr_t>(base_ip) + chosen);
                break;
            }
            case 0x1C: // pushwith
            case 0x30: { // pushscope
                Avm2Value v = pop();
                if (v.type == Avm2ValueType::Object && v.obj) scope.push_back(v.obj);
                else if (v.type == Avm2ValueType::Class && v.cls && v.cls->static_object) scope.push_back(v.cls->static_object);
                else scope.push_back(global_);
                break;
            }
            case 0x1D: // popscope
                if (!scope.empty()) scope.pop_back();
                break;
            case 0x20: push(Avm2Value::make_null()); break;
            case 0x21: push(Avm2Value::make_undefined()); break;
            case 0x24: { // pushbyte
                int8_t b = (ip < code_len) ? static_cast<int8_t>(code[ip++]) : 0;
                push(Avm2Value::make_int(b));
                break;
            }
            case 0x25: { // pushshort
                uint32_t v = 0; read_u30(code, code_len, ip, v);
                push(Avm2Value::make_int(static_cast<int16_t>(v)));
                break;
            }
            case 0x26: push(Avm2Value::make_bool(true)); break;
            case 0x27: push(Avm2Value::make_bool(false)); break;
            case 0x28: push(Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN())); break;
            case 0x29: pop(); break; // pop
            case 0x2A: { // dup
                Avm2Value v = stack.empty() ? Avm2Value::make_undefined() : stack.back();
                push(v);
                break;
            }
            case 0x2B: { // swap
                if (stack.size() >= 2) std::swap(stack[stack.size() - 1], stack[stack.size() - 2]);
                break;
            }
            case 0x2C: { // pushstring
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                push(Avm2Value::make_string(abc.get_string(idx)));
                break;
            }
            case 0x2D: { // pushint
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                push(Avm2Value::make_int(idx < abc.ints.size() ? abc.ints[idx] : 0));
                break;
            }
            case 0x2E: { // pushuint
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                push(Avm2Value::make_uint(idx < abc.uints.size() ? abc.uints[idx] : 0));
                break;
            }
            case 0x2F: { // pushdouble
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                push(Avm2Value::make_number(idx < abc.doubles.size() ? abc.doubles[idx] : 0.0));
                break;
            }
            case 0x31: { // pushnamespace
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                push(Avm2Value::make_string(abc.namespace_name(idx)));
                break;
            }
            case 0x32: { // hasnext2
                uint32_t obj_reg = 0, idx_reg = 0;
                read_u30(code, code_len, ip, obj_reg);
                read_u30(code, code_len, ip, idx_reg);
                if (obj_reg >= locals.size() || idx_reg >= locals.size()) {
                    push(Avm2Value::make_bool(false));
                    break;
                }
                Avm2Value o = locals[obj_reg];
                int32_t cur = locals[idx_reg].to_int();
                int32_t total = 0;
                if (o.type == Avm2ValueType::Object && o.obj) {
                    total = o.obj->is_array ? static_cast<int32_t>(o.obj->array_items.size())
                                            : static_cast<int32_t>(o.obj->props.size());
                }
                if (cur < total) {
                    locals[idx_reg] = Avm2Value::make_int(cur + 1);
                    push(Avm2Value::make_bool(true));
                } else {
                    locals[idx_reg] = Avm2Value::make_int(0);
                    push(Avm2Value::make_bool(false));
                }
                break;
            }
            case 0x1E: { // nextname
                int32_t idx = pop().to_int();
                Avm2Value o = pop();
                if (o.type == Avm2ValueType::Object && o.obj && idx > 0) {
                    if (o.obj->is_array) {
                        push(Avm2Value::make_int(idx - 1));
                    } else {
                        int32_t k = 1;
                        bool found = false;
                        for (const auto &kv : o.obj->props) {
                            if (k == idx) { push(Avm2Value::make_string(kv.first)); found = true; break; }
                            ++k;
                        }
                        if (!found) push(Avm2Value::make_undefined());
                    }
                } else {
                    push(Avm2Value::make_undefined());
                }
                break;
            }
            case 0x23: { // nextvalue
                int32_t idx = pop().to_int();
                Avm2Value o = pop();
                if (o.type == Avm2ValueType::Object && o.obj && idx > 0) {
                    if (o.obj->is_array && static_cast<size_t>(idx - 1) < o.obj->array_items.size()) {
                        push(o.obj->array_items[static_cast<size_t>(idx - 1)]);
                    } else {
                        int32_t k = 1;
                        bool found = false;
                        for (const auto &kv : o.obj->props) {
                            if (k == idx) { push(kv.second); found = true; break; }
                            ++k;
                        }
                        if (!found) push(Avm2Value::make_undefined());
                    }
                } else {
                    push(Avm2Value::make_undefined());
                }
                break;
            }
            case 0x40: { // newfunction
                uint32_t midx = 0; read_u30(code, code_len, ip, midx);
                auto fn = std::make_shared<Avm2Function>();
                fn->abc = &abc;
                fn->method_index = midx;
                fn->captured_scope = scope;
                fn->owner_class = owner_class;
                push(Avm2Value::make_function(fn));
                break;
            }
            case 0x41: { // call
                uint32_t argc = 0; read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                Avm2Value recv = pop();
                Avm2Value fn = pop();
                if (fn.type == Avm2ValueType::Function && fn.fn) push(call_function(fn.fn, recv, cargs));
                else if (fn.type == Avm2ValueType::Class && fn.cls) push(construct_class(fn.cls, cargs));
                else push(Avm2Value::make_undefined());
                break;
            }
            case 0x42: { // construct
                uint32_t argc = 0; read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                Avm2Value ctor = pop();
                if (ctor.type == Avm2ValueType::Class && ctor.cls) push(construct_class(ctor.cls, cargs));
                else push(Avm2Value::make_undefined());
                break;
            }
            case 0x45: { // callsuper
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                if (owner_class && owner_class->super_class) {
                    if (const auto *tb = owner_class->super_class->find_instance_trait(nm)) {
                        if (tb->native_method) push(tb->native_method(*this, obj, cargs));
                        else if (tb->abc) push(execute_method(*tb->abc, tb->method_index, obj, cargs, owner_class->super_class->captured_scope, owner_class->super_class));
                        else push(Avm2Value::make_undefined());
                        break;
                    }
                }
                push(call_property(obj, nm, cargs));
                break;
            }
            case 0x46: { // callproperty
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                push(call_property(obj, nm, cargs));
                break;
            }
            case 0x47: // returnvoid
                return Avm2Value::make_undefined();
            case 0x48: // returnvalue
                return pop();
            case 0x49: { // constructsuper
                uint32_t argc = 0; read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                Avm2Value obj = pop();
                if (owner_class && owner_class->super_class) {
                    if (owner_class->super_class->native_ctor) {
                        owner_class->super_class->native_ctor(*this, obj, cargs);
                    } else if (owner_class->super_class->iinit) {
                        call_function(owner_class->super_class->iinit, obj, cargs);
                    }
                }
                break;
            }
            case 0x4A: { // constructprop
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                Avm2Value ctor = get_property(obj, nm);
                if (ctor.type == Avm2ValueType::Undefined) {
                    if (auto cls = find_class(nm)) ctor = Avm2Value::make_class(cls);
                }
                if (ctor.type == Avm2ValueType::Class && ctor.cls) push(construct_class(ctor.cls, cargs));
                else {
                    record_compat("AVM2.missing_ctor:" + nm);
                    push(Avm2Value::make_object(create_object(find_class("Object"))));
                }
                break;
            }
            case 0x4C: { // callproplex
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                push(call_property(obj, nm, cargs));
                break;
            }
            case 0x4E: { // callsupervoid
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                if (owner_class && owner_class->super_class) {
                    if (const auto *tb = owner_class->super_class->find_instance_trait(nm)) {
                        if (tb->native_method) tb->native_method(*this, obj, cargs);
                        else if (tb->abc) execute_method(*tb->abc, tb->method_index, obj, cargs, owner_class->super_class->captured_scope, owner_class->super_class);
                        break;
                    }
                }
                call_property(obj, nm, cargs);
                break;
            }
            case 0x4F: { // callpropvoid
                uint32_t idx = 0, argc = 0;
                read_u30(code, code_len, ip, idx);
                read_u30(code, code_len, ip, argc);
                auto cargs = pop_args(argc);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                call_property(obj, nm, cargs);
                break;
            }
            case 0x53: { // applytype
                uint32_t argc = 0; read_u30(code, code_len, ip, argc);
                for (uint32_t i = 0; i < argc; ++i) pop();
                // Leave base type (e.g. Vector) on stack
                break;
            }
            case 0x55: { // newobject
                uint32_t count = 0; read_u30(code, code_len, ip, count);
                auto obj = create_object(find_class("Object"));
                for (uint32_t i = 0; i < count; ++i) {
                    Avm2Value val = pop();
                    std::string key = pop().to_string();
                    obj->props[key] = val;
                }
                push(Avm2Value::make_object(obj));
                break;
            }
            case 0x56: { // newarray
                uint32_t count = 0; read_u30(code, code_len, ip, count);
                push(Avm2Value::make_object(create_array(pop_args(count))));
                break;
            }
            case 0x57: // newactivation
                push(Avm2Value::make_object(std::make_shared<Avm2Object>()));
                break;
            case 0x58: { // newclass
                uint32_t cidx = 0; read_u30(code, code_len, ip, cidx);
                pop(); // base class on stack
                register_class_from_abc(abc, cidx, scope);
                if (cidx < abc.instances.size()) {
                    std::string nm = abc.multiname_name(abc.instances[cidx].name);
                    auto cls = find_class(nm);
                    if (cls) push(Avm2Value::make_class(cls));
                    else push(Avm2Value::make_undefined());
                } else {
                    push(Avm2Value::make_undefined());
                }
                break;
            }
            case 0x5A: { // newcatch
                uint32_t eidx = 0; read_u30(code, code_len, ip, eidx);
                push(Avm2Value::make_object(std::make_shared<Avm2Object>()));
                break;
            }
            case 0x5D: // findpropstrict
            case 0x5E: // findproperty
            case 0x5F: { // finddef
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string nm = resolve_mn(idx);
                push(Avm2Value::make_object(find_property_owner(nm, scope)));
                break;
            }
            case 0x60: { // getlex
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string nm = abc.multiname_name(idx);
                push(get_lex(nm, scope));
                break;
            }
            case 0x61: // setproperty
            case 0x68: { // initproperty
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                Avm2Value val = pop();
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                set_property(obj, nm, val);
                break;
            }
            case 0x62: { // getlocal
                uint32_t reg = 0; read_u30(code, code_len, ip, reg);
                push(reg < locals.size() ? locals[reg] : Avm2Value::make_undefined());
                break;
            }
            case 0x63: { // setlocal
                uint32_t reg = 0; read_u30(code, code_len, ip, reg);
                Avm2Value v = pop();
                if (reg >= locals.size()) locals.resize(reg + 1, Avm2Value::make_undefined());
                locals[reg] = std::move(v);
                break;
            }
            case 0x64: // getglobalscope
                push(Avm2Value::make_object(global_));
                break;
            case 0x65: { // getscopeobject
                uint8_t sidx = (ip < code_len) ? code[ip++] : 0;
                if (sidx < scope.size()) push(Avm2Value::make_object(scope[sidx]));
                else push(Avm2Value::make_object(global_));
                break;
            }
            case 0x66: { // getproperty
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                push(get_property(obj, nm));
                break;
            }
            case 0x6A: { // deleteproperty
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string nm = resolve_mn(idx);
                Avm2Value obj = pop();
                bool deleted = false;
                if (obj.type == Avm2ValueType::Object && obj.obj) {
                    deleted = obj.obj->props.erase(nm) > 0;
                }
                push(Avm2Value::make_bool(deleted));
                break;
            }
            case 0x6C: { // getslot
                uint32_t sid = 0; read_u30(code, code_len, ip, sid);
                Avm2Value obj = pop();
                if (obj.type == Avm2ValueType::Object && obj.obj && sid < obj.obj->slots.size()) {
                    push(obj.obj->slots[sid]);
                } else {
                    push(Avm2Value::make_undefined());
                }
                break;
            }
            case 0x6D: { // setslot
                uint32_t sid = 0; read_u30(code, code_len, ip, sid);
                Avm2Value val = pop();
                Avm2Value obj = pop();
                if (obj.type == Avm2ValueType::Object && obj.obj) {
                    if (sid >= obj.obj->slots.size()) obj.obj->slots.resize(sid + 1, Avm2Value::make_undefined());
                    obj.obj->slots[sid] = std::move(val);
                }
                break;
            }
            case 0x6E: { // getglobalslot
                uint32_t sid = 0; read_u30(code, code_len, ip, sid);
                push(sid < global_->slots.size() ? global_->slots[sid] : Avm2Value::make_undefined());
                break;
            }
            case 0x6F: { // setglobalslot
                uint32_t sid = 0; read_u30(code, code_len, ip, sid);
                Avm2Value val = pop();
                if (sid >= global_->slots.size()) global_->slots.resize(sid + 1, Avm2Value::make_undefined());
                global_->slots[sid] = std::move(val);
                break;
            }
            case 0x70: case 0x85: push(Avm2Value::make_string(pop().to_string())); break; // convert_s / coerce_s
            case 0x73: case 0x83: push(Avm2Value::make_int(pop().to_int())); break; // convert_i / coerce_i
            case 0x74: case 0x88: push(Avm2Value::make_uint(pop().to_uint())); break; // convert_u / coerce_u
            case 0x75: case 0x84: push(Avm2Value::make_number(pop().to_number())); break; // convert_d / coerce_d
            case 0x76: case 0x81: push(Avm2Value::make_bool(pop().to_bool())); break; // convert_b / coerce_b
            case 0x77: case 0x89: break; // convert_o / coerce_o
            case 0x80: { uint32_t u = 0; read_u30(code, code_len, ip, u); break; } // coerce
            case 0x82: break; // coerce_a
            case 0x86: { // astype
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string tname = abc.multiname_name(idx);
                Avm2Value val = pop();
                auto target = find_class(tname);
                if (target && val.type == Avm2ValueType::Object && val.obj && val.obj->cls &&
                    val.obj->cls->is_subclass_of(target.get())) {
                    push(val);
                } else if (tname == "String" && val.type == Avm2ValueType::String) {
                    push(val);
                } else if ((tname == "Number" || tname == "int" || tname == "uint") && val.is_numeric()) {
                    push(val);
                } else if (tname == "Boolean" && val.type == Avm2ValueType::Bool) {
                    push(val);
                } else {
                    push(Avm2Value::make_null());
                }
                break;
            }
            case 0x87: { // astypelate
                Avm2Value type_v = pop();
                Avm2Value val = pop();
                if (type_v.type == Avm2ValueType::Class && type_v.cls &&
                    val.type == Avm2ValueType::Object && val.obj && val.obj->cls &&
                    val.obj->cls->is_subclass_of(type_v.cls.get())) {
                    push(val);
                } else {
                    push(Avm2Value::make_null());
                }
                break;
            }
            case 0x90: push(Avm2Value::make_number(-pop().to_number())); break; // negate
            case 0x91: push(Avm2Value::make_number(pop().to_number() + 1.0)); break; // increment
            case 0x92: { uint32_t r = 0; read_u30(code, code_len, ip, r); if (r < locals.size()) locals[r] = Avm2Value::make_number(locals[r].to_number() + 1.0); break; }
            case 0x93: push(Avm2Value::make_number(pop().to_number() - 1.0)); break; // decrement
            case 0x94: { uint32_t r = 0; read_u30(code, code_len, ip, r); if (r < locals.size()) locals[r] = Avm2Value::make_number(locals[r].to_number() - 1.0); break; }
            case 0x95: push(Avm2Value::make_string(pop().type_of())); break; // typeof
            case 0x96: push(Avm2Value::make_bool(!pop().to_bool())); break; // not
            case 0x97: push(Avm2Value::make_int(~pop().to_int())); break; // bitnot
            case 0xA0: { // add
                Avm2Value b = pop(), a = pop();
                if (a.type == Avm2ValueType::String || b.type == Avm2ValueType::String) {
                    push(Avm2Value::make_string(a.to_string() + b.to_string()));
                } else {
                    push(Avm2Value::make_number(a.to_number() + b.to_number()));
                }
                break;
            }
            case 0xA1: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_number(a.to_number() - b.to_number())); break; }
            case 0xA2: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_number(a.to_number() * b.to_number())); break; }
            case 0xA3: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_number(a.to_number() / b.to_number())); break; }
            case 0xA4: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_number(std::fmod(a.to_number(), b.to_number()))); break; }
            case 0xA5: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() << (b.to_uint() & 0x1F))); break; }
            case 0xA6: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() >> (b.to_uint() & 0x1F))); break; }
            case 0xA7: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_uint(a.to_uint() >> (b.to_uint() & 0x1F))); break; }
            case 0xA8: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() & b.to_int())); break; }
            case 0xA9: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() | b.to_int())); break; }
            case 0xAA: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() ^ b.to_int())); break; }
            case 0xAB: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.abstract_equals(b))); break; }
            case 0xAC: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.strict_equals(b))); break; }
            case 0xAD: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.to_number() < b.to_number())); break; }
            case 0xAE: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.to_number() <= b.to_number())); break; }
            case 0xAF: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.to_number() > b.to_number())); break; }
            case 0xB0: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_bool(a.to_number() >= b.to_number())); break; }
            case 0xB1: // instanceof
            case 0xB3: { // istypelate
                Avm2Value type_v = pop();
                Avm2Value val = pop();
                bool ok = false;
                if (type_v.type == Avm2ValueType::Class && type_v.cls &&
                    val.type == Avm2ValueType::Object && val.obj && val.obj->cls) {
                    ok = val.obj->cls->is_subclass_of(type_v.cls.get());
                }
                push(Avm2Value::make_bool(ok));
                break;
            }
            case 0xB2: { // istype
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                std::string tname = abc.multiname_name(idx);
                Avm2Value val = pop();
                auto target = find_class(tname);
                bool ok = (target && val.type == Avm2ValueType::Object && val.obj && val.obj->cls &&
                           val.obj->cls->is_subclass_of(target.get()));
                push(Avm2Value::make_bool(ok));
                break;
            }
            case 0xB4: { // in
                Avm2Value obj = pop();
                std::string key = pop().to_string();
                bool ok = (obj.type == Avm2ValueType::Object && obj.obj &&
                           obj.obj->props.find(key) != obj.obj->props.end());
                push(Avm2Value::make_bool(ok));
                break;
            }
            case 0xC0: push(Avm2Value::make_int(pop().to_int() + 1)); break; // increment_i
            case 0xC1: push(Avm2Value::make_int(pop().to_int() - 1)); break; // decrement_i
            case 0xC2: { uint32_t r = 0; read_u30(code, code_len, ip, r); if (r < locals.size()) locals[r] = Avm2Value::make_int(locals[r].to_int() + 1); break; }
            case 0xC3: { uint32_t r = 0; read_u30(code, code_len, ip, r); if (r < locals.size()) locals[r] = Avm2Value::make_int(locals[r].to_int() - 1); break; }
            case 0xC4: push(Avm2Value::make_int(-pop().to_int())); break; // negate_i
            case 0xC5: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() + b.to_int())); break; }
            case 0xC6: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() - b.to_int())); break; }
            case 0xC7: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(a.to_int() * b.to_int())); break; }
            case 0xD0: push(locals.size() > 0 ? locals[0] : Avm2Value::make_undefined()); break;
            case 0xD1: push(locals.size() > 1 ? locals[1] : Avm2Value::make_undefined()); break;
            case 0xD2: push(locals.size() > 2 ? locals[2] : Avm2Value::make_undefined()); break;
            case 0xD3: push(locals.size() > 3 ? locals[3] : Avm2Value::make_undefined()); break;
            case 0xD4: if (locals.size() > 0) locals[0] = pop(); break;
            case 0xD5: if (locals.size() > 1) locals[1] = pop(); break;
            case 0xD6: if (locals.size() > 2) locals[2] = pop(); break;
            case 0xD7: if (locals.size() > 3) locals[3] = pop(); break;
            case 0xEF: { // debug
                if (ip < code_len) ip++;
                uint32_t u = 0; read_u30(code, code_len, ip, u);
                if (ip < code_len) ip++;
                read_u30(code, code_len, ip, u);
                break;
            }
            case 0xF0: case 0xF1: case 0xF2: { // debugline / debugfile / bkptline
                uint32_t u = 0; read_u30(code, code_len, ip, u);
                break;
            }
            default: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "AVM2.opcode_0x%02X", op);
                record_compat(buf);
                return Avm2Value::make_undefined();
            }
        }
    }
    return Avm2Value::make_undefined();
}

} // namespace f3d_avm2

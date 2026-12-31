#include "as3_math.hpp"
#include "avm2_vm.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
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
        case Avm2ValueType::String:
            return f3d_as3::as3_str_num(str.c_str());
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
        default:
            return f3d_as3::as3_to_int32(to_number());
    }
}

uint32_t Avm2Value::to_uint() const {
    switch (type) {
        case Avm2ValueType::UInt:
            return num.u;
        case Avm2ValueType::Int:
            return static_cast<uint32_t>(num.i);
        case Avm2ValueType::Bool:
            return num.b ? 1u : 0u;
        default:
            return f3d_as3::as3_to_uint32(to_number());
    }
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
            std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(num.i));
            return buf;
        case Avm2ValueType::UInt:
            std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned int>(num.u));
            return buf;
        case Avm2ValueType::Number:
            return f3d_as3::as3_num_str_base10(num.d);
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
    const Avm2Class *cur = this;
    while (cur) {
        auto it = cur->static_traits.find(prop_name);
        if (it != cur->static_traits.end()) return &it->second;
        cur = cur->super_class.get();
    }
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
    cls_string_ = find_class("String");
    cls_number_ = find_class("Number");
    cls_boolean_ = find_class("Boolean");
    cls_function_ = find_class("Function");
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

std::shared_ptr<Avm2Class> Avm2VM::resolve_class(const std::string &name) {
    if (auto cls = find_class(name)) return cls;
    ensure_script_for_name(name);
    return find_class(name);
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
        if (obj->symbol_id != 0) {
            auto fcit = symbol_frame_counts_.find(obj->symbol_id);
            if (fcit != symbol_frame_counts_.end() && fcit->second > 0) {
                obj->total_frames = fcit->second;
            }
        }
        // Allocate slots from inheritance chain
        uint32_t max_slot = 0;
        const Avm2Class *cur = cls.get();
        while (cur) {
            if (cur->max_instance_slot > max_slot) max_slot = cur->max_instance_slot;
            cur = cur->super_class.get();
        }
        if (max_slot > 0) obj->slots.resize(max_slot + 1, Avm2Value::make_undefined());
    }
    tracked_objects_.push_back(obj);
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
    ev->props["defaultPrevented"] = Avm2Value::make_bool(false);
    return ev;
}

bool Avm2VM::read_local_asset(const std::string &url, std::vector<uint8_t> &out) const {
    out.clear();
    if (!file_reader || url.empty()) {
        log_debug("local asset read skipped: empty URL or no file reader");
        return false;
    }

    std::string path = url;
    bool has_local_scheme = false;
    std::string remote_prefix;
    if (path.compare(0, 5, "app:/") == 0 || path.compare(0, 5, "app:\\") == 0) {
        path.erase(0, 5);
        has_local_scheme = true;
    } else if (path.compare(0, 7, "romfs:/") == 0 || path.compare(0, 7, "romfs:\\") == 0) {
        path.erase(0, 7);
        has_local_scheme = true;
    } else {
        const auto make_remote_prefix = [](const std::string &absolute, std::string &prefix,
                                           std::string &resource) -> bool {
            const size_t scheme = absolute.find("://");
            if (scheme == std::string::npos) return false;
            const std::string protocol = absolute.substr(0, scheme);
            if (protocol != "http" && protocol != "https") return false;
            const size_t host_start = scheme + 3;
            const size_t path_start = absolute.find_first_of("/?#", host_start);
            const std::string host = absolute.substr(host_start,
                path_start == std::string::npos ? std::string::npos : path_start - host_start);
            if (host.empty() || host.find('@') != std::string::npos || host.find('\\') != std::string::npos)
                return false;
            prefix = "external/" + host;
            resource = path_start == std::string::npos ? "index.swf" : absolute.substr(path_start);
            if (!resource.empty() && (resource.front() == '?' || resource.front() == '#'))
                resource = "index.swf";
            return true;
        };

        std::string remote_resource;
        if (make_remote_prefix(path, remote_prefix, remote_resource)) {
            path = std::move(remote_resource);
        } else if (path.find("://") != std::string::npos || path.find(':') != std::string::npos) {
            log_debug("asset rejected (unsupported URL scheme): " + url);
            return false;
        } else if (make_remote_prefix(base_url_, remote_prefix, remote_resource)) {
            const size_t base_query = remote_resource.find_first_of("?#");
            if (base_query != std::string::npos) remote_resource.resize(base_query);
            const size_t slash = remote_resource.find_last_of('/');
            const std::string base_dir = slash == std::string::npos
                ? std::string("/") : remote_resource.substr(0, slash + 1);
            if (!path.empty() && (path.front() == '/' || path.front() == '\\')) {
                log_debug("asset rejected (rooted URL path): " + url);
                return false;
            }
            path = base_dir + path;
        }
    }

    const size_t query = path.find_first_of("?#");
    if (query != std::string::npos) path.resize(query);
    if (path.empty()) return false;

    auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string decoded;
    decoded.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%') {
            if (i + 2 >= path.size()) return false;
            const int hi = hex_value(path[i + 1]);
            const int lo = hex_value(path[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const char value = static_cast<char>((hi << 4) | lo);
            if (value == '\0') return false;
            decoded.push_back(value);
            i += 2;
        } else {
            decoded.push_back(path[i]);
        }
    }
    std::replace(decoded.begin(), decoded.end(), '\\', '/');
    if (!remote_prefix.empty()) {
        while (!decoded.empty() && decoded.front() == '/') decoded.erase(decoded.begin());
        decoded = remote_prefix + "/" + decoded;
    }
    if (has_local_scheme) {
        while (!decoded.empty() && decoded.front() == '/') decoded.erase(decoded.begin());
    } else if (decoded.front() == '/') {
        return false;
    }
    if (decoded.empty() || decoded.find(':') != std::string::npos) return false;

    size_t segment_start = 0;
    while (segment_start <= decoded.size()) {
        const size_t segment_end = decoded.find('/', segment_start);
        const size_t end = segment_end == std::string::npos ? decoded.size() : segment_end;
        const std::string segment = decoded.substr(segment_start, end - segment_start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (segment_end == std::string::npos) break;
        segment_start = segment_end + 1;
    }
    const bool loaded = file_reader(decoded, out);
    std::ostringstream message;
    message << "asset " << (loaded ? "loaded" : "missing") << ": " << decoded;
    if (loaded) message << " (" << out.size() << " bytes)";
    log_debug(message.str());
    return loaded;
}

void Avm2VM::record_compat(const std::string &api) {
    uint32_t &count = compat_[api];
    ++count;
    if (count == 1) log_debug("compatibility gap: " + api);
}

void Avm2VM::log_debug(const std::string &message) const {
    if (debug_logger) debug_logger(message);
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
    frame_interval_ms_ = pkg.frame_rate > 0.0
        ? 1000.0 / std::min(240.0, std::max(1.0, static_cast<double>(pkg.frame_rate)))
        : 1000.0 / 30.0;
    last_enter_frame_ms_ = -1.0;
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
        auto li = create_object(find_class("flash.display.LoaderInfo"));
        if (li) {
            li->props["bytesLoaded"] = Avm2Value::make_uint(100);
            li->props["bytesTotal"] = Avm2Value::make_uint(100);
            const std::string movie_url = base_url_.empty() ? "app:/game.swf" : base_url_;
            li->props["url"] = Avm2Value::make_string(movie_url);
            li->props["loaderURL"] = Avm2Value::make_string(movie_url);
            li->props["contentType"] = Avm2Value::make_string("application/x-shockwave-flash");
            li->props["sameDomain"] = Avm2Value::make_bool(true);
            li->props["childAllowsParent"] = Avm2Value::make_bool(true);
            li->props["parentAllowsChild"] = Avm2Value::make_bool(true);
            li->props["width"] = Avm2Value::make_uint(pkg.width);
            li->props["height"] = Avm2Value::make_uint(pkg.height);
            li->props["frameRate"] = Avm2Value::make_number(pkg.frame_rate);
            li->props["swfVersion"] = Avm2Value::make_uint(pkg.swf_version > 0 ? pkg.swf_version : 10u);
            li->props["actionScriptVersion"] = Avm2Value::make_uint(3u);
            li->props["parameters"] = Avm2Value::make_object(create_object(find_class("Object")));
            if (auto ed_cls = find_class("flash.events.EventDispatcher")) {
                li->props["sharedEvents"] = Avm2Value::make_object(create_object(ed_cls));
            }
            if (auto ad = find_class("flash.system.ApplicationDomain")) {
                if (ad->static_object) {
                    auto ad_it = ad->static_object->props.find("currentDomain");
                    if (ad_it != ad->static_object->props.end() && !ad_it->second.is_null_or_undefined()) {
                        li->props["applicationDomain"] = ad_it->second;
                    }
                }
            }
            stage_->props["loaderInfo"] = Avm2Value::make_object(li);
        }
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
        if (!cls->super_class) {
            ensure_script_for_name(super_q);
            cls->super_class = find_class(super_q);
            if (!cls->super_class) {
                ensure_script_for_name(super_short);
                cls->super_class = find_class(super_short);
            }
        }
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
        if (tr.kind == TRAIT_Getter || tr.kind == TRAIT_Setter) {
            Avm2TraitBinding &tb = cls->instance_traits[tname];
            if (tb.kind != TRAIT_Getter && tb.kind != TRAIT_Setter) tb.kind = tr.kind;
            tb.abc = &abc;
            tb.method_index = tr.method_or_class;
            if (tr.kind == TRAIT_Getter) {
                tb.has_getter = true;
                tb.getter_abc = &abc;
                tb.getter_method = tr.method_or_class;
            } else {
                tb.has_setter = true;
                tb.setter_abc = &abc;
                tb.setter_method = tr.method_or_class;
            }
            continue;
        }
        Avm2TraitBinding tb;
        tb.kind = tr.kind;
        tb.abc = &abc;
        if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
            tb.slot_id = tr.slot_id != 0 ? tr.slot_id : next_slot++;
            if (tb.slot_id > cls->max_instance_slot) cls->max_instance_slot = tb.slot_id;
            tb.default_val = resolve_const_value(abc, tr.vindex, tr.vkind);
        } else if (tr.kind == TRAIT_Method) {
            tb.method_index = tr.method_or_class;
        }
        cls->instance_traits[tname] = std::move(tb);
    }

    // Static traits
    uint32_t next_s_slot = 1;
    for (const auto &tr : cinfo.traits) {
        std::string tname = abc.multiname_name(tr.name);
        if (tname.empty()) continue;
        if (tr.kind == TRAIT_Getter || tr.kind == TRAIT_Setter) {
            Avm2TraitBinding &tb = cls->static_traits[tname];
            if (tb.kind != TRAIT_Getter && tb.kind != TRAIT_Setter) tb.kind = tr.kind;
            tb.abc = &abc;
            tb.method_index = tr.method_or_class;
            if (tr.kind == TRAIT_Getter) {
                tb.has_getter = true;
                tb.getter_abc = &abc;
                tb.getter_method = tr.method_or_class;
            } else {
                tb.has_setter = true;
                tb.setter_abc = &abc;
                tb.setter_method = tr.method_or_class;
            }
            continue;
        }
        Avm2TraitBinding tb;
        tb.kind = tr.kind;
        tb.abc = &abc;
        if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
            tb.slot_id = tr.slot_id != 0 ? tr.slot_id : next_s_slot++;
            if (tb.slot_id > cls->max_static_slot) cls->max_static_slot = tb.slot_id;
            tb.default_val = resolve_const_value(abc, tr.vindex, tr.vkind);
        } else if (tr.kind == TRAIT_Method) {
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

    // Mochi's online services library refuses to start when it cannot identify
    // an attached Flash container. The games' own frame content is local, so
    // treat this optional ad/score service as offline instead of throwing out
    // of its static initializer and leaving the preloader stopped.
    if (full_name == "mochi.as3.MochiServices") {
        add_native_static_method(cls, "connect",
            [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
                if (self.obj) {
                    self.obj->props["_connected"] = Avm2Value::make_bool(false);
                    self.obj->props["_connecting"] = Avm2Value::make_bool(false);
                    self.obj->props["netup"] = Avm2Value::make_bool(false);
                    self.obj->props["netupAttempted"] = Avm2Value::make_bool(true);
                }
                v.record_compat("AVM2.offline_service:MochiServices.connect");
                return Avm2Value::make_undefined();
            });
        add_native_static_method(cls, "disconnect",
            [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
                if (self.obj) self.obj->props["_connected"] = Avm2Value::make_bool(false);
                return Avm2Value::make_undefined();
            });
    }
    if (full_name == "mochi.as3.MochiScores") {
        for (const char *method : {"showLeaderboard", "closeLeaderboard", "getPlayerInfo",
                                   "submit", "requestList"}) {
            add_native_static_method(cls, method,
                [method](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
                    v.record_compat(std::string("AVM2.offline_service:MochiScores.") + method);
                    return Avm2Value::make_undefined();
                });
        }
    }

    // Run cinit
    if (!cls->initialized && cls->cinit && !cls->is_interface) {
        cls->initialized = true;
        call_function(cls->cinit, Avm2Value::make_class(cls), {});
    }
}

void Avm2VM::index_scripts(const AbcFile &abc) {
    for (uint32_t s = 0; s < abc.scripts.size(); ++s) {
        const auto &sc = abc.scripts[s];
        for (const auto &tr : sc.traits) {
            std::string tname = abc.multiname_name(tr.name);
            if (!tname.empty()) {
                script_index_by_name_[tname] = ScriptRef{&abc, s};
            }
            std::string qname = abc.multiname_qname(tr.name);
            if (!qname.empty()) {
                script_index_by_name_[qname] = ScriptRef{&abc, s};
            }
        }
    }
}

void Avm2VM::ensure_script_for_name(const std::string &name) {
    auto it = script_index_by_name_.find(name);
    if (it == script_index_by_name_.end()) {
        // Try short name after ':' or '.'
        auto pos = name.find_last_of(".:");
        if (pos != std::string::npos) {
            it = script_index_by_name_.find(name.substr(pos + 1));
        }
    }
    if (it != script_index_by_name_.end() && it->second.abc) {
        run_script(*it->second.abc, it->second.script_index);
    }
}

void Avm2VM::run_script(const AbcFile &abc, uint32_t script_index) {
    if (script_index >= abc.scripts.size()) return;
    auto key = std::make_pair(&abc, script_index);
    uint8_t &state = script_state_[key];
    if (state != 0) return; // already running or done
    state = 1;

    const auto &sc = abc.scripts[script_index];
    for (const auto &tr : sc.traits) {
        const std::string trait_name = abc.multiname_name(tr.name);
        if (tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) {
            if (tr.slot_id > 0) {
                if (global_->slots.size() <= tr.slot_id) global_->slots.resize(tr.slot_id + 1);
                const Avm2Value value = resolve_const_value(abc, tr.vindex, tr.vkind);
                global_->slots[tr.slot_id] = value;
                if (!trait_name.empty()) global_->props[trait_name] = value;
            }
        } else if (tr.kind == TRAIT_Method || tr.kind == TRAIT_Function) {
            if (!trait_name.empty()) {
                auto fn = std::make_shared<Avm2Function>();
                fn->name = trait_name;
                fn->abc = &abc;
                fn->method_index = tr.method_or_class;
                fn->captured_scope = {global_};
                global_->props[trait_name] = Avm2Value::make_function(fn);
            }
        } else if (tr.kind == TRAIT_Class) {
            if (tr.slot_id > 0 && global_->slots.size() <= tr.slot_id) {
                global_->slots.resize(tr.slot_id + 1);
            }
        }
    }
    execute_method(abc, sc.init, Avm2Value::make_object(global_), {}, {global_}, nullptr);
    stats_.scripts_run++;
    if (has_exception_) {
        record_compat("AVM2.uncaught_exception:" + exception_val_.to_string());
        clear_exception();
    }
    state = 2;
}

bool Avm2VM::run_abc(const AbcFile &abc, std::string &error) {
    (void)error;
    index_scripts(abc);
    for (uint32_t s = 0; s < abc.scripts.size(); ++s) {
        reset_steps();
        run_script(abc, s);
    }
    return true;
}

bool Avm2VM::run_scripts(std::string &error) {
    (void)error;
    // First index ALL scripts across ALL ABC blocks so frame1 <-> frame2 and Box2D resolve lazily
    for (const auto &abc : abc_files_) {
        index_scripts(abc);
    }
    for (const auto &abc : abc_files_) {
        for (uint32_t s = 0; s < abc.scripts.size(); ++s) {
            reset_steps();
            run_script(abc, s);
        }
    }
    // The local caurina Tweener library recursively registers hundreds of
    // easing functions. Keep its useful endpoint behavior without allowing
    // that library bootstrap to exhaust the small 3DS call stack.
    if (auto tweener = find_class("caurina.transitions.Tweener")) {
        add_native_static_method(tweener, "addTween",
            [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
                if (args.size() >= 2 && args[0].obj && args[1].obj) {
                    static const std::unordered_set<std::string> kTweenMetadata = {
                        "time", "delay", "transition", "onStart", "onUpdate", "onComplete",
                        "onStartParams", "onUpdateParams", "onCompleteParams", "onStartScope",
                        "onUpdateScope", "onCompleteScope", "rounded", "useFrames", "overwrite"
                    };
                    for (const auto &kv : args[1].obj->props) {
                        if (kTweenMetadata.find(kv.first) == kTweenMetadata.end())
                            v.set_property(args[0], kv.first, kv.second);
                    }
                }
                return Avm2Value::make_bool(true);
            });
        add_native_static_method(tweener, "removeTweens",
            [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
                return Avm2Value::make_undefined();
            });
        add_native_static_method(tweener, "removeAllTweens",
            [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
                return Avm2Value::make_undefined();
            });
    }
    return true;
}

static void bind_child_slot(const std::shared_ptr<Avm2Object> &parent,
                            const std::string &name,
                            const std::shared_ptr<Avm2Object> &child) {
    if (!parent || !child || name.empty()) return;
    const Avm2Value val = Avm2Value::make_object(child);
    parent->props[name] = val;
    if (parent->cls) {
        if (const auto *tb = parent->cls->find_instance_trait(name)) {
            if ((tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) &&
                tb->slot_id < parent->slots.size()) {
                parent->slots[tb->slot_id] = val;
            }
        }
    }
}

std::shared_ptr<Avm2Object> Avm2VM::ensure_named_child(
    const std::shared_ptr<Avm2Object> &parent,
    const std::string &name,
    uint16_t symbol_id,
    double x, double y, double w, double h) {
    if (!parent || name.empty()) return nullptr;
    for (const auto &ch : parent->children) {
        if (ch && ch->name == name) {
            ch->symbol_id = symbol_id;
            ch->x = x;
            ch->y = y;
            ch->width = w;
            ch->height = h;
            bind_child_slot(parent, name, ch);
            return ch;
        }
    }
    std::shared_ptr<Avm2Class> linked_class;
    for (const auto &symbol_class : symbol_classes_) {
        if (symbol_class.character_id != symbol_id) continue;
        linked_class = resolve_class(symbol_class.name);
        if (linked_class && linked_class->is_display_class) break;
        linked_class.reset();
    }
    std::shared_ptr<Avm2Object> mc;
    if (linked_class) {
        Avm2Value instance = construct_class(linked_class, {});
        if (instance.type == Avm2ValueType::Object) mc = instance.obj;
    }
    if (!mc) mc = create_object(find_class("flash.display.MovieClip"));
    if (!mc) return nullptr;
    mc->is_display_object = true;
    mc->name = name;
    mc->symbol_id = symbol_id;
    mc->x = x;
    mc->y = y;
    mc->width = w;
    mc->height = h;
    mc->parent = parent;
    parent->children.push_back(mc);
    bind_child_slot(parent, name, mc);
    return mc;
}

void Avm2VM::set_symbol_frame_count(uint16_t symbol_id, uint32_t frame_count) {
    if (symbol_id != 0 && frame_count > 0) {
        symbol_frame_counts_[symbol_id] = frame_count;
    }
}

void Avm2VM::set_frame_label(const std::shared_ptr<Avm2Object> &obj,
                             const std::string &label, uint32_t frame_1based) {
    if (obj && !label.empty() && frame_1based > 0) obj->frame_labels[label] = frame_1based;
}

void Avm2VM::run_frame_script(const std::shared_ptr<Avm2Object> &mc) {
    if (!mc) return;
    static int s_frame_script_depth = 0;
    if (s_frame_script_depth >= 8) {
        record_compat("AVM2.frame_script_recursion_limit");
        return;
    }
    auto it = mc->frame_scripts.find(mc->current_frame);
    if (it != mc->frame_scripts.end() && it->second) {
        if (s_frame_script_depth == 0) reset_steps();
        struct DepthGuard {
            int &d;
            explicit DepthGuard(int &x) : d(x) { ++d; }
            ~DepthGuard() { --d; }
        } guard(s_frame_script_depth);
        call_function(it->second, Avm2Value::make_object(mc), {});
        if (has_exception_) {
            record_compat("AVM2.frame_script_exception");
            clear_exception();
        }
    }
}

void Avm2VM::collect_display_node(const std::shared_ptr<Avm2Object> &obj,
                                  double px, double py, double psx, double psy,
                                  double prot, double palpha,
                                  std::unordered_set<const Avm2Object *> &visited,
                                  std::vector<DisplayNode> &out) const {
    if (!obj || !visited.insert(obj.get()).second || !obj->visible || obj->alpha <= 0.001) return;
    const double parent_angle = prot * (3.14159265358979323846 / 180.0);
    const double ox = obj->x * psx;
    const double oy = obj->y * psy;
    double gx = px + ox * std::cos(parent_angle) - oy * std::sin(parent_angle);
    double gy = py + ox * std::sin(parent_angle) + oy * std::cos(parent_angle);
    double gsx = psx * obj->scale_x;
    double gsy = psy * obj->scale_y;
    double grot = prot + obj->rotation;
    double ga = palpha * obj->alpha;

    // Copy graphics commands from sprite or its internal __graphics object
    const std::vector<Avm2Object::GfxCommand> *gfx_src = nullptr;
    if (!obj->gfx_commands.empty()) {
        gfx_src = &obj->gfx_commands;
    } else {
        auto git = obj->props.find("__graphics");
        if (git != obj->props.end() && git->second.obj && !git->second.obj->gfx_commands.empty()) {
            gfx_src = &git->second.obj->gfx_commands;
        }
    }
    // Copy BitmapData attached to a flash.display.Bitmap
    std::shared_ptr<Avm2Object> bd_src;
    auto bdit = obj->props.find("bitmapData");
    if (bdit != obj->props.end() && bdit->second.obj &&
        bdit->second.obj->is_bitmap_data &&
        bdit->second.obj->bd_width > 0 && bdit->second.obj->bd_height > 0 &&
        !bdit->second.obj->bd_pixels.empty()) {
        bd_src = bdit->second.obj;
    }
    if (obj->symbol_id != 0 || !obj->text.empty() || gfx_src || bd_src) {
        DisplayNode node;
        node.symbol_id = obj->symbol_id;
        node.x = gx;
        node.y = gy;
        node.scale_x = gsx;
        node.scale_y = gsy;
        node.rotation = grot;
        node.alpha = ga;
        node.width = obj->width;
        node.height = obj->height;
        node.current_frame = obj->current_frame;
        node.text = obj->text;
        node.name = obj->name;
        node.bitmap_data = std::move(bd_src);
        if (!node.text.empty()) {
            auto tcit = obj->props.find("textColor");
            if (tcit != obj->props.end() && !tcit->second.is_null_or_undefined()) {
                node.text_color = ((tcit->second.to_uint() & 0x00FFFFFFu) << 8) | 0xFFu;
            }
            auto fmtit = obj->props.find("defaultTextFormat");
            if (fmtit != obj->props.end() && fmtit->second.obj) {
                const auto &fp = fmtit->second.obj->props;
                auto it_font = fp.find("font");
                if (it_font != fp.end() && !it_font->second.is_null_or_undefined()) {
                    const std::string f = it_font->second.to_string();
                    if (!f.empty()) node.font_face = f;
                }
                auto it_size = fp.find("size");
                if (it_size != fp.end() && !it_size->second.is_null_or_undefined()) {
                    const double sz = it_size->second.to_number();
                    if (sz >= 1.0 && sz <= 256.0) node.font_size = static_cast<float>(sz);
                }
                auto it_col = fp.find("color");
                if (it_col != fp.end() && !it_col->second.is_null_or_undefined()) {
                    node.text_color = ((it_col->second.to_uint() & 0x00FFFFFFu) << 8) | 0xFFu;
                }
                auto it_align = fp.find("align");
                if (it_align != fp.end() && !it_align->second.is_null_or_undefined()) {
                    const std::string al = it_align->second.to_string();
                    if (al == "right") node.text_align = 1;
                    else if (al == "center") node.text_align = 2;
                    else if (al == "justify") node.text_align = 3;
                    else node.text_align = 0;
                }
                auto it_b = fp.find("bold");
                if (it_b != fp.end() && it_b->second.to_bool()) node.text_bold = 1;
                auto it_i = fp.find("italic");
                if (it_i != fp.end() && it_i->second.to_bool()) node.text_italic = 1;
                auto it_u = fp.find("underline");
                if (it_u != fp.end() && it_u->second.to_bool()) node.text_underline = 1;
            }
        }
        if (gfx_src) node.gfx = *gfx_src;
        out.push_back(std::move(node));
    }
    for (const auto &ch : obj->children) {
        if (ch && ch->timeline_first_frame != 0 &&
            (obj->current_frame < ch->timeline_first_frame ||
             obj->current_frame > ch->timeline_last_frame)) {
            continue;
        }
        collect_display_node(ch, gx, gy, gsx, gsy, grot, ga, visited, out);
    }
}

void Avm2VM::collect_display_list(std::vector<DisplayNode> &out) const {
    out.clear();
    static thread_local std::unordered_set<const Avm2Object *> visited;
    visited.clear();
    if (stage_) {
        collect_display_node(stage_, 0.0, 0.0, 1.0, 1.0, 0.0, 1.0, visited, out);
    } else if (root_) {
        collect_display_node(root_, 0.0, 0.0, 1.0, 1.0, 0.0, 1.0, visited, out);
    }
}

std::shared_ptr<Avm2Object> Avm2VM::instantiate_document_class(
    std::string &error, bool dispatch_added_events) {
    std::string doc_name;
    for (const auto &sc : symbol_classes_) {
        if (sc.character_id == 0) {
            doc_name = sc.name;
            break;
        }
    }
    auto cls = doc_name.empty() ? find_class("flash.display.MovieClip") : find_class(doc_name);
    if (!cls) {
        error = "Document class not registered: " + doc_name;
        record_compat("AVM2.missing_doc_class:" + doc_name);
        return nullptr;
    }
    if (doc_name.empty()) record_compat("AVM2.no_document_class:using_MovieClip_root");
    reset_steps();
    // Attach the root DisplayObject to stage BEFORE running the document class
    // constructor (iinit), so `stage`, `root`, `parent`, and `loaderInfo` are
    // valid during constructor execution just like in Flash Player.
    auto obj = create_object(cls);
    if (!obj) return nullptr;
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
    root_ = obj;
    root_->is_display_object = true;
    if (stage_) {
        stage_->children.push_back(root_);
        root_->parent = stage_;
        auto li_it = stage_->props.find("loaderInfo");
        if (li_it != stage_->props.end() && li_it->second.obj) {
            li_it->second.obj->props["content"] = Avm2Value::make_object(root_);
        }
    }
    if (on_symbol_created && populating_symbols_.insert(root_->symbol_id).second) {
        on_symbol_created(root_, root_->symbol_id);
        populating_symbols_.erase(root_->symbol_id);
    }
    if (on_document_root_created) on_document_root_created(root_);
    Avm2Value obj_val = Avm2Value::make_object(obj);
    if (cls->native_ctor) {
        Avm2Value r = cls->native_ctor(*this, obj_val, {});
        if (r.type == Avm2ValueType::Object && r.obj && r.obj != root_) {
            if (stage_) {
                auto &ch = stage_->children;
                ch.erase(std::remove(ch.begin(), ch.end(), root_), ch.end());
                r.obj->is_display_object = true;
                r.obj->parent = stage_;
                ch.push_back(r.obj);
            }
            root_ = r.obj;
        }
    } else if (cls->iinit) {
        call_function(cls->iinit, obj_val, {});
    }
    if (stage_ && dispatch_added_events) {
        dispatch_event(root_, "added");
        dispatch_event(root_, "addedToStage");
        auto li_it = stage_->props.find("loaderInfo");
        if (li_it != stage_->props.end() && li_it->second.obj) {
            auto li = li_it->second.obj;
            dispatch_event(li, "init");
            dispatch_event(li, "complete");
        }
    }
    return root_;
}

bool Avm2VM::dispatch_event(const std::shared_ptr<Avm2Object> &target, const std::string &type,
                            const std::shared_ptr<Avm2Object> &event) {
    if (!target) return false;
    auto ev = event ? event : create_event(type);
    ev->props["type"] = Avm2Value::make_string(type);
    ev->props["target"] = Avm2Value::make_object(target);
    ev->props["currentTarget"] = Avm2Value::make_null();
    ev->props["__propagationStopped"] = Avm2Value::make_bool(false);
    ev->props["__immediatePropagationStopped"] = Avm2Value::make_bool(false);
    const bool bubbles = get_property(Avm2Value::make_object(ev), "bubbles").to_bool();
    auto cur = target;
    while (cur) {
        ev->props["currentTarget"] = Avm2Value::make_object(cur);
        auto it = cur->listeners.find(type);
        if (it != cur->listeners.end()) {
            auto copy = it->second;
            for (const auto &listener : copy) {
                if (listener.type == Avm2ValueType::Function && listener.fn) {
                    reset_steps();
                    call_function(listener.fn, Avm2Value::make_object(cur), {Avm2Value::make_object(ev)});
                    if (has_exception_) {
                        record_compat("AVM2.event_exception:" + type);
                        clear_exception();
                    }
                }
                if (get_property(Avm2Value::make_object(ev), "__immediatePropagationStopped").to_bool()) break;
            }
        }
        if (!bubbles || get_property(Avm2Value::make_object(ev), "__propagationStopped").to_bool()) break;
        cur = cur->parent.lock();
    }
    return !get_property(Avm2Value::make_object(ev), "defaultPrevented").to_bool();
}

void Avm2VM::queue_event(const std::shared_ptr<Avm2Object> &target, const std::string &type,
                         const std::shared_ptr<Avm2Object> &event) {
    if (!target || type.empty()) return;
    PendingEvent pending;
    pending.target = target;
    pending.type = type;
    pending.event = event ? event : create_event(type);
    pending_events_.push_back(std::move(pending));
}

void Avm2VM::dispatch_pending_events() {
    if (pending_events_.empty()) return;
    std::vector<PendingEvent> pending;
    pending.swap(pending_events_);
    for (const auto &event : pending) {
        dispatch_event(event.target, event.type, event.event);
    }
}

void Avm2VM::dispatch_enter_frame(double now_ms) {
    if (now_ms < 0.0) {
        now_ms = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    if (last_enter_frame_ms_ >= 0.0 && now_ms >= last_enter_frame_ms_ &&
        now_ms - last_enter_frame_ms_ + 1e-6 < frame_interval_ms_) return;
    last_enter_frame_ms_ = now_ms;
    // Reuse scratch buffers and iterate without std::function closure allocations
    // so 3DS ARM11 keeps stable 30-60 fps frame times.
    static thread_local std::vector<std::shared_ptr<Avm2Object>> nodes;
    static thread_local std::vector<std::shared_ptr<Avm2Object>> dfs;
    static thread_local std::unordered_set<const Avm2Object *> visited;
    nodes.clear();
    dfs.clear();
    visited.clear();
    if (stage_) dfs.push_back(stage_);
    else if (root_) dfs.push_back(root_);
    while (!dfs.empty()) {
        auto o = std::move(dfs.back());
        dfs.pop_back();
        if (!o || !visited.insert(o.get()).second) continue;
        for (auto it = o->children.rbegin(); it != o->children.rend(); ++it) {
            if (*it) dfs.push_back(*it);
        }
        nodes.push_back(std::move(o));
    }
    static const std::string kEnterFrame("enterFrame");
    for (const auto &o : nodes) {
        if (o->playing && o->total_frames > 1) {
            o->current_frame = (o->current_frame % o->total_frames) + 1;
            sync_root_timeline(o);
            run_frame_script(o);
        }
        if (!o->listeners.empty() && o->listeners.find(kEnterFrame) != o->listeners.end()) {
            dispatch_event(o, kEnterFrame);
        }
    }
    // Periodic safe-point GC between frames (adapted from flashporter/as3/as3gc.c).
    if (++frames_since_gc_ >= 240 || tracked_objects_.size() > 6144) {
        frames_since_gc_ = 0;
        collect_cycles();
    }
}

void Avm2VM::register_timer(const std::shared_ptr<Avm2Object> &t) {
    if (!t) return;
    for (const auto &w : active_timers_) {
        if (w.lock() == t) return;
    }
    active_timers_.push_back(t);
}

uint32_t Avm2VM::schedule_callback(const std::shared_ptr<Avm2Function> &fn,
                                   double delay_ms, bool repeat,
                                   const std::vector<Avm2Value> &args) {
    if (!fn) return 0;
    ScheduledCallback cb;
    cb.id = next_schedule_id_++;
    cb.fn = fn;
    cb.args = args;
    cb.delay_ms = std::max(0.0, delay_ms);
    cb.last_tick_ms = 0.0;
    cb.repeat = repeat;
    cb.cancelled = false;
    scheduled_callbacks_.push_back(std::move(cb));
    return scheduled_callbacks_.back().id;
}

void Avm2VM::clear_scheduled(uint32_t id) {
    for (auto &cb : scheduled_callbacks_) {
        if (cb.id == id) {
            cb.cancelled = true;
            return;
        }
    }
}

void Avm2VM::tick_timers(double now_ms) {
    for (auto it = active_timers_.begin(); it != active_timers_.end();) {
        auto t = it->lock();
        if (!t) {
            it = active_timers_.erase(it);
            continue;
        }
        if (t->timer_running && t->timer_delay_ms >= 0.0) {
            if (t->timer_last_tick_ms <= 0.0) t->timer_last_tick_ms = now_ms;
            if (now_ms - t->timer_last_tick_ms >= t->timer_delay_ms) {
                t->timer_last_tick_ms = now_ms;
                t->timer_count++;
                dispatch_event(t, "timer");
                if (t->timer_repeat > 0 && t->timer_count >= t->timer_repeat) {
                    t->timer_running = false;
                    dispatch_event(t, "timerComplete");
                }
            }
        }
        ++it;
    }
    // Tick setTimeout / setInterval callbacks
    std::vector<ScheduledCallback> due;
    for (auto it = scheduled_callbacks_.begin(); it != scheduled_callbacks_.end();) {
        if (it->cancelled) {
            it = scheduled_callbacks_.erase(it);
            continue;
        }
        if (it->last_tick_ms <= 0.0) it->last_tick_ms = now_ms;
        if (now_ms - it->last_tick_ms >= it->delay_ms) {
            it->last_tick_ms = now_ms;
            due.push_back(*it);
            if (!it->repeat) {
                it = scheduled_callbacks_.erase(it);
                continue;
            }
        }
        ++it;
    }
    for (const auto &cb : due) {
        if (cb.fn) {
            reset_steps();
            call_function(cb.fn, Avm2Value::make_object(global_), cb.args);
            if (has_exception_) clear_exception();
        }
    }
}

size_t Avm2VM::collect_cycles() {
    std::vector<Avm2Object *> worklist;
    auto mark_obj = [&](const std::shared_ptr<Avm2Object> &o) {
        if (o && !o->gc_marked) {
            o->gc_marked = true;
            worklist.push_back(o.get());
        }
    };
    auto mark_val = [&](const Avm2Value &v) {
        if (v.type == Avm2ValueType::Object && v.obj) mark_obj(v.obj);
        else if (v.type == Avm2ValueType::Class && v.cls && v.cls->static_object) mark_obj(v.cls->static_object);
        else if (v.type == Avm2ValueType::Function && v.fn) {
            for (const auto &sc : v.fn->captured_scope) mark_obj(sc);
            if (v.fn->is_bound) {
                if (v.fn->bound_this.type == Avm2ValueType::Object && v.fn->bound_this.obj) {
                    mark_obj(v.fn->bound_this.obj);
                }
            }
        }
    };

    // Reset marks
    for (auto &w : tracked_objects_) {
        if (auto o = w.lock()) o->gc_marked = false;
    }
    // Roots
    mark_obj(global_);
    mark_obj(stage_);
    mark_obj(root_);
    for (const auto &kv : classes_) {
        if (kv.second && kv.second->static_object) mark_obj(kv.second->static_object);
    }
    for (const auto &w : active_timers_) mark_obj(w.lock());
    for (const auto &cb : scheduled_callbacks_) {
        if (!cb.cancelled) {
            if (cb.fn) {
                for (const auto &sc : cb.fn->captured_scope) mark_obj(sc);
            }
            for (const auto &a : cb.args) mark_val(a);
        }
    }
    for (const auto &event : pending_events_) {
        mark_obj(event.target);
        mark_obj(event.event);
    }

    // BFS mark
    while (!worklist.empty()) {
        Avm2Object *cur = worklist.back();
        worklist.pop_back();
        for (const auto &kv : cur->props) mark_val(kv.second);
        for (const auto &s : cur->slots) mark_val(s);
        for (const auto &item : cur->array_items) mark_val(item);
        for (const auto &ch : cur->children) mark_obj(ch);
        for (const auto &lv : cur->listeners) {
            for (const auto &fnv : lv.second) mark_val(fnv);
        }
    }

    // Sweep unreachable objects by clearing outgoing refs (breaks cycles)
    size_t freed = 0;
    std::vector<std::weak_ptr<Avm2Object>> alive;
    alive.reserve(tracked_objects_.size());
    for (auto &w : tracked_objects_) {
        auto o = w.lock();
        if (!o) continue;
        if (!o->gc_marked) {
            o->props.clear();
            o->slots.clear();
            o->array_items.clear();
            o->children.clear();
            o->listeners.clear();
            o->frame_scripts.clear();
            o->parent.reset();
            ++freed;
        } else {
            o->gc_marked = false;
            alive.push_back(w);
        }
    }
    tracked_objects_.swap(alive);
    return freed;
}

std::map<std::string, size_t> Avm2VM::memory_census() const {
    std::map<std::string, size_t> counts;
    for (const auto &w : tracked_objects_) {
        if (auto o = w.lock()) {
            const std::string key = (o->cls && !o->cls->full_name.empty())
                                        ? o->cls->full_name
                                        : (o->cls ? o->cls->name : std::string("<anonymous>"));
            counts[key]++;
        }
    }
    return counts;
}

std::shared_ptr<Avm2Object> Avm2VM::hit_test(double x, double y) const {
    std::unordered_set<const Avm2Object *> visited;
    std::function<std::shared_ptr<Avm2Object>(const std::shared_ptr<Avm2Object> &, double, double, double, double, double)> probe =
        [&](const std::shared_ptr<Avm2Object> &obj, double px, double py, double psx, double psy, double prot) -> std::shared_ptr<Avm2Object> {
        if (!obj || !visited.insert(obj.get()).second || !obj->visible || obj->alpha <= 0.001) return nullptr;
        const double parent_angle = prot * (3.14159265358979323846 / 180.0);
        const double ox = obj->x * psx;
        const double oy = obj->y * psy;
        double gx = px + ox * std::cos(parent_angle) - oy * std::sin(parent_angle);
        double gy = py + ox * std::sin(parent_angle) + oy * std::cos(parent_angle);
        double gsx = psx * obj->scale_x;
        double gsy = psy * obj->scale_y;
        double grot = prot + obj->rotation;
        // Check children topmost-first
        for (int i = static_cast<int>(obj->children.size()) - 1; i >= 0; --i) {
            const auto &ch = obj->children[static_cast<size_t>(i)];
            if (ch && ch->timeline_first_frame != 0 &&
                (obj->current_frame < ch->timeline_first_frame ||
                 obj->current_frame > ch->timeline_last_frame)) {
                continue;
            }
            if (auto hit = probe(ch, gx, gy, gsx, gsy, grot)) {
                return hit;
            }
        }
        const double angle = -grot * (3.14159265358979323846 / 180.0);
        const double dx = x - gx;
        const double dy = y - gy;
        const double lx = std::abs(gsx) > 1e-12 ? (dx * std::cos(angle) - dy * std::sin(angle)) / gsx : -1.0;
        const double ly = std::abs(gsy) > 1e-12 ? (dx * std::sin(angle) + dy * std::cos(angle)) / gsy : -1.0;
        double left = 0.0, top = 0.0, right = obj->width, bottom = obj->height;
        const std::vector<Avm2Object::GfxCommand> *gfx = &obj->gfx_commands;
        auto git = obj->props.find("__graphics");
        if (gfx->empty() && git != obj->props.end() && git->second.obj) gfx = &git->second.obj->gfx_commands;
        if (right <= 0.0 || bottom <= 0.0) {
            bool have_bounds = false;
            for (const auto &g : *gfx) {
                const double x0 = std::min(g.x, g.w), x1 = std::max(g.x, g.w);
                const double y0 = std::min(g.y, g.h), y1 = std::max(g.y, g.h);
                if (!have_bounds) { left = x0; top = y0; right = x1; bottom = y1; have_bounds = true; }
                else { left = std::min(left, x0); top = std::min(top, y0);
                       right = std::max(right, x1); bottom = std::max(bottom, y1); }
            }
        }
        if ((right > left || bottom > top) && lx >= left && lx <= right && ly >= top && ly <= bottom) {
            return obj;
        }
        return nullptr;
    };
    if (stage_) {
        if (auto hit = probe(stage_, 0.0, 0.0, 1.0, 1.0, 0.0)) return hit;
    }
    return stage_ ? stage_ : root_;
}

void Avm2VM::dispatch_mouse_event(const std::string &type, double x, double y) {
    auto target = hit_test(x, y);
    if (!target) return;
    if (type == "mouseMove") {
        auto previous = pointer_hover_target_.lock();
        if (previous != target) {
            if (previous) dispatch_event(previous, "mouseOut", create_event("mouseOut", true));
            dispatch_event(target, "mouseOver", create_event("mouseOver", true));
            pointer_hover_target_ = target;
        }
    } else if (type == "mouseDown") {
        pointer_press_target_ = target;
    } else if (type == "click") {
        auto pressed = pointer_press_target_.lock();
        pointer_press_target_.reset();
        if (pressed && pressed != target) return;
    }
    auto ev = create_event(type, true);
    ev->props["stageX"] = Avm2Value::make_number(x);
    ev->props["stageY"] = Avm2Value::make_number(y);
    double local_x = x;
    double local_y = y;
    std::vector<std::shared_ptr<Avm2Object>> chain;
    for (auto cur = target; cur; cur = cur->parent.lock()) chain.push_back(cur);
    double gx = 0.0, gy = 0.0, sx = 1.0, sy = 1.0, rotation = 0.0;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const auto &node = *it;
        const double a = rotation * (3.14159265358979323846 / 180.0);
        const double ox = node->x * sx;
        const double oy = node->y * sy;
        gx += ox * std::cos(a) - oy * std::sin(a);
        gy += ox * std::sin(a) + oy * std::cos(a);
        sx *= node->scale_x;
        sy *= node->scale_y;
        rotation += node->rotation;
    }
    const double a = -rotation * (3.14159265358979323846 / 180.0);
    const double dx = x - gx;
    const double dy = y - gy;
    local_x = std::abs(sx) > 1e-12 ? (dx * std::cos(a) - dy * std::sin(a)) / sx : 0.0;
    local_y = std::abs(sy) > 1e-12 ? (dx * std::sin(a) + dy * std::cos(a)) / sy : 0.0;
    ev->props["localX"] = Avm2Value::make_number(local_x);
    ev->props["localY"] = Avm2Value::make_number(local_y);
    ev->props["target"] = Avm2Value::make_object(target);

    dispatch_event(target, type, ev);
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
        if (!execution_context_.empty())
            record_compat("AVM2.null_context:" + execution_context_.back() + ".get." + name);
        return Avm2Value::make_undefined();
    }
    if (obj_val.type == Avm2ValueType::String) {
        if (name == "length") {
            return Avm2Value::make_int(static_cast<int32_t>(f3d_as3::as3_utf16_len(obj_val.str)));
        }
        auto scls = cls_string_ ? cls_string_ : find_class("String");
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
    if (obj_val.is_numeric()) {
        auto ncls = cls_number_ ? cls_number_ : find_class("Number");
        if (ncls) {
            if (const auto *tb = ncls->find_instance_trait(name)) {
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
    if (obj_val.type == Avm2ValueType::Bool) {
        auto bcls = cls_boolean_ ? cls_boolean_ : find_class("Boolean");
        if (bcls) {
            if (const auto *tb = bcls->find_instance_trait(name)) {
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
    if (obj_val.type == Avm2ValueType::Function && obj_val.fn) {
        auto fcls = cls_function_ ? cls_function_ : find_class("Function");
        if (fcls) {
            if (const auto *tb = fcls->find_instance_trait(name)) {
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
            if (tb->has_getter && tb->getter_abc) {
                return execute_method(*tb->getter_abc, tb->getter_method, obj_val, {}, cls->captured_scope, cls);
            }
            if (tb->native_get) {
                return tb->native_get(*this, obj_val, {});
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
        if (obj->is_byte_array && name == "endian") {
            return Avm2Value::make_string(obj->big_endian ? "bigEndian" : "littleEndian");
        }
        if (obj->cls) {
            if (const auto *tb = obj->cls->find_instance_trait(name)) {
                if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                    if (tb->slot_id < obj->slots.size()) return obj->slots[tb->slot_id];
                    return tb->default_val;
                }
                if (tb->has_getter || tb->kind == TRAIT_Getter || tb->native_get) {
                    if (tb->native_get) return tb->native_get(*this, obj_val, {});
                    if (tb->has_getter && tb->getter_abc) {
                        return execute_method(*tb->getter_abc, tb->getter_method, obj_val, {},
                                              obj->cls->captured_scope, obj->cls);
                    }
                    if (tb->kind == TRAIT_Getter && tb->abc) {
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
            // Fallback: check static traits when `obj` is a class's static_object
            if (obj->cls->static_object == obj) {
                if (const auto *tb = obj->cls->find_static_trait(name)) {
                    if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                        if (tb->slot_id < obj->slots.size()) return obj->slots[tb->slot_id];
                        return tb->default_val;
                    }
                    if (tb->has_getter && tb->getter_abc) {
                        return execute_method(*tb->getter_abc, tb->getter_method, Avm2Value::make_class(obj->cls), {},
                                              obj->cls->captured_scope, obj->cls);
                    }
                    if (tb->kind == TRAIT_Getter && tb->abc) {
                        return execute_method(*tb->abc, tb->method_index, Avm2Value::make_class(obj->cls), {},
                                              obj->cls->captured_scope, obj->cls);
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
                        fn->bound_this = Avm2Value::make_class(obj->cls);
                        return Avm2Value::make_function(fn);
                    }
                }
            }
        }
        auto it = obj->props.find(name);
        if (it != obj->props.end()) return it->second;
        if (obj->is_display_object) {
            for (const auto &child : obj->children) {
                if (child && child->name == name) return Avm2Value::make_object(child);
            }
        }
        const auto proxy_class = find_class("flash.utils.Proxy");
        for (auto cls = obj->cls; cls && proxy_class; cls = cls->super_class) {
            if (cls == proxy_class) {
                return call_property(obj_val, "getProperty", {Avm2Value::make_string(name)});
            }
        }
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
            if (tb->native_set) {
                tb->native_set(*this, obj_val, {val});
                return;
            }
            if (tb->has_setter && tb->setter_abc) {
                execute_method(*tb->setter_abc, tb->setter_method, obj_val, {val},
                               cls->captured_scope, cls);
                return;
            }
            if (tb->kind == TRAIT_Setter && tb->abc) {
                execute_method(*tb->abc, tb->method_index, obj_val, {val},
                               cls->captured_scope, cls);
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
                const size_t n = static_cast<size_t>(val.to_uint());
                if (n <= f3d_as3::kMaxArrayLength) {
                    obj->array_items.resize(n, Avm2Value::make_undefined());
                } else {
                    record_compat("AVM2.Array.length_overflow");
                }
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
            const size_t pos = static_cast<size_t>(val.to_uint());
            obj->byte_pos = std::min(pos, f3d_as3::kMaxByteArrayLength);
            return;
        }
        if (obj->is_byte_array && name == "length") {
            const size_t new_len = static_cast<size_t>(val.to_uint());
            if (new_len <= f3d_as3::kMaxByteArrayLength) {
                obj->bytes.resize(new_len, 0);
                if (obj->byte_pos > new_len) {
                    obj->byte_pos = new_len;
                }
            } else {
                record_compat("AVM2.ByteArray.length_overflow");
            }
            return;
        }
        if (obj->is_byte_array && name == "endian") {
            obj->big_endian = (val.to_string() != "littleEndian");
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
                if (tb->has_setter && tb->setter_abc) {
                    execute_method(*tb->setter_abc, tb->setter_method, obj_val, {val},
                                   obj->cls->captured_scope, obj->cls);
                    return;
                }
                if (tb->kind == TRAIT_Setter && tb->abc) {
                    execute_method(*tb->abc, tb->method_index, obj_val, {val},
                                   obj->cls->captured_scope, obj->cls);
                    return;
                }
            }
            // Match get_property: write static traits when `obj` is a class's static_object
            if (obj->cls->static_object == obj) {
                if (const auto *tb = obj->cls->find_static_trait(name)) {
                    if (tb->kind == TRAIT_Slot || tb->kind == TRAIT_Const) {
                        if (tb->slot_id >= obj->slots.size()) {
                            obj->slots.resize(tb->slot_id + 1, Avm2Value::make_undefined());
                        }
                        obj->slots[tb->slot_id] = val;
                        return;
                    }
                    if (tb->native_set) {
                        tb->native_set(*this, Avm2Value::make_class(obj->cls), {val});
                        return;
                    }
                    if (tb->has_setter && tb->setter_abc) {
                        execute_method(*tb->setter_abc, tb->setter_method, Avm2Value::make_class(obj->cls), {val},
                                       obj->cls->captured_scope, obj->cls);
                        return;
                    }
                    if (tb->kind == TRAIT_Setter && tb->abc) {
                        execute_method(*tb->abc, tb->method_index, Avm2Value::make_class(obj->cls), {val},
                                       obj->cls->captured_scope, obj->cls);
                        return;
                    }
                }
            }
            const auto proxy_class = find_class("flash.utils.Proxy");
            for (auto cls = obj->cls; cls && proxy_class; cls = cls->super_class) {
                if (cls == proxy_class) {
                    call_property(obj_val, "setProperty", {
                        Avm2Value::make_string(name), val
                    });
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
        // Offline XML/service responses are often empty. Flash's XML children()
        // returns an empty XMLList, whose length() is zero; keep this common
        // defensive chain usable when the remote response object is absent.
        if (name == "children") {
            auto list = create_object(find_class("XMLList"));
            if (list) list->is_array = true;
            record_compat("AVM2.offline_service:empty_children_list");
            return Avm2Value::make_object(list);
        }
        if (name == "length") {
            record_compat("AVM2.offline_service:empty_service_list_length");
            return Avm2Value::make_int(0);
        }
        record_compat("AVM2.call_on_null:" + name);
        if (!execution_context_.empty())
            record_compat("AVM2.null_context:" + execution_context_.back() + ".call." + name);
        return Avm2Value::make_undefined();
    }
    // Zero-allocation fast path for trait methods (avoids creating a temporary Avm2Function
    // on every method call — big win on 3DS ARM11 allocator overhead).
    if (obj_val.type == Avm2ValueType::Object && obj_val.obj && obj_val.obj->cls) {
        const auto &cls = obj_val.obj->cls;
        if (const auto *tb = cls->find_instance_trait(name)) {
            if (tb->kind == TRAIT_Method) {
                stats_.calls_executed++;
                if (call_depth_ >= kMaxCallDepth) {
                    record_compat("AVM2.stack_overflow");
                    return Avm2Value::make_undefined();
                }
                call_depth_++;
                Avm2Value res;
                if (tb->native_method) {
                    res = tb->native_method(*this, obj_val, args);
                } else if (tb->abc) {
                    res = execute_method(*tb->abc, tb->method_index, obj_val, args,
                                         cls->captured_scope, cls);
                }
                call_depth_--;
                return res;
            }
        }
        if (cls->static_object == obj_val.obj) {
            if (const auto *tb = cls->find_static_trait(name)) {
                if (tb->kind == TRAIT_Method) {
                    stats_.calls_executed++;
                    if (call_depth_ >= kMaxCallDepth) {
                        record_compat("AVM2.stack_overflow");
                        return Avm2Value::make_undefined();
                    }
                    call_depth_++;
                    Avm2Value res;
                    Avm2Value cls_val = Avm2Value::make_class(cls);
                    if (tb->native_method) {
                        res = tb->native_method(*this, cls_val, args);
                    } else if (tb->abc) {
                        res = execute_method(*tb->abc, tb->method_index, cls_val, args,
                                             cls->captured_scope, cls);
                    }
                    call_depth_--;
                    return res;
                }
            }
        }
    } else if (obj_val.type == Avm2ValueType::Class && obj_val.cls) {
        const auto &cls = obj_val.cls;
        if (const auto *tb = cls->find_static_trait(name)) {
            if (tb->kind == TRAIT_Method) {
                stats_.calls_executed++;
                if (call_depth_ >= kMaxCallDepth) {
                    record_compat("AVM2.stack_overflow");
                    return Avm2Value::make_undefined();
                }
                call_depth_++;
                Avm2Value res;
                if (tb->native_method) {
                    res = tb->native_method(*this, obj_val, args);
                } else if (tb->abc) {
                    res = execute_method(*tb->abc, tb->method_index, obj_val, args,
                                         cls->captured_scope, cls);
                }
                call_depth_--;
                return res;
            }
        }
    } else {
        const std::shared_ptr<Avm2Class> *pcls = nullptr;
        if (obj_val.type == Avm2ValueType::String) pcls = &cls_string_;
        else if (obj_val.is_numeric()) pcls = &cls_number_;
        else if (obj_val.type == Avm2ValueType::Bool) pcls = &cls_boolean_;
        else if (obj_val.type == Avm2ValueType::Function && obj_val.fn) pcls = &cls_function_;
        if (pcls && *pcls) {
            if (const auto *tb = (*pcls)->find_instance_trait(name)) {
                if (tb->native_method) {
                    stats_.calls_executed++;
                    if (call_depth_ >= kMaxCallDepth) {
                        record_compat("AVM2.stack_overflow");
                        return Avm2Value::make_undefined();
                    }
                    call_depth_++;
                    Avm2Value res = tb->native_method(*this, obj_val, args);
                    call_depth_--;
                    return res;
                }
            }
        }
    }
    Avm2Value prop = get_property(obj_val, name);
    if (prop.type == Avm2ValueType::Function && prop.fn) {
        return call_function(prop.fn, obj_val, args);
    }
    if (prop.type == Avm2ValueType::Class && prop.cls) {
        return construct_class(prop.cls, args);
    }
    if (name == "toString") {
        return Avm2Value::make_string(obj_val.to_string());
    }
    if (name == "valueOf") {
        return obj_val;
    }
    // Check Box2D.Common.Math.b2Math static helpers (b2Max/b2Min)
    if (name == "b2Max" || name == "b2Min") {
        ensure_script_for_name("b2Math");
        if (auto bm = find_class("Box2D.Common.Math.b2Math")) {
            if (bm->find_static_trait(name)) {
                return call_property(Avm2Value::make_class(bm), name, args);
            }
        }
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
    if (obj->is_display_object && obj->symbol_id != 0 && on_symbol_created &&
        populating_symbols_.insert(obj->symbol_id).second) {
        on_symbol_created(obj, obj->symbol_id);
        populating_symbols_.erase(obj->symbol_id);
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
        if (sc->is_display_object) {
            for (const auto &child : sc->children) {
                if (child && child->name == name) return sc;
            }
        }
        if (sc->cls) {
            if (sc->cls->find_instance_trait(name)) return sc;
            if (sc->cls->find_static_trait(name)) {
                return sc->cls->static_object ? sc->cls->static_object : sc;
            }
        }
    }
    if (global_->props.find(name) != global_->props.end()) return global_;
    return global_;
}

Avm2Value Avm2VM::get_lex(const std::string &name,
                          const std::vector<std::shared_ptr<Avm2Object>> &scope_stack) {
    if (name == "undefined") return Avm2Value::make_undefined();
    if (name == "null") return Avm2Value::make_null();
    if (name == "NaN") return Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN());
    if (name == "Infinity") return Avm2Value::make_number(std::numeric_limits<double>::infinity());
    auto owner = find_property_owner(name, scope_stack);
    Avm2Value val = get_property(Avm2Value::make_object(owner), name);
    if (val.type == Avm2ValueType::Undefined) {
        if (auto cls = find_class(name)) return Avm2Value::make_class(cls);
        ensure_script_for_name(name);
        owner = find_property_owner(name, scope_stack);
        val = get_property(Avm2Value::make_object(owner), name);
        if (val.type == Avm2ValueType::Undefined) {
            if (auto cls = find_class(name)) return Avm2Value::make_class(cls);
            // Some compiled libraries reference uniquely named class statics
            // from nested initializers whose captured scope omits the class.
            // Resolve only an unambiguous static trait, preserving normal
            // lexical lookup and avoiding guesses when names collide.
            std::shared_ptr<Avm2Class> static_owner;
            std::unordered_set<const Avm2Class *> checked_classes;
            bool ambiguous = false;
            for (const auto &entry : classes_) {
                const auto &candidate = entry.second;
                if (!candidate || !checked_classes.insert(candidate.get()).second ||
                    !candidate->find_static_trait(name)) continue;
                if (static_owner && static_owner != candidate) {
                    ambiguous = true;
                    break;
                }
                static_owner = candidate;
            }
            if (static_owner && !ambiguous) {
                if (!static_owner->initialized && static_owner->cinit && !static_owner->is_interface) {
                    static_owner->initialized = true;
                    call_function(static_owner->cinit, Avm2Value::make_class(static_owner), {});
                }
                val = get_property(Avm2Value::make_class(static_owner), name);
                if (val.type != Avm2ValueType::Undefined) return val;
            }
            if (owner != global_ || global_->props.find(name) != global_->props.end()) {
                return val;
            }
            record_compat("AVM2.unresolved_lex:" + name);
        }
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
    std::string context = owner_class ? owner_class->full_name : std::string("<script>");
    const std::string &method_name = abc.get_string(mi.name);
    if (!method_name.empty()) context += "." + method_name;
    execution_context_.push_back(std::move(context));
    struct ExecutionContextGuard {
        std::vector<std::string> &stack;
        ~ExecutionContextGuard() { stack.pop_back(); }
    } execution_context_guard{execution_context_};
    const uint8_t *code = body.code.data();
    size_t code_len = body.code.size();

    // Thread-local vector pool for AVM2 call frames to avoid malloc/free on every call.
    struct PooledVec {
        std::vector<std::vector<Avm2Value>> *pool;
        std::vector<Avm2Value> vec;
        explicit PooledVec(std::vector<std::vector<Avm2Value>> *p) : pool(p) {
            if (!pool->empty()) {
                vec = std::move(pool->back());
                pool->pop_back();
            }
        }
        ~PooledVec() {
            vec.clear();
            if (pool->size() < 64 && vec.capacity() <= 512) {
                pool->push_back(std::move(vec));
            }
        }
    };
    static thread_local std::vector<std::vector<Avm2Value>> s_locals_pool;
    static thread_local std::vector<std::vector<Avm2Value>> s_stack_pool;
    PooledVec locals_guard(&s_locals_pool);
    PooledVec stack_guard(&s_stack_pool);
    std::vector<Avm2Value> &locals = locals_guard.vec;
    locals.resize(std::max<uint32_t>(body.local_count, 1 + static_cast<uint32_t>(args.size()) + 1 + static_cast<uint32_t>(mi.param_types.size())),
                  Avm2Value::make_undefined());
    locals[0] = this_val;
    for (size_t i = 0; i < args.size() && i + 1 < locals.size(); ++i) {
        locals[i + 1] = args[i];
    }
    // Apply optional parameter default values when caller omitted them
    if ((mi.flags & METHOD_HAS_OPTIONAL) && !mi.options.empty()) {
        const size_t total_params = mi.param_types.size();
        const size_t first_opt = total_params >= mi.options.size() ? (total_params - mi.options.size()) : 0;
        for (size_t k = 0; k < mi.options.size(); ++k) {
            const size_t p_idx = first_opt + k;
            if (p_idx >= args.size() && p_idx + 1 < locals.size()) {
                locals[p_idx + 1] = resolve_const_value(abc, mi.options[k].val, mi.options[k].kind);
            }
        }
    }
    // Handle ...rest / arguments arrays
    if (mi.flags & METHOD_NEED_REST) {
        const size_t rest_reg = mi.param_types.size() + 1;
        std::vector<Avm2Value> rest_items;
        for (size_t i = mi.param_types.size(); i < args.size(); ++i) rest_items.push_back(args[i]);
        if (rest_reg < locals.size()) locals[rest_reg] = Avm2Value::make_object(create_array(std::move(rest_items)));
    } else if (mi.flags & METHOD_NEED_ARGUMENTS) {
        const size_t args_reg = mi.param_types.size() + 1;
        if (args_reg < locals.size()) locals[args_reg] = Avm2Value::make_object(create_array(args));
    }

    std::vector<Avm2Value> &stack = stack_guard.vec;
    if (stack.capacity() < body.max_stack + 4) stack.reserve(body.max_stack + 4);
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
    std::string mn_tmp;
    auto resolve_mn_ref = [&](uint32_t idx) -> const std::string & {
        static const std::string kStar("*");
        if (idx >= abc.multinames.size()) return kStar;
        const AbcMultiname &mn = abc.multinames[idx];
        if (mn.kind == MN_MultinameL || mn.kind == MN_MultinameLA ||
            mn.kind == MN_RTQNameL || mn.kind == MN_RTQNameLA) {
            mn_tmp = pop().to_string();
            return mn_tmp;
        }
        return abc.multiname_name_ref(idx);
    };
    auto resolve_mn = [&](uint32_t idx) -> std::string {
        return resolve_mn_ref(idx);
    };
    auto exc_matches = [&](const AbcExceptionInfo &ex, const Avm2Value &val) -> bool {
        if (ex.exc_type == 0) return true; // catch (*)
        const std::string &et = abc.multiname_name_ref(ex.exc_type);
        if (et.empty() || et == "*" || et == "Object") return true;
        auto target_cls = find_class(et);
        if (!target_cls) return true;
        if (val.type == Avm2ValueType::Object && val.obj && val.obj->cls) {
            return val.obj->cls->is_subclass_of(target_cls.get());
        }
        if (et == "String" && val.type == Avm2ValueType::String) return true;
        if ((et == "Number" || et == "int" || et == "uint") && val.is_numeric()) return true;
        if (et == "Boolean" && val.type == Avm2ValueType::Bool) return true;
        return false;
    };
    auto try_catch = [&](size_t fail_ip) -> bool {
        for (const auto &ex : body.exceptions) {
            if (fail_ip >= ex.from && fail_ip < ex.to && exc_matches(ex, exception_val_)) {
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
                const std::string &nm = resolve_mn_ref(idx);
                Avm2Value obj = pop();
                push(get_property(obj, nm));
                break;
            }
            case 0x05: { // setsuper
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                Avm2Value val = pop();
                const std::string &nm = resolve_mn_ref(idx);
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
            case 0x1F: { // hasnext
                const int32_t current_index = pop().to_int();
                const Avm2Value object = pop();
                int32_t next_index = 0;
                if (object.type == Avm2ValueType::Object && object.obj && current_index >= 0) {
                    const size_t property_count = object.obj->is_array
                        ? object.obj->array_items.size() : object.obj->props.size();
                    if (static_cast<size_t>(current_index) < property_count) {
                        next_index = current_index + 1;
                    }
                }
                push(Avm2Value::make_int(next_index));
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
            // Alchemy / DomainMemory opcodes (0x35..0x3E)
            case 0x35: case 0x36: case 0x37: case 0x38: case 0x39: { // li8, li16, li32, lf32, lf64
                const uint32_t addr = pop().to_uint();
                std::shared_ptr<Avm2Object> mem;
                if (auto ad = find_class("flash.system.ApplicationDomain")) {
                    if (ad->static_object) {
                        auto cd = ad->static_object->props.find("currentDomain");
                        if (cd != ad->static_object->props.end() && cd->second.obj) {
                            auto dm = cd->second.obj->props.find("domainMemory");
                            if (dm != cd->second.obj->props.end() && dm->second.obj && dm->second.obj->is_byte_array) {
                                mem = dm->second.obj;
                            }
                        }
                    }
                }
                const size_t need = (op == 0x35) ? 1u : (op == 0x36) ? 2u : (op == 0x39) ? 8u : 4u;
                if (!mem || static_cast<size_t>(addr) + need > mem->bytes.size()) {
                    push(op >= 0x38 ? Avm2Value::make_number(0.0) : Avm2Value::make_int(0));
                    break;
                }
                const uint8_t *p = mem->bytes.data() + addr;
                if (op == 0x35) push(Avm2Value::make_int(static_cast<int8_t>(p[0])));
                else if (op == 0x36) { uint16_t v = 0; std::memcpy(&v, p, 2); push(Avm2Value::make_int(static_cast<int16_t>(v))); }
                else if (op == 0x37) { int32_t v = 0; std::memcpy(&v, p, 4); push(Avm2Value::make_int(v)); }
                else if (op == 0x38) { float v = 0.0f; std::memcpy(&v, p, 4); push(Avm2Value::make_number(static_cast<double>(v))); }
                else { double v = 0.0; std::memcpy(&v, p, 8); push(Avm2Value::make_number(v)); }
                break;
            }
            case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: { // si8, si16, si32, sf32, sf64
                const uint32_t addr = pop().to_uint();
                const Avm2Value val = pop();
                std::shared_ptr<Avm2Object> mem;
                if (auto ad = find_class("flash.system.ApplicationDomain")) {
                    if (ad->static_object) {
                        auto cd = ad->static_object->props.find("currentDomain");
                        if (cd != ad->static_object->props.end() && cd->second.obj) {
                            auto dm = cd->second.obj->props.find("domainMemory");
                            if (dm != cd->second.obj->props.end() && dm->second.obj && dm->second.obj->is_byte_array) {
                                mem = dm->second.obj;
                            }
                        }
                    }
                }
                const size_t need = (op == 0x3A) ? 1u : (op == 0x3B) ? 2u : (op == 0x3E) ? 8u : 4u;
                if (!mem || static_cast<size_t>(addr) + need > mem->bytes.size()) break;
                uint8_t *p = mem->bytes.data() + addr;
                if (op == 0x3A) { const uint8_t v = static_cast<uint8_t>(val.to_int() & 0xFF); p[0] = v; }
                else if (op == 0x3B) { const uint16_t v = static_cast<uint16_t>(val.to_int() & 0xFFFF); std::memcpy(p, &v, 2); }
                else if (op == 0x3C) { const int32_t v = val.to_int(); std::memcpy(p, &v, 4); }
                else if (op == 0x3D) { const float v = static_cast<float>(val.to_number()); std::memcpy(p, &v, 4); }
                else { const double v = val.to_number(); std::memcpy(p, &v, 8); }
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
                    if (auto cls = find_class(nm)) {
                        ctor = Avm2Value::make_class(cls);
                    } else {
                        ensure_script_for_name(nm);
                        if (auto cls2 = find_class(nm)) ctor = Avm2Value::make_class(cls2);
                    }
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
            case 0x57: { // newactivation
                auto act = std::make_shared<Avm2Object>();
                uint32_t max_slot = 0;
                for (const auto &tr : body.traits) {
                    if (tr.slot_id > max_slot) max_slot = tr.slot_id;
                }
                if (max_slot > 0) {
                    act->slots.resize(max_slot + 1, Avm2Value::make_undefined());
                    for (const auto &tr : body.traits) {
                        if ((tr.kind == TRAIT_Slot || tr.kind == TRAIT_Const) && tr.slot_id < act->slots.size()) {
                            act->slots[tr.slot_id] = resolve_const_value(abc, tr.vindex, tr.vkind);
                        }
                    }
                }
                push(Avm2Value::make_object(act));
                break;
            }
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
            case 0x59: { // getdescendants
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                const std::string wanted_name = abc.multiname_name(idx);
                Avm2Value source = pop();
                std::vector<Avm2Value> sources;
                if (source.type == Avm2ValueType::Object && source.obj) {
                    if (source.obj->is_array) sources = source.obj->array_items;
                    else sources.push_back(source);
                }
                std::vector<Avm2Value> matches;
                auto local_name = [](const std::string &tag) {
                    const size_t colon = tag.find_last_of(':');
                    return colon == std::string::npos ? tag : tag.substr(colon + 1);
                };
                for (const Avm2Value &candidate : sources) {
                    if (candidate.type != Avm2ValueType::Object || !candidate.obj ||
                        !candidate.obj->cls ||
                        (candidate.obj->cls->full_name != "XML" && candidate.obj->cls->full_name != "XMLList")) {
                        continue;
                    }
                    const std::string &xml = candidate.obj->text;
                    size_t pos = xml.find('<');
                    bool skipped_root = false;
                    while (pos != std::string::npos && pos < xml.size()) {
                        size_t close = xml.find('>', pos + 1);
                        if (close == std::string::npos) break;
                        if (pos + 1 >= xml.size() || xml[pos + 1] == '/' || xml[pos + 1] == '!' || xml[pos + 1] == '?') {
                            pos = xml.find('<', close + 1);
                            continue;
                        }
                        size_t name_end = pos + 1;
                        while (name_end < close && xml[name_end] != '/' &&
                               !std::isspace(static_cast<unsigned char>(xml[name_end]))) ++name_end;
                        const std::string tag_name = xml.substr(pos + 1, name_end - pos - 1);
                        const bool self_closing = close > pos && xml[close - 1] == '/';
                        if (!skipped_root) {
                            skipped_root = true;
                            pos = xml.find('<', close + 1);
                            continue;
                        }
                        if (!self_closing && (wanted_name.empty() || wanted_name == "*" ||
                            wanted_name == tag_name || wanted_name == local_name(tag_name))) {
                            size_t scan = close + 1;
                            int32_t depth = 1;
                            size_t node_end = std::string::npos;
                            while (scan < xml.size()) {
                                const size_t next = xml.find('<', scan);
                                if (next == std::string::npos) break;
                                const size_t next_close = xml.find('>', next + 1);
                                if (next_close == std::string::npos) break;
                                bool closing_tag = next + 1 < xml.size() && xml[next + 1] == '/';
                                size_t child_name_start = next + (closing_tag ? 2 : 1);
                                size_t child_name_end = child_name_start;
                                while (child_name_end < next_close && xml[child_name_end] != '/' &&
                                       !std::isspace(static_cast<unsigned char>(xml[child_name_end]))) ++child_name_end;
                                if (xml.compare(child_name_start, child_name_end - child_name_start, tag_name) == 0) {
                                    if (closing_tag) --depth;
                                    else if (next_close == next || xml[next_close - 1] != '/') ++depth;
                                    if (depth == 0) { node_end = next_close + 1; break; }
                                }
                                scan = next_close + 1;
                            }
                            if (node_end != std::string::npos) {
                                matches.push_back(construct_class(find_class("XML"), {
                                    Avm2Value::make_string(xml.substr(pos, node_end - pos))
                                }));
                            }
                        }
                        pos = xml.find('<', close + 1);
                    }
                }
                auto list = create_object(find_class("XMLList"));
                list->is_array = true;
                list->array_items = std::move(matches);
                push(Avm2Value::make_object(list));
                break;
            }
            case 0x78: { // checkfilter
                Avm2Value value = pop();
                if (value.type == Avm2ValueType::Object && value.obj && value.obj->cls &&
                    (value.obj->cls->full_name == "XML" || value.obj->cls->full_name == "XMLList")) {
                    push(value);
                } else {
                    record_compat("AVM2.checkfilter:non_xml");
                    push(value);
                }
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
                const std::string &nm = abc.multiname_name_ref(idx);
                push(get_lex(nm, scope));
                break;
            }
            case 0x61: // setproperty
            case 0x68: { // initproperty
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                Avm2Value val = pop();
                const std::string &nm = resolve_mn_ref(idx);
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
                const std::string &nm = resolve_mn_ref(idx);
                Avm2Value obj = pop();
                push(get_property(obj, nm));
                break;
            }
            case 0x6A: { // deleteproperty
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                const std::string &nm = resolve_mn_ref(idx);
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
                std::shared_ptr<Avm2Object> target;
                if (obj.type == Avm2ValueType::Object) target = obj.obj;
                else if (obj.type == Avm2ValueType::Class && obj.cls) target = obj.cls->static_object;
                if (target && sid < target->slots.size()) {
                    push(target->slots[sid]);
                } else {
                    push(Avm2Value::make_undefined());
                }
                break;
            }
            case 0x6D: { // setslot
                uint32_t sid = 0; read_u30(code, code_len, ip, sid);
                Avm2Value val = pop();
                Avm2Value obj = pop();
                std::shared_ptr<Avm2Object> target;
                if (obj.type == Avm2ValueType::Object) target = obj.obj;
                else if (obj.type == Avm2ValueType::Class && obj.cls) target = obj.cls->static_object;
                if (target) {
                    if (sid >= target->slots.size()) target->slots.resize(sid + 1, Avm2Value::make_undefined());
                    target->slots[sid] = std::move(val);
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
            case 0x80: { // coerce
                uint32_t idx = 0; read_u30(code, code_len, ip, idx);
                const std::string tname = abc.multiname_name(idx);
                Avm2Value val = pop();
                if (val.is_null_or_undefined() || tname.empty() || tname == "*") {
                    push(val);
                } else if (tname == "String") {
                    push(Avm2Value::make_string(val.to_string()));
                } else if (tname == "Number") {
                    push(Avm2Value::make_number(val.to_number()));
                } else if (tname == "int") {
                    push(Avm2Value::make_int(val.to_int()));
                } else if (tname == "uint") {
                    push(Avm2Value::make_uint(val.to_uint()));
                } else if (tname == "Boolean") {
                    push(Avm2Value::make_bool(val.to_bool()));
                } else {
                    auto target = resolve_class(tname);
                    if (target && val.type == Avm2ValueType::Object && val.obj && val.obj->cls &&
                        val.obj->cls->is_subclass_of(target.get())) {
                        push(val);
                    } else {
                        record_compat("AVM2.coerce_type:" + tname);
                        push(Avm2Value::make_null());
                    }
                }
                break;
            }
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
            case 0xA4: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_number(f3d_as3::as3_mod(a.to_number(), b.to_number()))); break; }
            case 0xA5: { Avm2Value b = pop(), a = pop(); push(Avm2Value::make_int(static_cast<int32_t>(static_cast<uint32_t>(a.to_int()) << (b.to_uint() & 0x1F)))); break; }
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

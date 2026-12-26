#include "avm2_vm.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace f3d_avm2 {

namespace {

int64_t now_ms() {
    using namespace std::chrono;
    static const auto kStart = steady_clock::now();
    return duration_cast<milliseconds>(steady_clock::now() - kStart).count();
}

void install_event_dispatcher(Avm2VM &vm, std::shared_ptr<Avm2Class> cls) {
    vm.add_native_method(cls, "addEventListener",
        [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) -> Avm2Value {
            if (self.type == Avm2ValueType::Object && self.obj && args.size() >= 2) {
                std::string type = args[0].to_string();
                self.obj->listeners[type].push_back(args[1]);
            }
            return Avm2Value::make_undefined();
        });
    vm.add_native_method(cls, "removeEventListener",
        [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) -> Avm2Value {
            if (self.type == Avm2ValueType::Object && self.obj && args.size() >= 2) {
                auto it = self.obj->listeners.find(args[0].to_string());
                if (it != self.obj->listeners.end()) {
                    auto &vec = it->second;
                    vec.erase(std::remove_if(vec.begin(), vec.end(),
                        [&](const Avm2Value &v) { return v.strict_equals(args[1]); }), vec.end());
                }
            }
            return Avm2Value::make_undefined();
        });
    vm.add_native_method(cls, "hasEventListener",
        [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) -> Avm2Value {
            if (self.type == Avm2ValueType::Object && self.obj && !args.empty()) {
                auto it = self.obj->listeners.find(args[0].to_string());
                return Avm2Value::make_bool(it != self.obj->listeners.end() && !it->second.empty());
            }
            return Avm2Value::make_bool(false);
        });
    vm.add_native_method(cls, "dispatchEvent",
        [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) -> Avm2Value {
            if (self.type == Avm2ValueType::Object && self.obj && !args.empty()) {
                Avm2Value type_v = v.get_property(args[0], "type");
                v.dispatch_event(self.obj, type_v.to_string());
                return Avm2Value::make_bool(true);
            }
            return Avm2Value::make_bool(false);
        });
    vm.add_native_method(cls, "willTrigger",
        [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) -> Avm2Value {
            return Avm2Value::make_bool(false);
        });
}

void install_display_props(Avm2VM &vm, std::shared_ptr<Avm2Class> cls) {
    auto add_num_prop = [&](const char *name, double Avm2Object::*field) {
        vm.add_native_getter(cls, name, [field](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
            if (self.type == Avm2ValueType::Object && self.obj) return Avm2Value::make_number((*self.obj).*field);
            return Avm2Value::make_number(0.0);
        });
        vm.add_native_setter(cls, name, [field](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
            if (self.type == Avm2ValueType::Object && self.obj && !args.empty()) (*self.obj).*field = args[0].to_number();
            return Avm2Value::make_undefined();
        });
    };
    add_num_prop("x", &Avm2Object::x);
    add_num_prop("y", &Avm2Object::y);
    add_num_prop("scaleX", &Avm2Object::scale_x);
    add_num_prop("scaleY", &Avm2Object::scale_y);
    add_num_prop("rotation", &Avm2Object::rotation);
    add_num_prop("alpha", &Avm2Object::alpha);
    add_num_prop("width", &Avm2Object::width);
    add_num_prop("height", &Avm2Object::height);

    vm.add_native_getter(cls, "visible", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(self.obj ? self.obj->visible : true);
    });
    vm.add_native_setter(cls, "visible", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) self.obj->visible = args[0].to_bool();
        return Avm2Value::make_undefined();
    });
    vm.add_native_getter(cls, "name", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(self.obj ? self.obj->name : "");
    });
    vm.add_native_setter(cls, "name", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) self.obj->name = args[0].to_string();
        return Avm2Value::make_undefined();
    });
    vm.add_native_getter(cls, "stage", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_object(v.stage());
    });
    vm.add_native_getter(cls, "root", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_object(v.root());
    });
    vm.add_native_getter(cls, "parent", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            if (auto p = self.obj->parent.lock()) return Avm2Value::make_object(p);
        }
        return Avm2Value::make_null();
    });
    vm.add_native_getter(cls, "loaderInfo", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        auto li = v.create_object(v.find_class("flash.display.LoaderInfo"));
        li->props["bytesLoaded"] = Avm2Value::make_uint(100);
        li->props["bytesTotal"] = Avm2Value::make_uint(100);
        li->props["url"] = Avm2Value::make_string("app:/game.swf");
        li->props["parameters"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        return Avm2Value::make_object(li);
    });
    vm.add_native_getter(cls, "mouseX", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(0.0);
    });
    vm.add_native_getter(cls, "mouseY", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(0.0);
    });
    vm.add_native_method(cls, "hitTestObject", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(cls, "hitTestPoint", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(cls, "localToGlobal", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return args.empty() ? Avm2Value::make_object(v.create_object(v.find_class("flash.geom.Point"))) : args[0];
    });
    vm.add_native_method(cls, "globalToLocal", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return args.empty() ? Avm2Value::make_object(v.create_object(v.find_class("flash.geom.Point"))) : args[0];
    });
    vm.add_native_method(cls, "getBounds", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        auto r = v.create_object(v.find_class("flash.geom.Rectangle"));
        r->props["x"] = Avm2Value::make_number(0);
        r->props["y"] = Avm2Value::make_number(0);
        r->props["width"] = Avm2Value::make_number(0);
        r->props["height"] = Avm2Value::make_number(0);
        return Avm2Value::make_object(r);
    });
    vm.add_native_method(cls, "getRect", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        auto r = v.create_object(v.find_class("flash.geom.Rectangle"));
        return Avm2Value::make_object(r);
    });
}

void install_container_methods(Avm2VM &vm, std::shared_ptr<Avm2Class> cls) {
    vm.add_native_method(cls, "addChild", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            auto child = args[0].obj;
            self.obj->children.push_back(child);
            child->parent = self.obj;
            v.dispatch_event(child, "added");
            if (self.obj == v.stage() || self.obj == v.root()) {
                v.dispatch_event(child, "addedToStage");
            }
            return args[0];
        }
        return args.empty() ? Avm2Value::make_null() : args[0];
    });
    vm.add_native_method(cls, "addChildAt", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2 && args[0].obj) {
            auto child = args[0].obj;
            size_t idx = static_cast<size_t>(std::max(0, args[1].to_int()));
            if (idx > self.obj->children.size()) idx = self.obj->children.size();
            self.obj->children.insert(self.obj->children.begin() + static_cast<ptrdiff_t>(idx), child);
            child->parent = self.obj;
            v.dispatch_event(child, "added");
            return args[0];
        }
        return args.empty() ? Avm2Value::make_null() : args[0];
    });
    vm.add_native_method(cls, "removeChild", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            auto &ch = self.obj->children;
            ch.erase(std::remove(ch.begin(), ch.end(), args[0].obj), ch.end());
            args[0].obj->parent.reset();
            return args[0];
        }
        return Avm2Value::make_null();
    });
    vm.add_native_method(cls, "removeChildAt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            size_t idx = static_cast<size_t>(std::max(0, args[0].to_int()));
            if (idx < self.obj->children.size()) {
                auto c = self.obj->children[idx];
                self.obj->children.erase(self.obj->children.begin() + static_cast<ptrdiff_t>(idx));
                c->parent.reset();
                return Avm2Value::make_object(c);
            }
        }
        return Avm2Value::make_null();
    });
    vm.add_native_method(cls, "getChildAt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            size_t idx = static_cast<size_t>(std::max(0, args[0].to_int()));
            if (idx < self.obj->children.size()) return Avm2Value::make_object(self.obj->children[idx]);
        }
        return Avm2Value::make_null();
    });
    vm.add_native_method(cls, "getChildByName", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            std::string nm = args[0].to_string();
            for (const auto &c : self.obj->children) {
                if (c && c->name == nm) return Avm2Value::make_object(c);
            }
        }
        return Avm2Value::make_null();
    });
    vm.add_native_method(cls, "getChildIndex", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            for (size_t i = 0; i < self.obj->children.size(); ++i) {
                if (self.obj->children[i] == args[0].obj) return Avm2Value::make_int(static_cast<int32_t>(i));
            }
        }
        return Avm2Value::make_int(-1);
    });
    vm.add_native_method(cls, "setChildIndex", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(cls, "contains", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            for (const auto &c : self.obj->children) {
                if (c == args[0].obj) return Avm2Value::make_bool(true);
            }
        }
        return Avm2Value::make_bool(false);
    });
    vm.add_native_getter(cls, "numChildren", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(self.obj ? static_cast<int32_t>(self.obj->children.size()) : 0);
    });
}

} // namespace

void install_avm2_builtins(Avm2VM &vm) {
    // Core language classes
    auto obj_cls = vm.register_native_class("", "Object", nullptr);
    vm.add_native_method(obj_cls, "toString", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(self.to_string());
    });
    vm.add_native_method(obj_cls, "hasOwnProperty", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            return Avm2Value::make_bool(self.obj->props.find(args[0].to_string()) != self.obj->props.end());
        }
        return Avm2Value::make_bool(false);
    });

    vm.register_native_class("", "Class", obj_cls);
    vm.register_native_class("", "Function", obj_cls);
    vm.register_native_class("", "Boolean", obj_cls);
    vm.register_native_class("", "int", obj_cls);
    vm.register_native_class("", "uint", obj_cls);
    vm.register_native_class("", "Number", obj_cls);
    vm.register_native_class("", "RegExp", obj_cls);
    vm.register_native_class("", "Date", obj_cls);
    vm.register_native_class("", "Error", obj_cls);
    vm.register_native_class("", "XML", obj_cls);
    vm.register_native_class("", "XMLList", obj_cls);
    vm.register_native_class("", "Namespace", obj_cls);
    vm.register_native_class("", "QName", obj_cls);

    // String
    auto str_cls = vm.register_native_class("", "String", obj_cls);
    vm.add_native_method(str_cls, "toLowerCase", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        std::string s = self.to_string();
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return Avm2Value::make_string(s);
    });
    vm.add_native_method(str_cls, "toUpperCase", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        std::string s = self.to_string();
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return Avm2Value::make_string(s);
    });
    vm.add_native_method(str_cls, "indexOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_int(-1);
        std::string s = self.to_string();
        size_t start = args.size() > 1 ? static_cast<size_t>(std::max(0, args[1].to_int())) : 0;
        size_t pos = s.find(args[0].to_string(), start);
        return Avm2Value::make_int(pos == std::string::npos ? -1 : static_cast<int32_t>(pos));
    });
    vm.add_native_method(str_cls, "substr", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        int32_t start = args.empty() ? 0 : args[0].to_int();
        if (start < 0) start = std::max(0, static_cast<int32_t>(s.size()) + start);
        if (static_cast<size_t>(start) >= s.size()) return Avm2Value::make_string("");
        size_t len = args.size() > 1 ? static_cast<size_t>(std::max(0, args[1].to_int())) : s.size();
        return Avm2Value::make_string(s.substr(static_cast<size_t>(start), len));
    });
    vm.add_native_method(str_cls, "substring", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        int32_t a = args.empty() ? 0 : std::max(0, args[0].to_int());
        int32_t b = args.size() > 1 ? std::max(0, args[1].to_int()) : static_cast<int32_t>(s.size());
        if (a > b) std::swap(a, b);
        if (static_cast<size_t>(a) >= s.size()) return Avm2Value::make_string("");
        return Avm2Value::make_string(s.substr(static_cast<size_t>(a), static_cast<size_t>(b - a)));
    });
    vm.add_native_method(str_cls, "split", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        std::string delim = args.empty() ? "" : args[0].to_string();
        std::vector<Avm2Value> parts;
        if (delim.empty()) {
            for (char c : s) parts.push_back(Avm2Value::make_string(std::string(1, c)));
        } else {
            size_t start = 0;
            while (true) {
                size_t p = s.find(delim, start);
                if (p == std::string::npos) {
                    parts.push_back(Avm2Value::make_string(s.substr(start)));
                    break;
                }
                parts.push_back(Avm2Value::make_string(s.substr(start, p - start)));
                start = p + delim.size();
            }
        }
        return Avm2Value::make_object(v.create_array(std::move(parts)));
    });

    // Array & Vector
    auto arr_cls = vm.register_native_class("", "Array", obj_cls);
    arr_cls->is_array_class = true;
    arr_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->is_array = true;
            if (args.size() == 1 && args[0].is_numeric()) {
                int32_t n = std::max(0, args[0].to_int());
                self.obj->array_items.resize(static_cast<size_t>(n), Avm2Value::make_undefined());
            } else {
                self.obj->array_items = args;
            }
        }
        return self;
    };
    vm.add_native_method(arr_cls, "push", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_array) {
            for (const auto &a : args) self.obj->array_items.push_back(a);
            return Avm2Value::make_uint(static_cast<uint32_t>(self.obj->array_items.size()));
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(arr_cls, "pop", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_array && !self.obj->array_items.empty()) {
            Avm2Value v = self.obj->array_items.back();
            self.obj->array_items.pop_back();
            return v;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(arr_cls, "shift", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_array && !self.obj->array_items.empty()) {
            Avm2Value v = self.obj->array_items.front();
            self.obj->array_items.erase(self.obj->array_items.begin());
            return v;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(arr_cls, "indexOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_array && !args.empty()) {
            size_t start = args.size() > 1 ? static_cast<size_t>(std::max(0, args[1].to_int())) : 0;
            for (size_t i = start; i < self.obj->array_items.size(); ++i) {
                if (self.obj->array_items[i].strict_equals(args[0])) return Avm2Value::make_int(static_cast<int32_t>(i));
            }
        }
        return Avm2Value::make_int(-1);
    });
    vm.add_native_method(arr_cls, "join", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string sep = args.empty() ? "," : args[0].to_string();
        std::string out;
        if (self.obj && self.obj->is_array) {
            for (size_t i = 0; i < self.obj->array_items.size(); ++i) {
                if (i > 0) out += sep;
                out += self.obj->array_items[i].to_string();
            }
        }
        return Avm2Value::make_string(out);
    });
    vm.add_native_method(arr_cls, "splice", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::vector<Avm2Value> removed;
        if (self.obj && self.obj->is_array && !args.empty()) {
            auto &items = self.obj->array_items;
            int32_t start = args[0].to_int();
            if (start < 0) start = std::max(0, static_cast<int32_t>(items.size()) + start);
            size_t s = std::min<size_t>(static_cast<size_t>(start), items.size());
            size_t del = args.size() > 1 ? std::min<size_t>(static_cast<size_t>(std::max(0, args[1].to_int())), items.size() - s) : (items.size() - s);
            for (size_t i = 0; i < del; ++i) removed.push_back(items[s + i]);
            items.erase(items.begin() + static_cast<ptrdiff_t>(s), items.begin() + static_cast<ptrdiff_t>(s + del));
            for (size_t i = 2; i < args.size(); ++i) {
                items.insert(items.begin() + static_cast<ptrdiff_t>(s + (i - 2)), args[i]);
            }
        }
        return Avm2Value::make_object(v.create_array(std::move(removed)));
    });
    vm.add_native_method(arr_cls, "slice", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::vector<Avm2Value> out;
        if (self.obj && self.obj->is_array) {
            auto &items = self.obj->array_items;
            size_t a = args.empty() ? 0 : std::min<size_t>(static_cast<size_t>(std::max(0, args[0].to_int())), items.size());
            size_t b = args.size() > 1 ? std::min<size_t>(static_cast<size_t>(std::max(0, args[1].to_int())), items.size()) : items.size();
            for (size_t i = a; i < b; ++i) out.push_back(items[i]);
        }
        return Avm2Value::make_object(v.create_array(std::move(out)));
    });

    auto vec_cls = vm.register_native_class("__AS3__.vec", "Vector", arr_cls);
    vec_cls->is_array_class = true;

    // Math
    auto math_cls = vm.register_native_class("", "Math", obj_cls);
    math_cls->static_object->props["PI"] = Avm2Value::make_number(3.14159265358979323846);
    math_cls->static_object->props["E"] = Avm2Value::make_number(2.71828182845904523536);
    math_cls->static_object->props["SQRT2"] = Avm2Value::make_number(1.41421356237309504880);
    vm.add_native_static_method(math_cls, "abs", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::fabs(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "floor", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::floor(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "ceil", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::ceil(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "round", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::floor(a[0].to_number() + 0.5));
    });
    vm.add_native_static_method(math_cls, "sqrt", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::sqrt(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "sin", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::sin(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "cos", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::cos(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "tan", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? 0.0 : std::tan(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "atan2", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.size() < 2 ? 0.0 : std::atan2(a[0].to_number(), a[1].to_number()));
    });
    vm.add_native_static_method(math_cls, "pow", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.size() < 2 ? 0.0 : std::pow(a[0].to_number(), a[1].to_number()));
    });
    vm.add_native_static_method(math_cls, "min", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        if (a.empty()) return Avm2Value::make_number(0.0);
        double m = a[0].to_number();
        for (size_t i = 1; i < a.size(); ++i) m = std::min(m, a[i].to_number());
        return Avm2Value::make_number(m);
    });
    vm.add_native_static_method(math_cls, "max", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        if (a.empty()) return Avm2Value::make_number(0.0);
        double m = a[0].to_number();
        for (size_t i = 1; i < a.size(); ++i) m = std::max(m, a[i].to_number());
        return Avm2Value::make_number(m);
    });
    vm.add_native_static_method(math_cls, "random", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(static_cast<double>(std::rand()) / (static_cast<double>(RAND_MAX) + 1.0));
    });

    // Global functions
    auto make_global_fn = [&](const std::string &name, NativeFn fn) {
        auto f = std::make_shared<Avm2Function>();
        f->name = name;
        f->is_native = true;
        f->native_fn = std::move(fn);
        vm.global()->props[name] = Avm2Value::make_function(f);
    };
    make_global_fn("trace", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        std::string line;
        for (size_t i = 0; i < args.size(); ++i) {
            if (i > 0) line += ' ';
            line += args[i].to_string();
        }
        v.add_trace(line);
        return Avm2Value::make_undefined();
    });
    make_global_fn("parseInt", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_number(0.0);
        int base = args.size() > 1 ? args[1].to_int() : 0;
        return Avm2Value::make_number(static_cast<double>(std::strtol(args[0].to_string().c_str(), nullptr, base)));
    });
    make_global_fn("parseFloat", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_number(0.0);
        return Avm2Value::make_number(std::strtod(args[0].to_string().c_str(), nullptr));
    });
    make_global_fn("isNaN", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_bool(args.empty() || std::isnan(args[0].to_number()));
    });
    make_global_fn("isFinite", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_bool(!args.empty() && std::isfinite(args[0].to_number()));
    });
    make_global_fn("getTimer", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(static_cast<int32_t>(now_ms()));
    });
    make_global_fn("getDefinitionByName", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_null();
        auto cls = v.find_class(args[0].to_string());
        if (cls) return Avm2Value::make_class(cls);
        v.record_compat("AVM2.getDefinitionByName:" + args[0].to_string());
        return Avm2Value::make_null();
    });
    make_global_fn("describeType", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_object(v.create_object(v.find_class("XML")));
    });

    // flash.events
    auto ev_cls = vm.register_native_class("flash.events", "Event", obj_cls);
    ev_cls->static_object->props["ENTER_FRAME"] = Avm2Value::make_string("enterFrame");
    ev_cls->static_object->props["ADDED_TO_STAGE"] = Avm2Value::make_string("addedToStage");
    ev_cls->static_object->props["REMOVED_FROM_STAGE"] = Avm2Value::make_string("removedFromStage");
    ev_cls->static_object->props["ADDED"] = Avm2Value::make_string("added");
    ev_cls->static_object->props["COMPLETE"] = Avm2Value::make_string("complete");
    ev_cls->static_object->props["RESIZE"] = Avm2Value::make_string("resize");
    ev_cls->static_object->props["CHANGE"] = Avm2Value::make_string("change");
    ev_cls->static_object->props["SOUND_COMPLETE"] = Avm2Value::make_string("soundComplete");
    vm.add_native_method(ev_cls, "stopPropagation", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    vm.add_native_method(ev_cls, "preventDefault", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });

    auto mouse_ev = vm.register_native_class("flash.events", "MouseEvent", ev_cls);
    mouse_ev->static_object->props["CLICK"] = Avm2Value::make_string("click");
    mouse_ev->static_object->props["MOUSE_DOWN"] = Avm2Value::make_string("mouseDown");
    mouse_ev->static_object->props["MOUSE_UP"] = Avm2Value::make_string("mouseUp");
    mouse_ev->static_object->props["MOUSE_MOVE"] = Avm2Value::make_string("mouseMove");
    mouse_ev->static_object->props["MOUSE_OVER"] = Avm2Value::make_string("mouseOver");
    mouse_ev->static_object->props["MOUSE_OUT"] = Avm2Value::make_string("mouseOut");
    mouse_ev->static_object->props["ROLL_OVER"] = Avm2Value::make_string("rollOver");
    mouse_ev->static_object->props["ROLL_OUT"] = Avm2Value::make_string("rollOut");

    auto key_ev = vm.register_native_class("flash.events", "KeyboardEvent", ev_cls);
    key_ev->static_object->props["KEY_DOWN"] = Avm2Value::make_string("keyDown");
    key_ev->static_object->props["KEY_UP"] = Avm2Value::make_string("keyUp");

    auto timer_ev = vm.register_native_class("flash.events", "TimerEvent", ev_cls);
    timer_ev->static_object->props["TIMER"] = Avm2Value::make_string("timer");
    timer_ev->static_object->props["TIMER_COMPLETE"] = Avm2Value::make_string("timerComplete");

    vm.register_native_class("flash.events", "ProgressEvent", ev_cls);
    vm.register_native_class("flash.events", "IOErrorEvent", ev_cls);
    vm.register_native_class("flash.events", "SecurityErrorEvent", ev_cls);
    vm.register_native_class("flash.events", "FocusEvent", ev_cls);
    vm.register_native_class("flash.events", "IEventDispatcher", obj_cls)->is_interface = true;

    auto ed_cls = vm.register_native_class("flash.events", "EventDispatcher", obj_cls);
    install_event_dispatcher(vm, ed_cls);

    // flash.display
    auto disp_cls = vm.register_native_class("flash.display", "DisplayObject", ed_cls);
    disp_cls->is_display_class = true;
    install_display_props(vm, disp_cls);

    auto inter_cls = vm.register_native_class("flash.display", "InteractiveObject", disp_cls);
    inter_cls->is_display_class = true;

    auto cont_cls = vm.register_native_class("flash.display", "DisplayObjectContainer", inter_cls);
    cont_cls->is_display_class = true;
    install_container_methods(vm, cont_cls);

    auto sprite_cls = vm.register_native_class("flash.display", "Sprite", cont_cls);
    sprite_cls->is_display_class = true;
    vm.add_native_getter(sprite_cls, "graphics", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            auto it = self.obj->props.find("__graphics");
            if (it != self.obj->props.end()) return it->second;
            auto g = Avm2Value::make_object(v.create_object(v.find_class("flash.display.Graphics")));
            self.obj->props["__graphics"] = g;
            return g;
        }
        return Avm2Value::make_null();
    });

    auto mc_cls = vm.register_native_class("flash.display", "MovieClip", sprite_cls);
    mc_cls->is_display_class = true;
    vm.add_native_method(mc_cls, "play", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->playing = true;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "stop", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->playing = false;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "gotoAndPlay", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            self.obj->playing = true;
            if (args[0].is_numeric()) self.obj->current_frame = std::max<uint32_t>(1, args[0].to_uint());
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "gotoAndStop", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            self.obj->playing = false;
            if (args[0].is_numeric()) self.obj->current_frame = std::max<uint32_t>(1, args[0].to_uint());
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "nextFrame", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->current_frame < self.obj->total_frames) self.obj->current_frame++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "prevFrame", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->current_frame > 1) self.obj->current_frame--;
        return Avm2Value::make_undefined();
    });
    vm.add_native_getter(mc_cls, "currentFrame", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(self.obj ? static_cast<int32_t>(self.obj->current_frame) : 1);
    });
    vm.add_native_getter(mc_cls, "totalFrames", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(self.obj ? static_cast<int32_t>(self.obj->total_frames) : 1);
    });
    vm.add_native_getter(mc_cls, "framesLoaded", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(self.obj ? static_cast<int32_t>(self.obj->total_frames) : 1);
    });

    auto shape_cls = vm.register_native_class("flash.display", "Shape", disp_cls);
    shape_cls->is_display_class = true;
    auto stage_cls = vm.register_native_class("flash.display", "Stage", cont_cls);
    stage_cls->is_display_class = true;
    auto gfx_cls = vm.register_native_class("flash.display", "Graphics", obj_cls);
    for (const char *m : {"clear", "beginFill", "beginGradientFill", "endFill", "lineStyle", "moveTo", "lineTo", "curveTo", "drawRect", "drawRoundRect", "drawCircle", "drawEllipse"}) {
        vm.add_native_method(gfx_cls, m, [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
            return Avm2Value::make_undefined();
        });
    }
    vm.register_native_class("flash.display", "Bitmap", disp_cls)->is_display_class = true;
    vm.register_native_class("flash.display", "BitmapData", obj_cls);
    vm.register_native_class("flash.display", "SimpleButton", inter_cls)->is_display_class = true;
    vm.register_native_class("flash.display", "Loader", cont_cls)->is_display_class = true;
    vm.register_native_class("flash.display", "LoaderInfo", ed_cls);
    vm.register_native_class("flash.display", "StageScaleMode", obj_cls);
    vm.register_native_class("flash.display", "StageAlign", obj_cls);
    vm.register_native_class("flash.display", "StageQuality", obj_cls);
    vm.register_native_class("flash.display", "BlendMode", obj_cls);

    // flash.geom
    auto pt_cls = vm.register_native_class("flash.geom", "Point", obj_cls);
    pt_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["x"] = Avm2Value::make_number(args.size() > 0 ? args[0].to_number() : 0.0);
            self.obj->props["y"] = Avm2Value::make_number(args.size() > 1 ? args[1].to_number() : 0.0);
        }
        return self;
    };
    auto rect_cls = vm.register_native_class("flash.geom", "Rectangle", obj_cls);
    rect_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["x"] = Avm2Value::make_number(args.size() > 0 ? args[0].to_number() : 0.0);
            self.obj->props["y"] = Avm2Value::make_number(args.size() > 1 ? args[1].to_number() : 0.0);
            self.obj->props["width"] = Avm2Value::make_number(args.size() > 2 ? args[2].to_number() : 0.0);
            self.obj->props["height"] = Avm2Value::make_number(args.size() > 3 ? args[3].to_number() : 0.0);
        }
        return self;
    };
    vm.register_native_class("flash.geom", "Matrix", obj_cls);
    vm.register_native_class("flash.geom", "ColorTransform", obj_cls);
    vm.register_native_class("flash.geom", "Transform", obj_cls);

    // flash.text
    auto tf_cls = vm.register_native_class("flash.text", "TextField", inter_cls);
    tf_cls->is_display_class = true;
    vm.add_native_getter(tf_cls, "text", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(self.obj ? self.obj->text : "");
    });
    vm.add_native_setter(tf_cls, "text", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) self.obj->text = args[0].to_string();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(tf_cls, "setTextFormat", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.register_native_class("flash.text", "TextFormat", obj_cls);
    vm.register_native_class("flash.text", "TextFormatAlign", obj_cls);
    vm.register_native_class("flash.text", "TextFieldAutoSize", obj_cls);
    vm.register_native_class("flash.text", "AntiAliasType", obj_cls);

    // flash.media
    auto snd_cls = vm.register_native_class("flash.media", "Sound", ed_cls);
    vm.add_native_method(snd_cls, "play", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_object(v.create_object(v.find_class("flash.media.SoundChannel")));
    });
    auto sc_cls = vm.register_native_class("flash.media", "SoundChannel", ed_cls);
    vm.add_native_method(sc_cls, "stop", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.register_native_class("flash.media", "SoundTransform", obj_cls);
    auto sm_cls = vm.register_native_class("flash.media", "SoundMixer", obj_cls);
    vm.add_native_static_method(sm_cls, "stopAll", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });

    // flash.utils
    auto ba_cls = vm.register_native_class("flash.utils", "ByteArray", obj_cls);
    ba_cls->is_byte_array_class = true;
    vm.add_native_method(ba_cls, "writeByte", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            uint8_t b = static_cast<uint8_t>(args[0].to_int() & 0xFF);
            if (self.obj->byte_pos >= self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 1);
            self.obj->bytes[self.obj->byte_pos++] = b;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readByte", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos < self.obj->bytes.size()) {
            return Avm2Value::make_int(static_cast<int8_t>(self.obj->bytes[self.obj->byte_pos++]));
        }
        return Avm2Value::make_int(0);
    });
    auto dict_cls = vm.register_native_class("flash.utils", "Dictionary", obj_cls);
    dict_cls->is_dictionary_class = true;
    auto timer_cls = vm.register_native_class("flash.utils", "Timer", ed_cls);
    timer_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            if (!args.empty()) self.obj->timer_delay_ms = args[0].to_number();
            if (args.size() > 1) self.obj->timer_repeat = args[1].to_int();
        }
        return self;
    };
    vm.add_native_method(timer_cls, "start", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->timer_running = true;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(timer_cls, "stop", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->timer_running = false;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(timer_cls, "reset", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) { self.obj->timer_running = false; self.obj->timer_count = 0; }
        return Avm2Value::make_undefined();
    });

    // flash.ui
    auto kb_cls = vm.register_native_class("flash.ui", "Keyboard", obj_cls);
    kb_cls->static_object->props["LEFT"] = Avm2Value::make_int(37);
    kb_cls->static_object->props["UP"] = Avm2Value::make_int(38);
    kb_cls->static_object->props["RIGHT"] = Avm2Value::make_int(39);
    kb_cls->static_object->props["DOWN"] = Avm2Value::make_int(40);
    kb_cls->static_object->props["SPACE"] = Avm2Value::make_int(32);
    kb_cls->static_object->props["ENTER"] = Avm2Value::make_int(13);
    kb_cls->static_object->props["ESCAPE"] = Avm2Value::make_int(27);
    auto mouse_cls = vm.register_native_class("flash.ui", "Mouse", obj_cls);
    vm.add_native_static_method(mouse_cls, "hide", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    vm.add_native_static_method(mouse_cls, "show", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });

    // flash.filters (stubs)
    auto bf_cls = vm.register_native_class("flash.filters", "BitmapFilter", obj_cls);
    vm.register_native_class("flash.filters", "GlowFilter", bf_cls);
    vm.register_native_class("flash.filters", "DropShadowFilter", bf_cls);
    vm.register_native_class("flash.filters", "BlurFilter", bf_cls);
    vm.register_native_class("flash.filters", "ColorMatrixFilter", bf_cls);

    // Offline stubs: flash.net, flash.external, flash.system
    vm.register_native_class("flash.net", "URLRequest", obj_cls);
    auto urll_cls = vm.register_native_class("flash.net", "URLLoader", ed_cls);
    vm.add_native_method(urll_cls, "load", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        v.record_compat("AVM2.offline_stub:URLLoader.load");
        return Avm2Value::make_undefined();
    });
    auto so_cls = vm.register_native_class("flash.net", "SharedObject", ed_cls);
    vm.add_native_static_method(so_cls, "getLocal", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        auto so = v.create_object(v.find_class("flash.net.SharedObject"));
        auto data = v.create_object(v.find_class("Object"));
        so->props["data"] = Avm2Value::make_object(data);
        so->name = args.empty() ? "default" : args[0].to_string();
        return Avm2Value::make_object(so);
    });
    vm.add_native_method(so_cls, "flush", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string("flushed");
    });

    auto ei_cls = vm.register_native_class("flash.external", "ExternalInterface", obj_cls);
    ei_cls->static_object->props["available"] = Avm2Value::make_bool(false);
    vm.add_native_static_method(ei_cls, "call", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        std::string nm = args.empty() ? "" : args[0].to_string();
        v.record_compat("AVM2.offline_stub:ExternalInterface.call(" + nm + ")");
        return Avm2Value::make_undefined();
    });
    vm.add_native_static_method(ei_cls, "addCallback", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });

    auto sec_cls = vm.register_native_class("flash.system", "Security", obj_cls);
    vm.add_native_static_method(sec_cls, "allowDomain", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    vm.add_native_static_method(sec_cls, "allowInsecureDomain", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    auto cap_cls = vm.register_native_class("flash.system", "Capabilities", obj_cls);
    cap_cls->static_object->props["playerType"] = Avm2Value::make_string("StandAlone");
    cap_cls->static_object->props["language"] = Avm2Value::make_string("fr");
    cap_cls->static_object->props["version"] = Avm2Value::make_string("F3D 11,0,0,0");

    // fl.transitions stubs
    vm.register_native_class("fl.transitions", "Tween", ed_cls);
    vm.register_native_class("fl.transitions", "TweenEvent", ev_cls);
    vm.register_native_class("fl.transitions.easing", "None", obj_cls);
    vm.register_native_class("fl.transitions.easing", "Regular", obj_cls);
}

} // namespace f3d_avm2

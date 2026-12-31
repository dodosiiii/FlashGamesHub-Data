#include "as3_amf3.hpp"
#include "as3_filters.hpp"
#include "as3_math.hpp"
#include "as3_raster.hpp"
#include "as3_xml.hpp"
#include "as3_zlib.hpp"
#include "avm2_vm.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace f3d_avm2 {

namespace {

struct DisplayTransform {
    double x = 0.0;
    double y = 0.0;
    double scale_x = 1.0;
    double scale_y = 1.0;
    double rotation = 0.0;
};

DisplayTransform display_world_transform(const std::shared_ptr<Avm2Object> &obj) {
    std::vector<std::shared_ptr<Avm2Object>> chain;
    for (auto cur = obj; cur; cur = cur->parent.lock()) chain.push_back(cur);
    DisplayTransform out;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const auto &node = *it;
        const double a = out.rotation * (3.14159265358979323846 / 180.0);
        const double ox = node->x * out.scale_x;
        const double oy = node->y * out.scale_y;
        out.x += ox * std::cos(a) - oy * std::sin(a);
        out.y += ox * std::sin(a) + oy * std::cos(a);
        out.scale_x *= node->scale_x;
        out.scale_y *= node->scale_y;
        out.rotation += node->rotation;
    }
    return out;
}

std::pair<double, double> display_local_to_global(const DisplayTransform &t, double x, double y) {
    const double a = t.rotation * (3.14159265358979323846 / 180.0);
    const double sx = x * t.scale_x;
    const double sy = y * t.scale_y;
    return {t.x + sx * std::cos(a) - sy * std::sin(a),
            t.y + sx * std::sin(a) + sy * std::cos(a)};
}

std::pair<double, double> display_global_to_local(const DisplayTransform &t, double x, double y) {
    const double a = -t.rotation * (3.14159265358979323846 / 180.0);
    const double dx = x - t.x;
    const double dy = y - t.y;
    return {std::abs(t.scale_x) > 1e-12 ? (dx * std::cos(a) - dy * std::sin(a)) / t.scale_x : 0.0,
            std::abs(t.scale_y) > 1e-12 ? (dx * std::sin(a) + dy * std::cos(a)) / t.scale_y : 0.0};
}

std::string embedded_swf_package_path(const std::vector<uint8_t> &bytes) {
    uint64_t hash = 0xCBF29CE484222325ULL;
    for (uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 0x100000001B3ULL;
    }
    static constexpr char hex[] = "0123456789abcdef";
    char name[17] = {};
    for (int i = 15; i >= 0; --i) {
        name[i] = hex[hash & 0x0FULL];
        hash >>= 4;
    }
    return std::string("nested/") + name + "/romfs/timeline.bin";
}

bool schedule_nested_swf_package(Avm2VM &vm, const std::vector<uint8_t> &bytes) {
    if (!vm.nested_movie_request || bytes.size() < 3 ||
        !((bytes[0] == 'F' && bytes[1] == 'W' && bytes[2] == 'S') ||
          (bytes[0] == 'C' && bytes[1] == 'W' && bytes[2] == 'S') ||
          (bytes[0] == 'Z' && bytes[1] == 'W' && bytes[2] == 'S'))) return false;
    const std::string nested_path = embedded_swf_package_path(bytes);
    std::vector<uint8_t> nested_timeline;
    if (!vm.read_local_asset("romfs:/" + nested_path, nested_timeline) ||
        nested_timeline.empty()) return false;
    vm.nested_movie_request(nested_path);
    return true;
}

bool schedule_embedded_game_package(Avm2VM &vm, const std::vector<uint8_t> &bytes) {
    if (!vm.nested_movie_request || bytes.size() < 3 ||
        !((bytes[0] == 'F' && bytes[1] == 'W' && bytes[2] == 'S') ||
          (bytes[0] == 'C' && bytes[1] == 'W' && bytes[2] == 'S') ||
          (bytes[0] == 'Z' && bytes[1] == 'W' && bytes[2] == 'S'))) return false;
    std::string marker = embedded_swf_package_path(bytes);
    const size_t timeline_pos = marker.rfind("timeline.bin");
    if (timeline_pos == std::string::npos) return false;
    marker.replace(timeline_pos, std::strlen("timeline.bin"), "game-content.flag");
    std::vector<uint8_t> role;
    if (!vm.read_local_asset("romfs:/" + marker, role) ||
        role.size() < 9 || std::memcmp(role.data(), "F3D2_GAME", 9) != 0) return false;
    return schedule_nested_swf_package(vm, bytes);
}

std::array<double, 4> display_local_bounds(const std::shared_ptr<Avm2Object> &obj) {
    double left = 0.0, top = 0.0;
    double right = obj ? obj->width : 0.0;
    double bottom = obj ? obj->height : 0.0;
    if (!obj) return {0.0, 0.0, 0.0, 0.0};
    const std::vector<Avm2Object::GfxCommand> *commands = &obj->gfx_commands;
    auto it = obj->props.find("__graphics");
    if (commands->empty() && it != obj->props.end() && it->second.obj)
        commands = &it->second.obj->gfx_commands;
    if (right <= 0.0 || bottom <= 0.0) {
        bool have = false;
        for (const auto &g : *commands) {
            const double x0 = std::min(g.x, g.w), x1 = std::max(g.x, g.w);
            const double y0 = std::min(g.y, g.h), y1 = std::max(g.y, g.h);
            if (!have) { left = x0; top = y0; right = x1; bottom = y1; have = true; }
            else { left = std::min(left, x0); top = std::min(top, y0);
                   right = std::max(right, x1); bottom = std::max(bottom, y1); }
        }
    }
    return {left, top, right, bottom};
}

std::array<double, 4> display_global_bounds(const std::shared_ptr<Avm2Object> &obj) {
    if (!obj) return {0.0, 0.0, 0.0, 0.0};
    const auto b = display_local_bounds(obj);
    const auto t = display_world_transform(obj);
    const std::array<std::pair<double, double>, 4> corners = {
        display_local_to_global(t, b[0], b[1]), display_local_to_global(t, b[2], b[1]),
        display_local_to_global(t, b[0], b[3]), display_local_to_global(t, b[2], b[3])};
    double left = corners[0].first, right = left, top = corners[0].second, bottom = top;
    for (const auto &p : corners) {
        left = std::min(left, p.first); right = std::max(right, p.first);
        top = std::min(top, p.second); bottom = std::max(bottom, p.second);
    }
    return {left, top, right, bottom};
}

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
                return Avm2Value::make_bool(v.dispatch_event(self.obj, type_v.to_string(), args[0].obj));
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
        if (auto st = v.stage()) {
            auto it = st->props.find("loaderInfo");
            if (it != st->props.end() && it->second.type == Avm2ValueType::Object && it->second.obj) {
                return it->second;
            }
        }
        auto li = v.create_object(v.find_class("flash.display.LoaderInfo"));
        li->props["bytesLoaded"] = Avm2Value::make_uint(100);
        li->props["bytesTotal"] = Avm2Value::make_uint(100);
        const std::string movie_url = v.base_url().empty() ? "app:/game.swf" : v.base_url();
        li->props["url"] = Avm2Value::make_string(movie_url);
        li->props["loaderURL"] = Avm2Value::make_string(movie_url);
        li->props["contentType"] = Avm2Value::make_string("application/x-shockwave-flash");
        li->props["sameDomain"] = Avm2Value::make_bool(true);
        li->props["childAllowsParent"] = Avm2Value::make_bool(true);
        li->props["parentAllowsChild"] = Avm2Value::make_bool(true);
        li->props["parameters"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        if (auto ed_cls = v.find_class("flash.events.EventDispatcher")) {
            li->props["sharedEvents"] = Avm2Value::make_object(v.create_object(ed_cls));
        }
        if (auto r = v.root()) li->props["content"] = Avm2Value::make_object(r);
        if (auto ad = v.find_class("flash.system.ApplicationDomain")) {
            if (ad->static_object) {
                auto ad_it = ad->static_object->props.find("currentDomain");
                if (ad_it != ad->static_object->props.end()) li->props["applicationDomain"] = ad_it->second;
            }
        }
        Avm2Value val = Avm2Value::make_object(li);
        if (auto st = v.stage()) st->props["loaderInfo"] = val;
        return val;
    });
    vm.add_native_getter(cls, "mouseX", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(v.pointer_x());
    });
    vm.add_native_getter(cls, "mouseY", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(v.pointer_y());
    });
    vm.add_native_method(cls, "hitTestObject", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || args.empty() || !args[0].obj) return Avm2Value::make_bool(false);
        const auto a = display_global_bounds(self.obj);
        const auto b = display_global_bounds(args[0].obj);
        return Avm2Value::make_bool(a[0] <= b[2] && a[2] >= b[0] && a[1] <= b[3] && a[3] >= b[1]);
    });
    vm.add_native_method(cls, "hitTestPoint", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || args.size() < 2) return Avm2Value::make_bool(false);
        const auto p = display_global_to_local(display_world_transform(self.obj), args[0].to_number(), args[1].to_number());
        const auto b = display_local_bounds(self.obj);
        return Avm2Value::make_bool(p.first >= b[0] && p.first <= b[2] && p.second >= b[1] && p.second <= b[3]);
    });
    vm.add_native_method(cls, "localToGlobal", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_object(v.create_object(v.find_class("flash.geom.Point")));
        const auto p = display_local_to_global(display_world_transform(self.obj),
            v.get_property(args[0], "x").to_number(), v.get_property(args[0], "y").to_number());
        return v.construct_class(v.find_class("flash.geom.Point"), {Avm2Value::make_number(p.first), Avm2Value::make_number(p.second)});
    });
    vm.add_native_method(cls, "globalToLocal", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_object(v.create_object(v.find_class("flash.geom.Point")));
        const auto p = display_global_to_local(display_world_transform(self.obj),
            v.get_property(args[0], "x").to_number(), v.get_property(args[0], "y").to_number());
        return v.construct_class(v.find_class("flash.geom.Point"), {Avm2Value::make_number(p.first), Avm2Value::make_number(p.second)});
    });
    vm.add_native_method(cls, "getBounds", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        const auto b = display_global_bounds(self.obj);
        auto r = v.create_object(v.find_class("flash.geom.Rectangle"));
        r->props["x"] = Avm2Value::make_number(b[0]);
        r->props["y"] = Avm2Value::make_number(b[1]);
        r->props["width"] = Avm2Value::make_number(std::max(0.0, b[2] - b[0]));
        r->props["height"] = Avm2Value::make_number(std::max(0.0, b[3] - b[1]));
        return Avm2Value::make_object(r);
    });
    vm.add_native_method(cls, "getRect", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        const auto b = display_local_bounds(self.obj);
        auto r = v.create_object(v.find_class("flash.geom.Rectangle"));
        r->props["x"] = Avm2Value::make_number(b[0]);
        r->props["y"] = Avm2Value::make_number(b[1]);
        r->props["width"] = Avm2Value::make_number(std::max(0.0, b[2] - b[0]));
        r->props["height"] = Avm2Value::make_number(std::max(0.0, b[3] - b[1]));
        return Avm2Value::make_object(r);
    });
}

void install_container_methods(Avm2VM &vm, std::shared_ptr<Avm2Class> cls) {
    vm.add_native_method(cls, "addChild", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            auto child = args[0].obj;
            for (auto ancestor = self.obj; ancestor; ancestor = ancestor->parent.lock()) {
                if (ancestor == child) return args[0];
            }
            if (auto old_parent = child->parent.lock()) {
                auto &old_children = old_parent->children;
                old_children.erase(std::remove(old_children.begin(), old_children.end(), child), old_children.end());
            }
            self.obj->children.erase(std::remove(self.obj->children.begin(), self.obj->children.end(), child), self.obj->children.end());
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
            for (auto ancestor = self.obj; ancestor; ancestor = ancestor->parent.lock()) {
                if (ancestor == child) return args[0];
            }
            if (auto old_parent = child->parent.lock()) {
                auto &old_children = old_parent->children;
                old_children.erase(std::remove(old_children.begin(), old_children.end(), child), old_children.end());
            }
            self.obj->children.erase(std::remove(self.obj->children.begin(), self.obj->children.end(), child), self.obj->children.end());
            size_t idx = static_cast<size_t>(std::max<int32_t>(0, args[1].to_int()));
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
            size_t idx = static_cast<size_t>(std::max<int32_t>(0, args[0].to_int()));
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
            size_t idx = static_cast<size_t>(std::max<int32_t>(0, args[0].to_int()));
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
    vm.add_native_method(cls, "setChildIndex", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2 && args[0].obj) {
            auto &children = self.obj->children;
            auto it = std::find(children.begin(), children.end(), args[0].obj);
            if (it != children.end()) {
                auto child = *it;
                children.erase(it);
                const size_t idx = std::min<size_t>(static_cast<size_t>(std::max<int32_t>(0, args[1].to_int())), children.size());
                children.insert(children.begin() + static_cast<ptrdiff_t>(idx), child);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(cls, "swapChildrenAt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2) {
            const int32_t ai = args[0].to_int(), bi = args[1].to_int();
            if (ai >= 0 && bi >= 0 && static_cast<size_t>(ai) < self.obj->children.size() &&
                static_cast<size_t>(bi) < self.obj->children.size()) {
                std::swap(self.obj->children[static_cast<size_t>(ai)], self.obj->children[static_cast<size_t>(bi)]);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(cls, "swapChildren", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2 && args[0].obj && args[1].obj) {
            auto first = std::find(self.obj->children.begin(), self.obj->children.end(), args[0].obj);
            auto second = std::find(self.obj->children.begin(), self.obj->children.end(), args[1].obj);
            if (first != self.obj->children.end() && second != self.obj->children.end())
                std::iter_swap(first, second);
        }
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
    vm.add_native_getter(cls, "children", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        auto list_cls = v.find_class("Array");
        auto list = v.create_object(list_cls);
        if (list) {
            list->is_array = true;
            if (self.obj) {
                list->array_items.reserve(self.obj->children.size());
                for (const auto &child : self.obj->children) {
                    list->array_items.push_back(Avm2Value::make_object(child));
                }
            }
        }
        return Avm2Value::make_object(list);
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
    auto fn_cls = vm.register_native_class("", "Function", obj_cls);
    vm.add_native_method(fn_cls, "call", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.type != Avm2ValueType::Function || !self.fn) return Avm2Value::make_undefined();
        Avm2Value this_arg = args.empty() ? Avm2Value::make_undefined() : args[0];
        std::vector<Avm2Value> call_args;
        if (args.size() > 1) call_args.assign(args.begin() + 1, args.end());
        return v.call_function(self.fn, this_arg, call_args);
    });
    vm.add_native_method(fn_cls, "apply", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.type != Avm2ValueType::Function || !self.fn) return Avm2Value::make_undefined();
        Avm2Value this_arg = args.empty() ? Avm2Value::make_undefined() : args[0];
        std::vector<Avm2Value> call_args;
        if (args.size() > 1 && args[1].obj && args[1].obj->is_array) {
            call_args = args[1].obj->array_items;
        }
        return v.call_function(self.fn, this_arg, call_args);
    });
    auto bool_cls = vm.register_native_class("", "Boolean", obj_cls);
    vm.add_native_method(bool_cls, "toString", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(self.to_bool() ? "true" : "false");
    });
    vm.add_native_method(bool_cls, "valueOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(self.to_bool());
    });
    vm.register_native_class("", "int", obj_cls);
    vm.register_native_class("", "uint", obj_cls);
    auto num_cls = vm.register_native_class("", "Number", obj_cls);
    num_cls->static_object->props["MAX_VALUE"] = Avm2Value::make_number(f3d_as3::kNumberMaxValue);
    num_cls->static_object->props["MIN_VALUE"] = Avm2Value::make_number(f3d_as3::kNumberMinValue);
    num_cls->static_object->props["NaN"] = Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN());
    num_cls->static_object->props["POSITIVE_INFINITY"] = Avm2Value::make_number(std::numeric_limits<double>::infinity());
    num_cls->static_object->props["NEGATIVE_INFINITY"] = Avm2Value::make_number(-std::numeric_limits<double>::infinity());
    vm.add_native_method(num_cls, "toString", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        int32_t radix = args.empty() ? 10 : args[0].to_int();
        if (radix < 2 || radix > 36) {
            auto e = v.create_object(v.find_class("Error"));
            e->props["name"] = Avm2Value::make_string("RangeError");
            e->props["message"] = Avm2Value::make_string("Error #1003: The radix argument is not between 2 and 36.");
            e->props["errorID"] = Avm2Value::make_int(1003);
            v.throw_exception(Avm2Value::make_object(e));
            return Avm2Value::make_string(f3d_as3::as3_num_str_base10(self.to_number()));
        }
        return Avm2Value::make_string(f3d_as3::as3_num_to_string_radix(self.to_number(), radix));
    });
    vm.add_native_method(num_cls, "toFixed", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        int32_t digits = args.empty() ? 0 : args[0].to_int();
        if (digits < 0 || digits > 20) {
            auto e = v.create_object(v.find_class("Error"));
            e->props["name"] = Avm2Value::make_string("RangeError");
            e->props["message"] = Avm2Value::make_string("Error #1002: Number.toFixed has a range of 0 to 20.");
            e->props["errorID"] = Avm2Value::make_int(1002);
            v.throw_exception(Avm2Value::make_object(e));
            return Avm2Value::make_string(f3d_as3::as3_num_str_base10(self.to_number()));
        }
        return Avm2Value::make_string(f3d_as3::as3_num_to_fixed(self.to_number(), digits));
    });
    vm.add_native_method(num_cls, "toExponential", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        int32_t digits = args.empty() ? 0 : args[0].to_int();
        if (digits < 0 || digits > 20) {
            auto e = v.create_object(v.find_class("Error"));
            e->props["name"] = Avm2Value::make_string("RangeError");
            e->props["message"] = Avm2Value::make_string("Error #1002: Number.toExponential has a range of 0 to 20.");
            e->props["errorID"] = Avm2Value::make_int(1002);
            v.throw_exception(Avm2Value::make_object(e));
            return Avm2Value::make_string(f3d_as3::as3_num_str_base10(self.to_number()));
        }
        return Avm2Value::make_string(f3d_as3::as3_num_to_exponential(self.to_number(), digits));
    });
    vm.add_native_method(num_cls, "toPrecision", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty() || args[0].is_null_or_undefined()) {
            return Avm2Value::make_string(f3d_as3::as3_num_str_base10(self.to_number()));
        }
        int32_t p = args[0].to_int();
        if (p < 1 || p > 21) {
            auto e = v.create_object(v.find_class("Error"));
            e->props["name"] = Avm2Value::make_string("RangeError");
            e->props["message"] = Avm2Value::make_string("Error #1002: Number.toPrecision has a range of 1 to 21.");
            e->props["errorID"] = Avm2Value::make_int(1002);
            v.throw_exception(Avm2Value::make_object(e));
            return Avm2Value::make_string(f3d_as3::as3_num_str_base10(self.to_number()));
        }
        return Avm2Value::make_string(f3d_as3::as3_num_to_precision(self.to_number(), p));
    });
    vm.add_native_method(num_cls, "valueOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(self.to_number());
    });
    auto re_cls = vm.register_native_class("", "RegExp", obj_cls);
    re_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["source"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
            self.obj->props["global"] = Avm2Value::make_bool(args.size() > 1 && args[1].to_string().find('g') != std::string::npos);
            self.obj->props["ignoreCase"] = Avm2Value::make_bool(args.size() > 1 && args[1].to_string().find('i') != std::string::npos);
        }
        return self;
    };
    vm.add_native_method(re_cls, "test", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_bool(false);
        std::string src = v.get_property(self, "source").to_string();
        std::string txt = args[0].to_string();
        return Avm2Value::make_bool(src.empty() || txt.find(src) != std::string::npos);
    });
    auto date_cls = vm.register_native_class("", "Date", obj_cls);
    date_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            double ms = args.empty() ? static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::system_clock::now().time_since_epoch()).count())
                                     : args[0].to_number();
            self.obj->props["__ms"] = Avm2Value::make_number(ms);
        }
        return self;
    };
    vm.add_native_method(date_cls, "getTime", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return v.get_property(self, "__ms");
    });
    vm.add_native_static_method(date_cls, "now", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()));
    });
    auto err_cls = vm.register_native_class("", "Error", obj_cls);
    err_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["name"] = Avm2Value::make_string("Error");
            self.obj->props["message"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
            self.obj->props["errorID"] = args.size() > 1 ? args[1] : Avm2Value::make_int(0);
        }
        return self;
    };
    vm.add_native_method(err_cls, "getStackTrace", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj) return Avm2Value::make_string("");
        auto mit = self.obj->props.find("message");
        auto nit = self.obj->props.find("name");
        return Avm2Value::make_string(
            (nit != self.obj->props.end() ? nit->second.to_string() : std::string("Error")) +
            ": " + (mit != self.obj->props.end() ? mit->second.to_string() : std::string("")));
    });
    vm.add_native_method(err_cls, "toString", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj) return Avm2Value::make_string("Error");
        auto nit = self.obj->props.find("name");
        auto mit = self.obj->props.find("message");
        std::string nm = nit != self.obj->props.end() ? nit->second.to_string() : "Error";
        std::string msg = mit != self.obj->props.end() ? mit->second.to_string() : "";
        return Avm2Value::make_string(msg.empty() ? nm : (nm + ": " + msg));
    });
    auto xml_cls = vm.register_native_class("", "XML", obj_cls);
    auto xmll_cls = vm.register_native_class("", "XMLList", obj_cls);
    vm.add_native_method(xmll_cls, "length", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(s.obj && s.obj->is_array ? static_cast<int32_t>(s.obj->array_items.size()) : 0);
    });
    auto xml_decode_entities = [](const std::string &in) -> std::string {
        return f3d_as3::xml_decode_entities(in);
    };
    auto xml_parse_into = [xml_cls, xml_decode_entities](Avm2VM &v, const std::shared_ptr<Avm2Object> &root_obj, const std::string &src) {
        root_obj->text = src;
        root_obj->name.clear();
        root_obj->children.clear();
        root_obj->props["__attrs"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        root_obj->props["__text"] = Avm2Value::make_string("");
        auto skip_ws = [&](size_t &p) {
            while (p < src.size() && (src[p] == ' ' || src[p] == '\t' || src[p] == '\n' || src[p] == '\r')) ++p;
        };
        std::function<bool(size_t &, const std::shared_ptr<Avm2Object> &, bool)> parse_node =
            [&](size_t &p, const std::shared_ptr<Avm2Object> &node, bool is_root) -> bool {
            while (p < src.size()) {
                size_t lt = src.find('<', p);
                if (lt == std::string::npos) {
                    std::string chunk = xml_decode_entities(src.substr(p));
                    auto tit = node->props.find("__text");
                    if (tit != node->props.end()) node->props["__text"] = Avm2Value::make_string(tit->second.to_string() + chunk);
                    p = src.size();
                    return true;
                }
                if (lt > p) {
                    std::string chunk = xml_decode_entities(src.substr(p, lt - p));
                    auto tit = node->props.find("__text");
                    if (tit != node->props.end()) node->props["__text"] = Avm2Value::make_string(tit->second.to_string() + chunk);
                    p = lt;
                }
                if (src.compare(p, 4, "<!--") == 0) {
                    size_t end = src.find("-->", p + 4);
                    p = (end == std::string::npos) ? src.size() : (end + 3);
                    continue;
                }
                if (src.compare(p, 2, "<?") == 0) {
                    size_t end = src.find("?>", p + 2);
                    p = (end == std::string::npos) ? src.size() : (end + 2);
                    continue;
                }
                if (src.compare(p, 9, "<![CDATA[") == 0) {
                    size_t end = src.find("]]>", p + 9);
                    std::string cdata = (end == std::string::npos) ? src.substr(p + 9) : src.substr(p + 9, end - (p + 9));
                    auto tit = node->props.find("__text");
                    if (tit != node->props.end()) node->props["__text"] = Avm2Value::make_string(tit->second.to_string() + cdata);
                    p = (end == std::string::npos) ? src.size() : (end + 3);
                    continue;
                }
                if (p + 1 < src.size() && src[p + 1] == '/') {
                    size_t gt = src.find('>', p + 2);
                    p = (gt == std::string::npos) ? src.size() : (gt + 1);
                    return true;
                }
                // Opening element
                size_t tag_start = p + 1;
                size_t tag_end = src.find_first_of(" \t\n\r/>", tag_start);
                if (tag_end == std::string::npos) { p = src.size(); return false; }
                std::string tag_name = src.substr(tag_start, tag_end - tag_start);
                p = tag_end;
                std::shared_ptr<Avm2Object> el = (is_root && node->name.empty()) ? node : v.create_object(xml_cls);
                el->name = tag_name;
                auto attrs_obj = v.create_object(v.find_class("Object"));
                el->props["__attrs"] = Avm2Value::make_object(attrs_obj);
                el->props["__text"] = Avm2Value::make_string("");
                if (el != node) {
                    el->parent = node;
                    node->children.push_back(el);
                }
                bool self_close = false;
                while (p < src.size()) {
                    skip_ws(p);
                    if (p >= src.size()) break;
                    if (src[p] == '/') {
                        self_close = true;
                        size_t gt = src.find('>', p);
                        p = (gt == std::string::npos) ? src.size() : (gt + 1);
                        break;
                    }
                    if (src[p] == '>') {
                        ++p;
                        break;
                    }
                    size_t an_start = p;
                    while (p < src.size() && src[p] != '=' && src[p] != '>' && src[p] != '/' &&
                           src[p] != ' ' && src[p] != '\t' && src[p] != '\n' && src[p] != '\r') ++p;
                    std::string aname = src.substr(an_start, p - an_start);
                    skip_ws(p);
                    std::string aval;
                    if (p < src.size() && src[p] == '=') {
                        ++p;
                        skip_ws(p);
                        if (p < src.size() && (src[p] == '"' || src[p] == '\'')) {
                            char q = src[p++];
                            size_t av_start = p;
                            size_t av_end = src.find(q, p);
                            if (av_end == std::string::npos) { aval = src.substr(av_start); p = src.size(); }
                            else { aval = src.substr(av_start, av_end - av_start); p = av_end + 1; }
                            aval = xml_decode_entities(aval);
                        }
                    }
                    if (!aname.empty()) attrs_obj->props[aname] = Avm2Value::make_string(aval);
                }
                size_t el_end_pos = p;
                if (!self_close) {
                    size_t body_start = p;
                    parse_node(p, el, false);
                    if (el != node && p >= tag_start - 1) {
                        el->text = src.substr(tag_start - 1, p - (tag_start - 1));
                    }
                    (void)body_start;
                } else if (el != node) {
                    el->text = src.substr(tag_start - 1, el_end_pos - (tag_start - 1));
                }
                if (is_root && el == node) return true;
            }
            return true;
        };
        size_t pos = 0;
        parse_node(pos, root_obj, true);
    };
    xml_cls->native_ctor = [xml_parse_into](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            xml_parse_into(v, self.obj, args.empty() ? "" : args[0].to_string());
        }
        return self;
    };
    vm.add_native_method(xml_cls, "name", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(s.obj ? s.obj->name : "");
    });
    vm.add_native_method(xml_cls, "localName", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        if (!s.obj) return Avm2Value::make_string("");
        size_t colon = s.obj->name.find(':');
        return Avm2Value::make_string(colon == std::string::npos ? s.obj->name : s.obj->name.substr(colon + 1));
    });
    vm.add_native_method(xml_cls, "toXMLString", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(s.obj ? s.obj->text : "");
    });
    vm.add_native_method(xml_cls, "toString", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(s.obj ? s.obj->text : "");
    });
    vm.add_native_method(xml_cls, "text", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        if (!s.obj) return Avm2Value::make_string("");
        auto it = s.obj->props.find("__text");
        return Avm2Value::make_string(it != s.obj->props.end() ? it->second.to_string() : "");
    });
    vm.add_native_method(xml_cls, "length", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(1);
    });
    vm.add_native_method(xml_cls, "parent", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        if (!s.obj) return Avm2Value::make_undefined();
        auto p = s.obj->parent.lock();
        return p ? Avm2Value::make_object(p) : Avm2Value::make_undefined();
    });
    vm.add_native_method(xml_cls, "hasSimpleContent", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(!s.obj || s.obj->children.empty());
    });
    vm.add_native_method(xml_cls, "hasComplexContent", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(s.obj && !s.obj->children.empty());
    });
    vm.add_native_method(xml_cls, "attribute", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && !a.empty()) {
            std::string aname = a[0].to_string();
            auto ait = s.obj->props.find("__attrs");
            if (ait != s.obj->props.end() && ait->second.obj) {
                auto vit = ait->second.obj->props.find(aname);
                if (vit != ait->second.obj->props.end()) return vit->second;
            }
        }
        return Avm2Value::make_string("");
    });
    vm.add_native_method(xml_cls, "attributes", [xmll_cls](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        auto list = v.create_object(xmll_cls);
        list->is_array = true;
        if (s.obj) {
            auto ait = s.obj->props.find("__attrs");
            if (ait != s.obj->props.end() && ait->second.obj) {
                for (const auto &kv : ait->second.obj->props) list->array_items.push_back(kv.second);
            }
        }
        return Avm2Value::make_object(list);
    });
    vm.add_native_method(xml_cls, "children", [xmll_cls](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        auto list = v.create_object(xmll_cls);
        list->is_array = true;
        if (s.obj) {
            for (const auto &ch : s.obj->children) list->array_items.push_back(Avm2Value::make_object(ch));
        }
        return Avm2Value::make_object(list);
    });
    vm.add_native_method(xml_cls, "child", [xmll_cls](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        auto list = v.create_object(xmll_cls);
        list->is_array = true;
        std::string target = a.empty() ? "" : a[0].to_string();
        if (s.obj) {
            for (const auto &ch : s.obj->children) {
                if (ch && (target == "*" || ch->name == target)) list->array_items.push_back(Avm2Value::make_object(ch));
            }
        }
        return Avm2Value::make_object(list);
    });
    vm.add_native_method(xml_cls, "elements", [xmll_cls](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        auto list = v.create_object(xmll_cls);
        list->is_array = true;
        std::string target = a.empty() ? "*" : a[0].to_string();
        if (s.obj) {
            for (const auto &ch : s.obj->children) {
                if (ch && (target == "*" || ch->name == target)) list->array_items.push_back(Avm2Value::make_object(ch));
            }
        }
        return Avm2Value::make_object(list);
    });
    vm.add_native_method(xml_cls, "appendChild", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && !a.empty() && a[0].obj) {
            a[0].obj->parent = s.obj;
            s.obj->children.push_back(a[0].obj);
        }
        return s;
    });
    vm.register_native_class("", "Namespace", obj_cls);
    vm.register_native_class("", "QName", obj_cls);

    // String (UTF-16 code-unit semantics adapted from flashporter/as3/as3rt.c)
    auto str_cls = vm.register_native_class("", "String", obj_cls);
    vm.add_native_static_method(str_cls, "fromCharCode", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        std::string out;
        out.reserve(args.size());
        for (const auto &a : args) {
            uint32_t code = a.to_uint() & 0xFFFFu;
            f3d_as3::as3_utf8_append(out, code);
        }
        return Avm2Value::make_string(std::move(out));
    });
    vm.add_native_method(str_cls, "charAt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        int32_t idx = args.empty() ? 0 : args[0].to_int();
        return Avm2Value::make_string(f3d_as3::as3_utf16_char_at(self.to_string(), idx));
    });
    vm.add_native_method(str_cls, "charCodeAt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        int32_t idx = args.empty() ? 0 : args[0].to_int();
        int32_t code = f3d_as3::as3_utf16_code_at(self.to_string(), idx);
        if (code < 0) return Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN());
        return Avm2Value::make_number(static_cast<double>(code));
    });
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
        size_t start_u = args.size() > 1 ? static_cast<size_t>(std::max<int32_t>(0, args[1].to_int())) : 0;
        size_t start_b = f3d_as3::as3_utf16_to_byte(s, start_u);
        size_t pos = s.find(args[0].to_string(), start_b);
        return Avm2Value::make_int(pos == std::string::npos ? -1 : static_cast<int32_t>(f3d_as3::as3_byte_to_utf16(s, pos)));
    });
    vm.add_native_method(str_cls, "lastIndexOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_int(-1);
        std::string s = self.to_string();
        size_t len_u = f3d_as3::as3_utf16_len(s);
        size_t start_u = len_u;
        if (args.size() > 1 && args[1].type != Avm2ValueType::Undefined) {
            int32_t st = args[1].to_int();
            if (st < 0) return Avm2Value::make_int(-1);
            start_u = std::min<size_t>(static_cast<size_t>(st), len_u);
        }
        size_t start_b = f3d_as3::as3_utf16_to_byte(s, start_u);
        size_t pos = s.rfind(args[0].to_string(), start_b);
        return Avm2Value::make_int(pos == std::string::npos ? -1 : static_cast<int32_t>(f3d_as3::as3_byte_to_utf16(s, pos)));
    });
    vm.add_native_method(str_cls, "substr", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        int32_t len_u = static_cast<int32_t>(f3d_as3::as3_utf16_len(s));
        int32_t start = args.empty() ? 0 : args[0].to_int();
        if (start < 0) start = std::max<int32_t>(0, len_u + start);
        if (start >= len_u) return Avm2Value::make_string("");
        int32_t count = (args.size() > 1 && args[1].type != Avm2ValueType::Undefined)
                            ? std::max<int32_t>(0, args[1].to_int())
                            : (len_u - start);
        int32_t end_u = std::min<int32_t>(len_u, start + count);
        size_t b0 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(start));
        size_t b1 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(end_u));
        return Avm2Value::make_string(s.substr(b0, b1 - b0));
    });
    vm.add_native_method(str_cls, "substring", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        int32_t len_u = static_cast<int32_t>(f3d_as3::as3_utf16_len(s));
        int32_t a = args.empty() ? 0 : std::max<int32_t>(0, args[0].to_int());
        int32_t b = (args.size() > 1 && args[1].type != Avm2ValueType::Undefined)
                        ? std::max<int32_t>(0, args[1].to_int())
                        : len_u;
        if (a > b) std::swap(a, b);
        if (a >= len_u) return Avm2Value::make_string("");
        b = std::min<int32_t>(b, len_u);
        size_t b0 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(a));
        size_t b1 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(b));
        return Avm2Value::make_string(s.substr(b0, b1 - b0));
    });
    vm.add_native_method(str_cls, "slice", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        int32_t len_u = static_cast<int32_t>(f3d_as3::as3_utf16_len(s));
        int32_t a = args.empty() ? 0 : args[0].to_int();
        int32_t b = (args.size() > 1 && args[1].type != Avm2ValueType::Undefined) ? args[1].to_int() : len_u;
        if (a < 0) a = std::max<int32_t>(0, len_u + a);
        if (b < 0) b = std::max<int32_t>(0, len_u + b);
        if (a >= b || a >= len_u) return Avm2Value::make_string("");
        b = std::min<int32_t>(b, len_u);
        size_t b0 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(a));
        size_t b1 = f3d_as3::as3_utf16_to_byte(s, static_cast<size_t>(b));
        return Avm2Value::make_string(s.substr(b0, b1 - b0));
    });
    vm.add_native_method(str_cls, "replace", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        if (args.size() < 2) return Avm2Value::make_string(s);
        bool is_global = false;
        std::string pat;
        if (args[0].obj) {
            auto sit = args[0].obj->props.find("source");
            if (sit != args[0].obj->props.end()) pat = sit->second.to_string();
            auto git = args[0].obj->props.find("global");
            if (git != args[0].obj->props.end()) is_global = git->second.to_bool();
        } else {
            pat = args[0].to_string();
        }
        std::string rep = args[1].to_string();
        if (!pat.empty()) {
            size_t pos = 0;
            while ((pos = s.find(pat, pos)) != std::string::npos) {
                s.replace(pos, pat.size(), rep);
                pos += rep.size();
                if (!is_global) break;
            }
        }
        return Avm2Value::make_string(s);
    });
    vm.add_native_method(str_cls, "split", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string s = self.to_string();
        std::string delim = args.empty() ? "" : args[0].to_string();
        std::vector<Avm2Value> parts;
        if (delim.empty()) {
            size_t pos = 0;
            while (pos < s.size()) {
                size_t step = 1;
                f3d_as3::as3_utf8_decode_one(s.data(), s.size(), pos, &step);
                parts.push_back(Avm2Value::make_string(s.substr(pos, step)));
                pos += step;
            }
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
    arr_cls->static_object->props["CASEINSENSITIVE"] = Avm2Value::make_uint(1u);
    arr_cls->static_object->props["DESCENDING"] = Avm2Value::make_uint(2u);
    arr_cls->static_object->props["UNIQUESORT"] = Avm2Value::make_uint(4u);
    arr_cls->static_object->props["RETURNINDEXEDARRAY"] = Avm2Value::make_uint(8u);
    arr_cls->static_object->props["NUMERIC"] = Avm2Value::make_uint(16u);
    arr_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->is_array = true;
            if (args.size() == 1 && args[0].is_numeric()) {
                int32_t n = std::max<int32_t>(0, args[0].to_int());
                if (static_cast<size_t>(n) > f3d_as3::kMaxArrayLength) {
                    n = static_cast<int32_t>(f3d_as3::kMaxArrayLength);
                }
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
    vm.add_native_method(arr_cls, "unshift", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_array) {
            self.obj->array_items.insert(self.obj->array_items.begin(), args.begin(), args.end());
            return Avm2Value::make_uint(static_cast<uint32_t>(self.obj->array_items.size()));
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(arr_cls, "reverse", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_array) {
            std::reverse(self.obj->array_items.begin(), self.obj->array_items.end());
        }
        return self;
    });
    vm.add_native_method(arr_cls, "concat", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::vector<Avm2Value> out;
        if (self.obj && self.obj->is_array) out = self.obj->array_items;
        for (const auto &a : args) {
            if (a.obj && a.obj->is_array) {
                out.insert(out.end(), a.obj->array_items.begin(), a.obj->array_items.end());
            } else {
                out.push_back(a);
            }
        }
        return Avm2Value::make_object(v.create_array(std::move(out)));
    });
    vm.add_native_method(arr_cls, "indexOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_array && !args.empty()) {
            const auto &items = self.obj->array_items;
            int32_t len = static_cast<int32_t>(items.size());
            int32_t start = args.size() > 1 ? args[1].to_int() : 0;
            if (start < 0) start = std::max<int32_t>(0, len + start);
            for (int32_t i = start; i < len; ++i) {
                if (items[static_cast<size_t>(i)].strict_equals(args[0])) return Avm2Value::make_int(i);
            }
        }
        return Avm2Value::make_int(-1);
    });
    vm.add_native_method(arr_cls, "lastIndexOf", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_array && !args.empty()) {
            const auto &items = self.obj->array_items;
            int32_t len = static_cast<int32_t>(items.size());
            if (len == 0) return Avm2Value::make_int(-1);
            int32_t start = args.size() > 1 ? args[1].to_int() : (len - 1);
            if (start < 0) start = len + start;
            if (start >= len) start = len - 1;
            for (int32_t i = start; i >= 0; --i) {
                if (items[static_cast<size_t>(i)].strict_equals(args[0])) return Avm2Value::make_int(i);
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
                if (!self.obj->array_items[i].is_null_or_undefined()) {
                    out += self.obj->array_items[i].to_string();
                }
            }
        }
        return Avm2Value::make_string(out);
    });
    vm.add_native_method(arr_cls, "splice", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::vector<Avm2Value> removed;
        if (self.obj && self.obj->is_array && !args.empty()) {
            auto &items = self.obj->array_items;
            int32_t start = args[0].to_int();
            if (start < 0) start = std::max<int32_t>(0, static_cast<int32_t>(items.size()) + start);
            size_t s = std::min<size_t>(static_cast<size_t>(start), items.size());
            size_t del = args.size() > 1 ? std::min<size_t>(static_cast<size_t>(std::max<int32_t>(0, args[1].to_int())), items.size() - s) : (items.size() - s);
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
            int32_t len = static_cast<int32_t>(items.size());
            int32_t s = args.empty() ? 0 : args[0].to_int();
            int32_t e = (args.size() > 1 && args[1].type != Avm2ValueType::Undefined) ? args[1].to_int() : len;
            if (s < 0) s = std::max<int32_t>(0, len + s);
            if (e < 0) e = std::max<int32_t>(0, len + e);
            size_t a = std::min<size_t>(static_cast<size_t>(s), items.size());
            size_t b = std::min<size_t>(static_cast<size_t>(e), items.size());
            for (size_t i = a; i < b; ++i) out.push_back(items[i]);
        }
        return Avm2Value::make_object(v.create_array(std::move(out)));
    });
    vm.add_native_method(arr_cls, "sort", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || !self.obj->is_array) return self;
        auto &items = self.obj->array_items;
        std::shared_ptr<Avm2Function> cmp_fn;
        uint32_t flags = 0;
        if (!args.empty()) {
            if (args[0].type == Avm2ValueType::Function && args[0].fn) {
                cmp_fn = args[0].fn;
                if (args.size() > 1) flags = args[1].to_uint();
            } else if (args[0].is_numeric()) {
                flags = args[0].to_uint();
            }
        }
        const bool case_ins = (flags & 1u) != 0;
        const bool descending = (flags & 2u) != 0;
        const bool return_idx = (flags & 8u) != 0;
        const bool numeric = (flags & 16u) != 0;
        auto compare_values = [&](const Avm2Value &a, const Avm2Value &b) -> int {
            if (a.type == Avm2ValueType::Undefined && b.type == Avm2ValueType::Undefined) return 0;
            if (a.type == Avm2ValueType::Undefined) return 1;
            if (b.type == Avm2ValueType::Undefined) return -1;
            int r = 0;
            if (cmp_fn) {
                double d = v.call_function(cmp_fn, Avm2Value::make_null(), {a, b}).to_number();
                if (std::isnan(d) || d == 0.0) r = 0;
                else r = d < 0.0 ? -1 : 1;
            } else if (numeric) {
                double da = a.to_number();
                double db = b.to_number();
                if (std::isnan(da) && std::isnan(db)) r = 0;
                else if (std::isnan(da)) r = 1;
                else if (std::isnan(db)) r = -1;
                else r = (da < db) ? -1 : ((da > db) ? 1 : 0);
            } else {
                std::string sa = a.to_string();
                std::string sb = b.to_string();
                if (case_ins) {
                    std::transform(sa.begin(), sa.end(), sa.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    std::transform(sb.begin(), sb.end(), sb.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                }
                r = (sa < sb) ? -1 : ((sa > sb) ? 1 : 0);
            }
            return descending ? -r : r;
        };
        std::vector<size_t> indices(items.size());
        for (size_t i = 0; i < indices.size(); ++i) indices[i] = i;
        std::stable_sort(indices.begin(), indices.end(), [&](size_t ia, size_t ib) {
            return compare_values(items[ia], items[ib]) < 0;
        });
        if (return_idx) {
            std::vector<Avm2Value> out;
            out.reserve(indices.size());
            for (size_t idx : indices) out.push_back(Avm2Value::make_uint(static_cast<uint32_t>(idx)));
            return Avm2Value::make_object(v.create_array(std::move(out)));
        }
        std::vector<Avm2Value> sorted;
        sorted.reserve(indices.size());
        for (size_t idx : indices) sorted.push_back(std::move(items[idx]));
        items = std::move(sorted);
        return self;
    });

    auto vec_cls = vm.register_native_class("__AS3__.vec", "Vector", arr_cls);
    vec_cls->is_array_class = true;

    // Math
    auto math_cls = vm.register_native_class("", "Math", obj_cls);
    math_cls->static_object->props["PI"] = Avm2Value::make_number(3.14159265358979323846);
    math_cls->static_object->props["E"] = Avm2Value::make_number(2.71828182845904523536);
    math_cls->static_object->props["LN2"] = Avm2Value::make_number(0.6931471805599453);
    math_cls->static_object->props["LN10"] = Avm2Value::make_number(2.302585092994046);
    math_cls->static_object->props["LOG2E"] = Avm2Value::make_number(1.4426950408889634);
    math_cls->static_object->props["LOG10E"] = Avm2Value::make_number(0.4342944819032518);
    math_cls->static_object->props["SQRT1_2"] = Avm2Value::make_number(0.7071067811865476);
    math_cls->static_object->props["SQRT2"] = Avm2Value::make_number(1.41421356237309504880);
    vm.add_native_static_method(math_cls, "abs", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::fabs(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "floor", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : f3d_as3::as3_floor(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "ceil", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::ceil(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "round", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : f3d_as3::as3_round(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "sqrt", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::sqrt(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "sin", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::sin(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "cos", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::cos(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "tan", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::tan(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "asin", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::asin(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "acos", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::acos(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "atan", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::atan(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "atan2", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.size() < 2 ? std::numeric_limits<double>::quiet_NaN() : std::atan2(a[0].to_number(), a[1].to_number()));
    });
    vm.add_native_static_method(math_cls, "exp", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::exp(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "log", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.empty() ? std::numeric_limits<double>::quiet_NaN() : std::log(a[0].to_number()));
    });
    vm.add_native_static_method(math_cls, "pow", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        return Avm2Value::make_number(a.size() < 2 ? std::numeric_limits<double>::quiet_NaN() : f3d_as3::as3_pow(a[0].to_number(), a[1].to_number()));
    });
    vm.add_native_static_method(math_cls, "min", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        if (a.empty()) return Avm2Value::make_number(std::numeric_limits<double>::infinity());
        double m = a[0].to_number();
        for (size_t i = 1; i < a.size(); ++i) m = f3d_as3::as3_min(m, a[i].to_number());
        return Avm2Value::make_number(m);
    });
    vm.add_native_static_method(math_cls, "max", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &a) {
        if (a.empty()) return Avm2Value::make_number(-std::numeric_limits<double>::infinity());
        double m = a[0].to_number();
        for (size_t i = 1; i < a.size(); ++i) m = f3d_as3::as3_max(m, a[i].to_number());
        return Avm2Value::make_number(m);
    });
    vm.add_native_static_method(math_cls, "random", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(f3d_as3::as3_random());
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
        if (args.empty()) return Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN());
        int32_t base = args.size() > 1 ? args[1].to_int() : 0;
        return Avm2Value::make_number(f3d_as3::as3_parse_int(args[0].to_string().c_str(), base));
    });
    make_global_fn("parseFloat", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_number(std::numeric_limits<double>::quiet_NaN());
        return Avm2Value::make_number(f3d_as3::as3_parse_float(args[0].to_string().c_str()));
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
        auto cls = v.resolve_class(args[0].to_string());
        if (cls) return Avm2Value::make_class(cls);
        v.record_compat("AVM2.getDefinitionByName:" + args[0].to_string());
        return Avm2Value::make_null();
    });
    make_global_fn("setTimeout", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.size() >= 2 && args[0].type == Avm2ValueType::Function && args[0].fn) {
            std::vector<Avm2Value> cb_args(args.begin() + 2, args.end());
            return Avm2Value::make_uint(v.schedule_callback(args[0].fn, args[1].to_number(), false, cb_args));
        }
        return Avm2Value::make_uint(0);
    });
    make_global_fn("setInterval", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.size() >= 2 && args[0].type == Avm2ValueType::Function && args[0].fn) {
            std::vector<Avm2Value> cb_args(args.begin() + 2, args.end());
            return Avm2Value::make_uint(v.schedule_callback(args[0].fn, args[1].to_number(), true, cb_args));
        }
        return Avm2Value::make_uint(0);
    });
    make_global_fn("clearTimeout", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (!args.empty()) v.clear_scheduled(args[0].to_uint());
        return Avm2Value::make_undefined();
    });
    make_global_fn("clearInterval", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (!args.empty()) v.clear_scheduled(args[0].to_uint());
        return Avm2Value::make_undefined();
    });
    make_global_fn("getQualifiedClassName", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_string("");
        if (args[0].type == Avm2ValueType::Class && args[0].cls) return Avm2Value::make_string(args[0].cls->full_name);
        if (args[0].type == Avm2ValueType::Object && args[0].obj && args[0].obj->cls) return Avm2Value::make_string(args[0].obj->cls->full_name);
        return Avm2Value::make_string(args[0].type_of());
    });
    make_global_fn("describeType", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_object(v.create_object(v.find_class("XML")));
    });
    auto hex_digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    auto pct_decode = [hex_digit](const std::string &s, bool allow_unicode) -> std::string {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '%') {
                if (allow_unicode && i + 5 < s.size() && (s[i + 1] == 'u' || s[i + 1] == 'U')) {
                    int h0 = hex_digit(s[i + 2]), h1 = hex_digit(s[i + 3]);
                    int h2 = hex_digit(s[i + 4]), h3 = hex_digit(s[i + 5]);
                    if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                        uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                        if (cp < 0x80) out.push_back((char)cp);
                        else if (cp < 0x800) {
                            out.push_back((char)(0xC0 | (cp >> 6)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back((char)(0xE0 | (cp >> 12)));
                            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back((char)(0x80 | (cp & 0x3F)));
                        }
                        i += 5;
                        continue;
                    }
                }
                if (i + 2 < s.size()) {
                    int hi = hex_digit(s[i + 1]), lo = hex_digit(s[i + 2]);
                    if (hi >= 0 && lo >= 0) {
                        out.push_back((char)((hi << 4) | lo));
                        i += 2;
                        continue;
                    }
                }
            }
            out.push_back(s[i]);
        }
        return out;
    };
    auto pct_encode = [](const std::string &s, const char *safe) -> std::string {
        static const char kHex[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s) {
            const bool is_alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if (is_alnum || (safe && std::strchr(safe, (char)c) != nullptr)) {
                out.push_back((char)c);
            } else {
                out.push_back('%');
                out.push_back(kHex[(c >> 4) & 0xF]);
                out.push_back(kHex[c & 0xF]);
            }
        }
        return out;
    };
    make_global_fn("unescape", [pct_decode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_decode(args[0].to_string(), true));
    });
    make_global_fn("escape", [pct_encode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_encode(args[0].to_string(), "@*_+-./"));
    });
    make_global_fn("decodeURI", [pct_decode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_decode(args[0].to_string(), false));
    });
    make_global_fn("decodeURIComponent", [pct_decode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_decode(args[0].to_string(), false));
    });
    make_global_fn("encodeURI", [pct_encode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_encode(args[0].to_string(), ";/?:@&=+$,#-_.!~*'()"));
    });
    make_global_fn("encodeURIComponent", [pct_encode](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "undefined" : pct_encode(args[0].to_string(), "-_.!~*'()"));
    });

    // flash.events
    auto ev_cls = vm.register_native_class("flash.events", "Event", obj_cls);
    ev_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["type"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
            self.obj->props["bubbles"] = Avm2Value::make_bool(args.size() > 1 && args[1].to_bool());
            self.obj->props["cancelable"] = Avm2Value::make_bool(args.size() > 2 && args[2].to_bool());
            self.obj->props["defaultPrevented"] = Avm2Value::make_bool(false);
        }
        return self;
    };
    ev_cls->static_object->props["ENTER_FRAME"] = Avm2Value::make_string("enterFrame");
    ev_cls->static_object->props["ADDED_TO_STAGE"] = Avm2Value::make_string("addedToStage");
    ev_cls->static_object->props["REMOVED_FROM_STAGE"] = Avm2Value::make_string("removedFromStage");
    ev_cls->static_object->props["ADDED"] = Avm2Value::make_string("added");
    ev_cls->static_object->props["COMPLETE"] = Avm2Value::make_string("complete");
    ev_cls->static_object->props["RESIZE"] = Avm2Value::make_string("resize");
    ev_cls->static_object->props["CHANGE"] = Avm2Value::make_string("change");
    ev_cls->static_object->props["SOUND_COMPLETE"] = Avm2Value::make_string("soundComplete");
    vm.add_native_method(ev_cls, "stopPropagation", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->props["__propagationStopped"] = Avm2Value::make_bool(true);
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ev_cls, "stopImmediatePropagation", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["__immediatePropagationStopped"] = Avm2Value::make_bool(true);
            self.obj->props["__propagationStopped"] = Avm2Value::make_bool(true);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ev_cls, "preventDefault", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && v.get_property(self, "cancelable").to_bool())
            self.obj->props["defaultPrevented"] = Avm2Value::make_bool(true);
        return Avm2Value::make_undefined();
    });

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

    auto context_menu_ev = vm.register_native_class("flash.events", "ContextMenuEvent", ev_cls);
    context_menu_ev->static_object->props["MENU_ITEM_SELECT"] = Avm2Value::make_string("menuItemSelect");
    context_menu_ev->static_object->props["MENU_SELECT"] = Avm2Value::make_string("menuSelect");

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
    vm.add_native_method(mc_cls, "play", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->playing = true;
            v.sync_root_timeline(self.obj);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "stop", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->playing = false;
            v.sync_root_timeline(self.obj);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "addFrameScript", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            for (size_t i = 0; i + 1 < args.size(); i += 2) {
                uint32_t frame_1based = static_cast<uint32_t>(std::max<int32_t>(0, args[i].to_int())) + 1;
                if (args[i + 1].type == Avm2ValueType::Function && args[i + 1].fn) {
                    self.obj->frame_scripts[frame_1based] = args[i + 1].fn;
                } else if (args[i + 1].is_null_or_undefined()) {
                    self.obj->frame_scripts.erase(frame_1based);
                }
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "gotoAndPlay", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            const uint32_t old_frame = self.obj->current_frame;
            self.obj->playing = true;
            if (args[0].is_numeric()) {
                self.obj->current_frame = std::min(self.obj->total_frames,
                    std::max<uint32_t>(1, args[0].to_uint()));
                v.sync_root_timeline(self.obj);
                if (self.obj->current_frame != old_frame) v.run_frame_script(self.obj);
            } else {
                auto it = self.obj->frame_labels.find(args[0].to_string());
                if (it != self.obj->frame_labels.end()) {
                    self.obj->current_frame = std::min(self.obj->total_frames, it->second);
                    v.sync_root_timeline(self.obj);
                    if (self.obj->current_frame != old_frame) v.run_frame_script(self.obj);
                } else {
                    v.sync_root_timeline(self.obj);
                }
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "gotoAndStop", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            const uint32_t old_frame = self.obj->current_frame;
            self.obj->playing = false;
            if (args[0].is_numeric()) {
                self.obj->current_frame = std::min(self.obj->total_frames,
                    std::max<uint32_t>(1, args[0].to_uint()));
                v.sync_root_timeline(self.obj);
                if (self.obj->current_frame != old_frame) v.run_frame_script(self.obj);
            } else {
                auto it = self.obj->frame_labels.find(args[0].to_string());
                if (it != self.obj->frame_labels.end()) {
                    self.obj->current_frame = std::min(self.obj->total_frames, it->second);
                    v.sync_root_timeline(self.obj);
                    if (self.obj->current_frame != old_frame) v.run_frame_script(self.obj);
                } else {
                    v.sync_root_timeline(self.obj);
                }
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "nextFrame", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->current_frame < self.obj->total_frames) {
            self.obj->current_frame++;
            v.sync_root_timeline(self.obj);
            v.run_frame_script(self.obj);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mc_cls, "prevFrame", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->current_frame > 1) {
            self.obj->current_frame--;
            v.sync_root_timeline(self.obj);
            v.run_frame_script(self.obj);
        }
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
    vm.add_native_method(stage_cls, "invalidate", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    auto gfx_cls = vm.register_native_class("flash.display", "Graphics", obj_cls);
    vm.add_native_method(gfx_cls, "clear", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->gfx_commands.clear();
            self.obj->gfx_has_fill = false;
            self.obj->gfx_has_line = false;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "beginFill", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            uint32_t rgb = args.empty() ? 0u : args[0].to_uint();
            double a = args.size() > 1 ? std::max(0.0, std::min(1.0, args[1].to_number())) : 1.0;
            self.obj->gfx_has_fill = true;
            self.obj->gfx_fill_is_gradient = false;
            self.obj->gfx_fill_bitmap.reset();
            self.obj->gfx_fill_color = (rgb << 8) | static_cast<uint32_t>(a * 255.0);
            self.obj->gfx_fill_color_end = self.obj->gfx_fill_color;
            self.obj->gfx_fill_alpha = a;
            self.obj->gfx_path.clear();
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "beginGradientFill", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->gfx_has_fill = true;
            self.obj->gfx_fill_is_gradient = false;
            self.obj->gfx_fill_is_radial = false;
            self.obj->gfx_fill_bitmap.reset();
            self.obj->gfx_path.clear();
            if (!args.empty() && args[0].to_string() == "radial") {
                self.obj->gfx_fill_is_radial = true;
            }
            double a0 = 1.0, a1 = 1.0;
            if (args.size() > 2 && args[2].obj && args[2].obj->is_array && !args[2].obj->array_items.empty()) {
                a0 = std::max(0.0, std::min(1.0, args[2].obj->array_items[0].to_number()));
                a1 = std::max(0.0, std::min(1.0, args[2].obj->array_items.back().to_number()));
            }
            if (args.size() > 1 && args[1].obj && args[1].obj->is_array && !args[1].obj->array_items.empty()) {
                uint32_t rgb0 = args[1].obj->array_items[0].to_uint();
                uint32_t rgb1 = args[1].obj->array_items.back().to_uint();
                self.obj->gfx_fill_color = (rgb0 << 8) | static_cast<uint32_t>(a0 * 255.0);
                self.obj->gfx_fill_color_end = (rgb1 << 8) | static_cast<uint32_t>(a1 * 255.0);
                self.obj->gfx_fill_alpha = a0;
                self.obj->gfx_fill_is_gradient = (args[1].obj->array_items.size() >= 2);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "endFill", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            if (self.obj->gfx_has_fill && self.obj->gfx_path.size() >= 3 && self.obj->gfx_commands.size() < 1024) {
                double minx = self.obj->gfx_path[0].first, maxx = minx;
                double miny = self.obj->gfx_path[0].second, maxy = miny;
                for (const auto &pt : self.obj->gfx_path) {
                    minx = std::min(minx, pt.first); maxx = std::max(maxx, pt.first);
                    miny = std::min(miny, pt.second); maxy = std::max(maxy, pt.second);
                }
                Avm2Object::GfxCommand cmd;
                cmd.kind = Avm2Object::GfxCommand::Polygon;
                cmd.x = minx; cmd.y = miny;
                cmd.w = std::max(1.0, maxx - minx);
                cmd.h = std::max(1.0, maxy - miny);
                cmd.color = self.obj->gfx_fill_color;
                cmd.color_end = self.obj->gfx_fill_color_end;
                cmd.is_gradient = self.obj->gfx_fill_is_gradient;
                cmd.is_radial_gradient = self.obj->gfx_fill_is_radial;
                cmd.alpha = self.obj->gfx_fill_alpha;
                cmd.bitmap_data = self.obj->gfx_fill_bitmap;
                cmd.points = self.obj->gfx_path;
                self.obj->gfx_commands.push_back(std::move(cmd));
            }
            self.obj->gfx_path.clear();
            self.obj->gfx_has_fill = false;
            self.obj->gfx_fill_is_gradient = false;
            self.obj->gfx_fill_is_radial = false;
            self.obj->gfx_fill_bitmap.reset();
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "lineStyle", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            double th = args.empty() ? 0.0 : args[0].to_number();
            uint32_t rgb = args.size() > 1 ? args[1].to_uint() : 0u;
            double a = args.size() > 2 ? std::max(0.0, std::min(1.0, args[2].to_number())) : 1.0;
            self.obj->gfx_has_line = th > 0.0;
            self.obj->gfx_line_thickness = th;
            self.obj->gfx_line_color = (rgb << 8) | static_cast<uint32_t>(a * 255.0);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "moveTo", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2) {
            self.obj->gfx_pen_x = args[0].to_number();
            self.obj->gfx_pen_y = args[1].to_number();
            if (self.obj->gfx_has_fill && self.obj->gfx_path.size() < 256) {
                self.obj->gfx_path.emplace_back(self.obj->gfx_pen_x, self.obj->gfx_pen_y);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "lineTo", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2) {
            double nx = args[0].to_number(), ny = args[1].to_number();
            if (self.obj->gfx_has_fill && self.obj->gfx_path.size() < 256) {
                if (self.obj->gfx_path.empty()) self.obj->gfx_path.emplace_back(self.obj->gfx_pen_x, self.obj->gfx_pen_y);
                self.obj->gfx_path.emplace_back(nx, ny);
            }
            if (self.obj->gfx_has_line && self.obj->gfx_commands.size() < 1024) {
                Avm2Object::GfxCommand cmd;
                cmd.kind = Avm2Object::GfxCommand::Line;
                cmd.x = self.obj->gfx_pen_x;
                cmd.y = self.obj->gfx_pen_y;
                cmd.w = nx;
                cmd.h = ny;
                cmd.thickness = std::max(1.0, self.obj->gfx_line_thickness);
                cmd.color = self.obj->gfx_line_color;
                self.obj->gfx_commands.push_back(cmd);
            }
            self.obj->gfx_pen_x = nx;
            self.obj->gfx_pen_y = ny;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "curveTo", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 4) {
            const double x0 = self.obj->gfx_pen_x, y0 = self.obj->gfx_pen_y;
            const double cx = args[0].to_number(), cy = args[1].to_number();
            const double ax = args[2].to_number(), ay = args[3].to_number();
            constexpr int kSteps = 6;
            double px = x0, py = y0;
            for (int i = 1; i <= kSteps; ++i) {
                const double t = static_cast<double>(i) / kSteps;
                const double mt = 1.0 - t;
                const double nx = mt * mt * x0 + 2.0 * mt * t * cx + t * t * ax;
                const double ny = mt * mt * y0 + 2.0 * mt * t * cy + t * t * ay;
                if (self.obj->gfx_has_fill && self.obj->gfx_path.size() < 1024) {
                    if (self.obj->gfx_path.empty()) self.obj->gfx_path.emplace_back(x0, y0);
                    self.obj->gfx_path.emplace_back(nx, ny);
                }
                if (self.obj->gfx_has_line && self.obj->gfx_commands.size() < 1024) {
                    Avm2Object::GfxCommand cmd;
                    cmd.kind = Avm2Object::GfxCommand::Line;
                    cmd.x = px; cmd.y = py; cmd.w = nx; cmd.h = ny;
                    cmd.thickness = std::max(1.0, self.obj->gfx_line_thickness);
                    cmd.color = self.obj->gfx_line_color;
                    self.obj->gfx_commands.push_back(cmd);
                }
                px = nx; py = ny;
            }
            self.obj->gfx_pen_x = ax;
            self.obj->gfx_pen_y = ay;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "drawPath", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 2 && args[0].obj && args[1].obj &&
            args[0].obj->is_array && args[1].obj->is_array) {
            const auto &cmds = args[0].obj->array_items;
            const auto &data = args[1].obj->array_items;
            size_t di = 0;
            for (const auto &cval : cmds) {
                const int cmd = cval.to_int();
                if (cmd == 1 && di + 1 < data.size()) { // MOVE_TO
                    self.obj->gfx_pen_x = data[di].to_number();
                    self.obj->gfx_pen_y = data[di + 1].to_number();
                    di += 2;
                    if (self.obj->gfx_has_fill && self.obj->gfx_path.size() < 1024)
                        self.obj->gfx_path.emplace_back(self.obj->gfx_pen_x, self.obj->gfx_pen_y);
                } else if ((cmd == 2 || cmd == 4) && di + 1 < data.size()) { // LINE_TO / WIDE_LINE_TO
                    const double nx = data[di].to_number();
                    const double ny = data[di + 1].to_number();
                    di += (cmd == 4 ? 4 : 2);
                    if (self.obj->gfx_has_line && self.obj->gfx_commands.size() < 1024) {
                        Avm2Object::GfxCommand gcmd;
                        gcmd.kind = Avm2Object::GfxCommand::Line;
                        gcmd.x = self.obj->gfx_pen_x; gcmd.y = self.obj->gfx_pen_y;
                        gcmd.w = nx; gcmd.h = ny;
                        gcmd.thickness = std::max(1.0, self.obj->gfx_line_thickness);
                        gcmd.color = self.obj->gfx_line_color;
                        self.obj->gfx_commands.push_back(gcmd);
                    }
                    self.obj->gfx_pen_x = nx; self.obj->gfx_pen_y = ny;
                    if (self.obj->gfx_has_fill && self.obj->gfx_path.size() < 1024)
                        self.obj->gfx_path.emplace_back(nx, ny);
                } else if (cmd == 3 && di + 3 < data.size()) { // CURVE_TO
                    const double x0 = self.obj->gfx_pen_x, y0 = self.obj->gfx_pen_y;
                    const double cx = data[di].to_number(), cy = data[di + 1].to_number();
                    const double ax = data[di + 2].to_number(), ay = data[di + 3].to_number();
                    di += 4;
                    double px = x0, py = y0;
                    for (int i = 1; i <= 4; ++i) {
                        const double t = static_cast<double>(i) / 4.0, mt = 1.0 - t;
                        const double nx = mt * mt * x0 + 2.0 * mt * t * cx + t * t * ax;
                        const double ny = mt * mt * y0 + 2.0 * mt * t * cy + t * t * ay;
                        if (self.obj->gfx_has_line && self.obj->gfx_commands.size() < 1024) {
                            Avm2Object::GfxCommand gcmd;
                            gcmd.kind = Avm2Object::GfxCommand::Line;
                            gcmd.x = px; gcmd.y = py; gcmd.w = nx; gcmd.h = ny;
                            gcmd.thickness = std::max(1.0, self.obj->gfx_line_thickness);
                            gcmd.color = self.obj->gfx_line_color;
                            self.obj->gfx_commands.push_back(gcmd);
                        }
                        px = nx; py = ny;
                    }
                    self.obj->gfx_pen_x = ax; self.obj->gfx_pen_y = ay;
                }
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "copyFrom", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            self.obj->gfx_commands = args[0].obj->gfx_commands;
            self.obj->gfx_has_fill = args[0].obj->gfx_has_fill;
            self.obj->gfx_fill_color = args[0].obj->gfx_fill_color;
            self.obj->gfx_fill_alpha = args[0].obj->gfx_fill_alpha;
            self.obj->gfx_has_line = args[0].obj->gfx_has_line;
            self.obj->gfx_line_color = args[0].obj->gfx_line_color;
            self.obj->gfx_line_thickness = args[0].obj->gfx_line_thickness;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "beginBitmapFill", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->gfx_has_fill = true;
            self.obj->gfx_fill_is_gradient = false;
            self.obj->gfx_fill_bitmap = (!args.empty() && args[0].obj && args[0].obj->is_bitmap_data)
                ? args[0].obj : nullptr;
            self.obj->gfx_path.clear();
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "drawRect", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 4 && self.obj->gfx_commands.size() < 1024) {
            Avm2Object::GfxCommand cmd;
            cmd.kind = Avm2Object::GfxCommand::Rect;
            cmd.x = args[0].to_number();
            cmd.y = args[1].to_number();
            cmd.w = args[2].to_number();
            cmd.h = args[3].to_number();
            cmd.color = self.obj->gfx_has_fill ? self.obj->gfx_fill_color : self.obj->gfx_line_color;
            cmd.color_end = self.obj->gfx_has_fill ? self.obj->gfx_fill_color_end : self.obj->gfx_line_color;
            cmd.is_gradient = self.obj->gfx_has_fill && self.obj->gfx_fill_is_gradient;
            cmd.is_radial_gradient = self.obj->gfx_has_fill && self.obj->gfx_fill_is_radial;
            cmd.alpha = self.obj->gfx_fill_alpha;
            cmd.bitmap_data = self.obj->gfx_has_fill ? self.obj->gfx_fill_bitmap : nullptr;
            self.obj->gfx_commands.push_back(std::move(cmd));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "drawRoundRect", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 4 && self.obj->gfx_commands.size() < 1024) {
            Avm2Object::GfxCommand cmd;
            cmd.kind = Avm2Object::GfxCommand::Rect;
            cmd.x = args[0].to_number();
            cmd.y = args[1].to_number();
            cmd.w = args[2].to_number();
            cmd.h = args[3].to_number();
            cmd.color = self.obj->gfx_has_fill ? self.obj->gfx_fill_color : self.obj->gfx_line_color;
            cmd.alpha = self.obj->gfx_fill_alpha;
            self.obj->gfx_commands.push_back(cmd);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "drawCircle", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 3 && self.obj->gfx_commands.size() < 1024) {
            double r = args[2].to_number();
            Avm2Object::GfxCommand cmd;
            cmd.kind = Avm2Object::GfxCommand::Circle;
            cmd.x = args[0].to_number() - r;
            cmd.y = args[1].to_number() - r;
            cmd.w = r * 2.0;
            cmd.h = r * 2.0;
            cmd.color = self.obj->gfx_has_fill ? self.obj->gfx_fill_color : self.obj->gfx_line_color;
            cmd.alpha = self.obj->gfx_fill_alpha;
            self.obj->gfx_commands.push_back(cmd);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(gfx_cls, "drawEllipse", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 4 && self.obj->gfx_commands.size() < 1024) {
            Avm2Object::GfxCommand cmd;
            cmd.kind = Avm2Object::GfxCommand::Circle;
            cmd.x = args[0].to_number();
            cmd.y = args[1].to_number();
            cmd.w = args[2].to_number();
            cmd.h = args[3].to_number();
            cmd.color = self.obj->gfx_has_fill ? self.obj->gfx_fill_color : self.obj->gfx_line_color;
            cmd.alpha = self.obj->gfx_fill_alpha;
            self.obj->gfx_commands.push_back(cmd);
        }
        return Avm2Value::make_undefined();
    });
    auto bmp_cls = vm.register_native_class("flash.display", "Bitmap", disp_cls);
    bmp_cls->is_display_class = true;
    bmp_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->is_display_object = true;
            if (!args.empty() && args[0].obj && args[0].obj->is_bitmap_data) {
                self.obj->props["bitmapData"] = args[0];
                self.obj->width = static_cast<double>(args[0].obj->bd_width);
                self.obj->height = static_cast<double>(args[0].obj->bd_height);
            } else {
                self.obj->props["bitmapData"] = Avm2Value::make_null();
            }
        }
        return self;
    };
    auto bd_cls = vm.register_native_class("flash.display", "BitmapData", obj_cls);
    bd_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            uint32_t w = args.size() > 0 ? static_cast<uint32_t>(std::max<int32_t>(0, args[0].to_int())) : 1;
            uint32_t h = args.size() > 1 ? static_cast<uint32_t>(std::max<int32_t>(0, args[1].to_int())) : 1;
            bool trans = args.size() > 2 ? args[2].to_bool() : true;
            uint32_t fill = args.size() > 3 ? args[3].to_uint() : 0xFFFFFFFFu;
            if (!trans) fill |= 0xFF000000u;
            self.obj->is_bitmap_data = true;
            self.obj->bd_width = std::min<uint32_t>(w, 2048);
            self.obj->bd_height = std::min<uint32_t>(h, 2048);
            self.obj->bd_transparent = trans;
            self.obj->bd_pixels.assign(static_cast<size_t>(self.obj->bd_width) * self.obj->bd_height, fill);
        }
        return self;
    };
    vm.add_native_getter(bd_cls, "width", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(s.obj ? static_cast<int32_t>(s.obj->bd_width) : 0);
    });
    vm.add_native_getter(bd_cls, "height", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(s.obj ? static_cast<int32_t>(s.obj->bd_height) : 0);
    });
    vm.add_native_getter(bd_cls, "transparent", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(s.obj ? s.obj->bd_transparent : true);
    });
    vm.add_native_getter(bd_cls, "rect", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        double w = s.obj ? static_cast<double>(s.obj->bd_width) : 0.0;
        double h = s.obj ? static_cast<double>(s.obj->bd_height) : 0.0;
        return v.construct_class(v.find_class("flash.geom.Rectangle"), {
            Avm2Value::make_number(0), Avm2Value::make_number(0),
            Avm2Value::make_number(w), Avm2Value::make_number(h)
        });
    });
    vm.add_native_method(bd_cls, "getPixel", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 2) {
            int32_t x = a[0].to_int(), y = a[1].to_int();
            if (x >= 0 && y >= 0 && static_cast<uint32_t>(x) < s.obj->bd_width && static_cast<uint32_t>(y) < s.obj->bd_height) {
                return Avm2Value::make_uint(s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)] & 0x00FFFFFFu);
            }
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(bd_cls, "getPixel32", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 2) {
            int32_t x = a[0].to_int(), y = a[1].to_int();
            if (x >= 0 && y >= 0 && static_cast<uint32_t>(x) < s.obj->bd_width && static_cast<uint32_t>(y) < s.obj->bd_height) {
                return Avm2Value::make_uint(s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)]);
            }
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(bd_cls, "setPixel", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 3) {
            int32_t x = a[0].to_int(), y = a[1].to_int();
            if (x >= 0 && y >= 0 && static_cast<uint32_t>(x) < s.obj->bd_width && static_cast<uint32_t>(y) < s.obj->bd_height) {
                size_t idx = static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x);
                uint32_t alpha = s.obj->bd_transparent ? (s.obj->bd_pixels[idx] & 0xFF000000u) : 0xFF000000u;
                s.obj->bd_pixels[idx] = alpha | (a[2].to_uint() & 0x00FFFFFFu);
                s.obj->bd_version++;
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "setPixel32", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 3) {
            int32_t x = a[0].to_int(), y = a[1].to_int();
            if (x >= 0 && y >= 0 && static_cast<uint32_t>(x) < s.obj->bd_width && static_cast<uint32_t>(y) < s.obj->bd_height) {
                uint32_t c = a[2].to_uint();
                if (!s.obj->bd_transparent) c |= 0xFF000000u;
                s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)] = c;
                s.obj->bd_version++;
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "fillRect", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 2) {
            int32_t rx = v.get_property(a[0], "x").to_int();
            int32_t ry = v.get_property(a[0], "y").to_int();
            int32_t rw = v.get_property(a[0], "width").to_int();
            int32_t rh = v.get_property(a[0], "height").to_int();
            uint32_t c = a[1].to_uint();
            if (!s.obj->bd_transparent) c |= 0xFF000000u;
            int32_t x0 = std::max<int32_t>(0, rx), y0 = std::max<int32_t>(0, ry);
            int32_t x1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_width), rx + rw);
            int32_t y1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_height), ry + rh);
            for (int32_t y = y0; y < y1; ++y) {
                for (int32_t x = x0; x < x1; ++x) {
                    s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)] = c;
                }
            }
            s.obj->bd_version++;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "dispose", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &) {
        if (s.obj && s.obj->is_bitmap_data) {
            s.obj->bd_pixels.clear();
            s.obj->bd_width = 0;
            s.obj->bd_height = 0;
            s.obj->bd_version++;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "draw", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.empty() || !a[0].obj) return Avm2Value::make_undefined();
        auto src = a[0].obj;
        int32_t tx = 0, ty = 0;
        if (a.size() >= 2 && a[1].obj) {
            tx = v.get_property(a[1], "tx").to_int();
            ty = v.get_property(a[1], "ty").to_int();
        }
        if (src->is_bitmap_data) {
            for (uint32_t y = 0; y < src->bd_height; ++y) {
                int32_t dy = static_cast<int32_t>(y) + ty;
                if (dy < 0 || static_cast<uint32_t>(dy) >= s.obj->bd_height) continue;
                for (uint32_t x = 0; x < src->bd_width; ++x) {
                    int32_t dx = static_cast<int32_t>(x) + tx;
                    if (dx < 0 || static_cast<uint32_t>(dx) >= s.obj->bd_width) continue;
                    s.obj->bd_pixels[static_cast<size_t>(dy) * s.obj->bd_width + static_cast<size_t>(dx)] =
                        src->bd_pixels[static_cast<size_t>(y) * src->bd_width + static_cast<size_t>(x)];
                }
            }
            s.obj->bd_version++;
        } else {
            auto git = src->props.find("__graphics");
            const auto *cmds = (git != src->props.end() && git->second.obj) ? &git->second.obj->gfx_commands : &src->gfx_commands;
            for (const auto &g : *cmds) {
                if (g.kind == Avm2Object::GfxCommand::Rect || g.kind == Avm2Object::GfxCommand::Circle) {
                    int32_t x0 = std::max<int32_t>(0, tx + static_cast<int32_t>(g.x));
                    int32_t y0 = std::max<int32_t>(0, ty + static_cast<int32_t>(g.y));
                    int32_t x1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_width), tx + static_cast<int32_t>(g.x + g.w));
                    int32_t y1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_height), ty + static_cast<int32_t>(g.y + g.h));
                    uint32_t argb = ((g.color & 0xFFu) << 24) | ((g.color >> 8) & 0x00FFFFFFu);
                    for (int32_t y = y0; y < y1; ++y) {
                        for (int32_t x = x0; x < x1; ++x) {
                            s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)] = argb;
                        }
                    }
                }
            }
            s.obj->bd_version++;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "copyPixels", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (s.obj && s.obj->is_bitmap_data && a.size() >= 3 && a[0].obj && a[0].obj->is_bitmap_data) {
            const auto &src = *a[0].obj;
            int32_t sx = v.get_property(a[1], "x").to_int();
            int32_t sy = v.get_property(a[1], "y").to_int();
            int32_t sw = v.get_property(a[1], "width").to_int();
            int32_t sh = v.get_property(a[1], "height").to_int();
            int32_t dx = v.get_property(a[2], "x").to_int();
            int32_t dy = v.get_property(a[2], "y").to_int();
            for (int32_t row = 0; row < sh; ++row) {
                int32_t y_s = sy + row, y_d = dy + row;
                if (y_s < 0 || y_d < 0 || static_cast<uint32_t>(y_s) >= src.bd_height || static_cast<uint32_t>(y_d) >= s.obj->bd_height) continue;
                for (int32_t col = 0; col < sw; ++col) {
                    int32_t x_s = sx + col, x_d = dx + col;
                    if (x_s < 0 || x_d < 0 || static_cast<uint32_t>(x_s) >= src.bd_width || static_cast<uint32_t>(x_d) >= s.obj->bd_width) continue;
                    s.obj->bd_pixels[static_cast<size_t>(y_d) * s.obj->bd_width + static_cast<size_t>(x_d)] =
                        src.bd_pixels[static_cast<size_t>(y_s) * src.bd_width + static_cast<size_t>(x_s)];
                }
            }
            s.obj->bd_version++;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "clone", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        if (!s.obj || !s.obj->is_bitmap_data) return Avm2Value::make_null();
        auto copy = v.create_object(v.find_class("flash.display.BitmapData"));
        copy->is_bitmap_data = true;
        copy->bd_width = s.obj->bd_width;
        copy->bd_height = s.obj->bd_height;
        copy->bd_transparent = s.obj->bd_transparent;
        copy->bd_pixels = s.obj->bd_pixels;
        return Avm2Value::make_object(copy);
    });
    vm.add_native_method(bd_cls, "applyFilter", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || !self.obj->is_bitmap_data || args.size() < 4) return Avm2Value::make_undefined();
        auto src_obj = args[0].obj;
        if (!src_obj || !src_obj->is_bitmap_data) return Avm2Value::make_undefined();
        int32_t sx0 = args[1].obj ? v.get_property(args[1], "x").to_int() : 0;
        int32_t sy0 = args[1].obj ? v.get_property(args[1], "y").to_int() : 0;
        int32_t rw  = args[1].obj ? v.get_property(args[1], "width").to_int() : static_cast<int32_t>(src_obj->bd_width);
        int32_t rh  = args[1].obj ? v.get_property(args[1], "height").to_int() : static_cast<int32_t>(src_obj->bd_height);
        int32_t dx0 = args[2].obj ? v.get_property(args[2], "x").to_int() : 0;
        int32_t dy0 = args[2].obj ? v.get_property(args[2], "y").to_int() : 0;
        auto filter_obj = args[3].obj;
        if (!filter_obj || !filter_obj->cls) return Avm2Value::make_undefined();
        const std::string &fname = filter_obj->cls->name;
        if (fname == "BlurFilter") {
            double bx = v.get_property(args[3], "blurX").to_number();
            double by = v.get_property(args[3], "blurY").to_number();
            int32_t q = v.get_property(args[3], "quality").to_int();
            f3d_as3::filter_blur(self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                                 src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                                 sx0, sy0, rw, rh, dx0, dy0, bx, by, q);
            self.obj->bd_version++;
        } else if (fname == "ColorMatrixFilter") {
            double m[20] = {1,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,1,0};
            Avm2Value mv = v.get_property(args[3], "matrix");
            if (mv.obj && mv.obj->is_array) {
                for (size_t i = 0; i < 20 && i < mv.obj->array_items.size(); ++i) {
                    m[i] = mv.obj->array_items[i].to_number();
                }
            }
            f3d_as3::filter_color_matrix(self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                                         src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                                         sx0, sy0, rw, rh, dx0, dy0, m);
            self.obj->bd_version++;
        } else if (fname == "GlowFilter" || fname == "DropShadowFilter") {
            uint32_t color = v.get_property(args[3], "color").to_uint();
            double alpha = v.get_property(args[3], "alpha").to_number();
            double strength = v.get_property(args[3], "strength").to_number();
            double bx = v.get_property(args[3], "blurX").to_number();
            double by = v.get_property(args[3], "blurY").to_number();
            int32_t q = v.get_property(args[3], "quality").to_int();
            bool hide_obj = (fname == "DropShadowFilter") ? v.get_property(args[3], "hideObject").to_bool() : false;
            int32_t ox = 0, oy = 0;
            if (fname == "DropShadowFilter") {
                double dist = v.get_property(args[3], "distance").to_number();
                double rad = v.get_property(args[3], "angle").to_number() * (3.14159265358979323846 / 180.0);
                ox = static_cast<int32_t>(std::round(std::cos(rad) * dist));
                oy = static_cast<int32_t>(std::round(std::sin(rad) * dist));
            }
            f3d_as3::filter_glow_or_shadow(self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                                           src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                                           sx0, sy0, rw, rh, dx0, dy0,
                                           color, alpha, strength, bx, by, q, ox, oy, hide_obj);
            self.obj->bd_version++;
        } else if (fname == "DisplacementMapFilter") {
            Avm2Value map_val = v.get_property(args[3], "mapBitmap");
            if (map_val.obj && map_val.obj->is_bitmap_data) {
                Avm2Value mp = v.get_property(args[3], "mapPoint");
                int32_t mx = mp.obj ? v.get_property(mp, "x").to_int() : 0;
                int32_t my = mp.obj ? v.get_property(mp, "y").to_int() : 0;
                uint32_t cx = v.get_property(args[3], "componentX").to_uint();
                uint32_t cy = v.get_property(args[3], "componentY").to_uint();
                double sx = v.get_property(args[3], "scaleX").to_number();
                double sy = v.get_property(args[3], "scaleY").to_number();
                std::string mode_str = v.get_property(args[3], "mode").to_string();
                int mode = 1; // wrap default
                if (mode_str == "clamp") mode = 0;
                else if (mode_str == "ignore") mode = 2;
                else if (mode_str == "color") mode = 3;
                uint32_t col = v.get_property(args[3], "color").to_uint();
                double alpha = v.get_property(args[3], "alpha").to_number();
                f3d_as3::filter_displacement_map(
                    self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                    src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                    sx0, sy0, rw, rh, dx0, dy0,
                    map_val.obj->bd_pixels, map_val.obj->bd_width, map_val.obj->bd_height,
                    mx, my, cx, cy, sx, sy, mode, col, alpha);
                self.obj->bd_version++;
            }
        } else if (fname == "ConvolutionFilter") {
            int32_t mat_x = static_cast<int32_t>(v.get_property(args[3], "matrixX").to_number());
            int32_t mat_y = static_cast<int32_t>(v.get_property(args[3], "matrixY").to_number());
            Avm2Value mv = v.get_property(args[3], "matrix");
            std::vector<double> mat;
            if (mv.obj && mv.obj->is_array) {
                mat.reserve(mv.obj->array_items.size());
                for (const auto &item : mv.obj->array_items) mat.push_back(item.to_number());
            }
            double divisor = v.get_property(args[3], "divisor").to_number();
            double bias = v.get_property(args[3], "bias").to_number();
            bool preserve_alpha = v.get_property(args[3], "preserveAlpha").to_bool();
            bool clamp_edges = v.get_property(args[3], "clamp").to_bool();
            uint32_t col = v.get_property(args[3], "color").to_uint();
            double alpha = v.get_property(args[3], "alpha").to_number();
            f3d_as3::filter_convolution(
                self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                sx0, sy0, rw, rh, dx0, dy0,
                mat_x, mat_y, mat, divisor, bias, preserve_alpha, clamp_edges, col, alpha);
            self.obj->bd_version++;
        } else if (fname == "BevelFilter") {
            double dist = v.get_property(args[3], "distance").to_number();
            double rad = v.get_property(args[3], "angle").to_number() * (3.14159265358979323846 / 180.0);
            int32_t ox = static_cast<int32_t>(std::round(std::cos(rad) * dist));
            int32_t oy = static_cast<int32_t>(std::round(std::sin(rad) * dist));
            uint32_t hi_col = v.get_property(args[3], "highlightColor").to_uint();
            double hi_alpha = v.get_property(args[3], "highlightAlpha").to_number();
            uint32_t sh_col = v.get_property(args[3], "shadowColor").to_uint();
            double sh_alpha = v.get_property(args[3], "shadowAlpha").to_number();
            double bx = v.get_property(args[3], "blurX").to_number();
            double by = v.get_property(args[3], "blurY").to_number();
            double strength = v.get_property(args[3], "strength").to_number();
            int32_t q = v.get_property(args[3], "quality").to_int();
            bool knockout = v.get_property(args[3], "knockout").to_bool();
            f3d_as3::filter_bevel(
                self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                sx0, sy0, rw, rh, dx0, dy0,
                hi_col, hi_alpha, sh_col, sh_alpha,
                bx, by, strength, q, ox, oy, knockout);
            self.obj->bd_version++;
        } else if (fname == "GradientGlowFilter" || fname == "GradientBevelFilter") {
            double dist = v.get_property(args[3], "distance").to_number();
            double rad = v.get_property(args[3], "angle").to_number() * (3.14159265358979323846 / 180.0);
            int32_t ox = static_cast<int32_t>(std::round(std::cos(rad) * dist));
            int32_t oy = static_cast<int32_t>(std::round(std::sin(rad) * dist));
            double bx = v.get_property(args[3], "blurX").to_number();
            double by = v.get_property(args[3], "blurY").to_number();
            double strength = v.get_property(args[3], "strength").to_number();
            int32_t q = v.get_property(args[3], "quality").to_int();
            bool knockout = v.get_property(args[3], "knockout").to_bool();
            std::vector<uint32_t> colors;
            std::vector<double> alphas, ratios;
            Avm2Value cv = v.get_property(args[3], "colors");
            Avm2Value av = v.get_property(args[3], "alphas");
            Avm2Value rv = v.get_property(args[3], "ratios");
            if (cv.obj && cv.obj->is_array)
                for (const auto &it : cv.obj->array_items) colors.push_back(it.to_uint());
            if (av.obj && av.obj->is_array)
                for (const auto &it : av.obj->array_items) alphas.push_back(it.to_number());
            if (rv.obj && rv.obj->is_array)
                for (const auto &it : rv.obj->array_items) ratios.push_back(it.to_number());
            f3d_as3::GradientRamp ramp;
            ramp.build(colors, alphas, ratios, f3d_as3::GradientSpread::Pad, false);
            f3d_as3::filter_gradient_effect(
                self.obj->bd_pixels, self.obj->bd_width, self.obj->bd_height,
                src_obj->bd_pixels, src_obj->bd_width, src_obj->bd_height,
                sx0, sy0, rw, rh, dx0, dy0,
                ramp.lut.data(), bx, by, strength, q, ox, oy, knockout);
            self.obj->bd_version++;
        } else {
            v.record_compat("AVM2.BitmapData.applyFilter:" + fname);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "colorTransform", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 2) return Avm2Value::make_undefined();
        int32_t rx = v.get_property(a[0], "x").to_int();
        int32_t ry = v.get_property(a[0], "y").to_int();
        int32_t rw = v.get_property(a[0], "width").to_int();
        int32_t rh = v.get_property(a[0], "height").to_int();
        auto num_or = [&](const char *prop, double def) {
            Avm2Value val = v.get_property(a[1], prop);
            return val.is_null_or_undefined() ? def : val.to_number();
        };
        double am = num_or("alphaMultiplier", 1.0), ao = num_or("alphaOffset", 0.0);
        double rm = num_or("redMultiplier", 1.0), ro = num_or("redOffset", 0.0);
        double gm = num_or("greenMultiplier", 1.0), go = num_or("greenOffset", 0.0);
        double bm = num_or("blueMultiplier", 1.0), bo = num_or("blueOffset", 0.0);
        int32_t x0 = std::max<int32_t>(0, rx), y0 = std::max<int32_t>(0, ry);
        int32_t x1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_width), rx + rw);
        int32_t y1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_height), ry + rh);
        auto clamp8 = [](double x) -> uint32_t {
            if (x <= 0.0) return 0u;
            if (x >= 255.0) return 255u;
            return static_cast<uint32_t>(x + 0.5);
        };
        for (int32_t y = y0; y < y1; ++y) {
            for (int32_t x = x0; x < x1; ++x) {
                size_t idx = static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x);
                uint32_t px = s.obj->bd_pixels[idx];
                uint32_t ca = s.obj->bd_transparent ? clamp8(((px >> 24) & 0xFFu) * am + ao) : 255u;
                uint32_t cr = clamp8(((px >> 16) & 0xFFu) * rm + ro);
                uint32_t cg = clamp8(((px >> 8) & 0xFFu) * gm + go);
                uint32_t cb = clamp8((px & 0xFFu) * bm + bo);
                s.obj->bd_pixels[idx] = (ca << 24) | (cr << 16) | (cg << 8) | cb;
            }
        }
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "floodFill", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 3) return Avm2Value::make_undefined();
        int32_t sx = a[0].to_int(), sy = a[1].to_int();
        if (sx < 0 || sy < 0 || static_cast<uint32_t>(sx) >= s.obj->bd_width || static_cast<uint32_t>(sy) >= s.obj->bd_height)
            return Avm2Value::make_undefined();
        uint32_t fill = a[2].to_uint();
        if (!s.obj->bd_transparent) fill |= 0xFF000000u;
        uint32_t target = s.obj->bd_pixels[static_cast<size_t>(sy) * s.obj->bd_width + static_cast<size_t>(sx)];
        if (target == fill) return Avm2Value::make_undefined();
        std::vector<std::pair<int32_t, int32_t>> stack;
        stack.emplace_back(sx, sy);
        const int32_t w = static_cast<int32_t>(s.obj->bd_width);
        const int32_t h = static_cast<int32_t>(s.obj->bd_height);
        size_t visited = 0;
        const size_t max_visited = static_cast<size_t>(w) * static_cast<size_t>(h);
        while (!stack.empty() && visited < max_visited) {
            auto [cx, cy] = stack.back();
            stack.pop_back();
            if (cx < 0 || cy < 0 || cx >= w || cy >= h) continue;
            size_t idx = static_cast<size_t>(cy) * s.obj->bd_width + static_cast<size_t>(cx);
            if (s.obj->bd_pixels[idx] != target) continue;
            s.obj->bd_pixels[idx] = fill;
            ++visited;
            stack.emplace_back(cx + 1, cy);
            stack.emplace_back(cx - 1, cy);
            stack.emplace_back(cx, cy + 1);
            stack.emplace_back(cx, cy - 1);
        }
        if (visited > 0) s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "getColorBoundsRect", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 2) {
            return v.construct_class(v.find_class("flash.geom.Rectangle"), {
                Avm2Value::make_number(0), Avm2Value::make_number(0),
                Avm2Value::make_number(0), Avm2Value::make_number(0)
            });
        }
        uint32_t mask = a[0].to_uint();
        uint32_t color = a[1].to_uint() & mask;
        bool find_color = a.size() < 3 || a[2].to_bool();
        int32_t min_x = static_cast<int32_t>(s.obj->bd_width), max_x = -1;
        int32_t min_y = static_cast<int32_t>(s.obj->bd_height), max_y = -1;
        for (uint32_t y = 0; y < s.obj->bd_height; ++y) {
            for (uint32_t x = 0; x < s.obj->bd_width; ++x) {
                bool match = ((s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + x] & mask) == color);
                if (match == find_color) {
                    if (static_cast<int32_t>(x) < min_x) min_x = static_cast<int32_t>(x);
                    if (static_cast<int32_t>(x) > max_x) max_x = static_cast<int32_t>(x);
                    if (static_cast<int32_t>(y) < min_y) min_y = static_cast<int32_t>(y);
                    if (static_cast<int32_t>(y) > max_y) max_y = static_cast<int32_t>(y);
                }
            }
        }
        if (max_x < min_x || max_y < min_y) {
            return v.construct_class(v.find_class("flash.geom.Rectangle"), {
                Avm2Value::make_number(0), Avm2Value::make_number(0),
                Avm2Value::make_number(0), Avm2Value::make_number(0)
            });
        }
        return v.construct_class(v.find_class("flash.geom.Rectangle"), {
            Avm2Value::make_number(min_x), Avm2Value::make_number(min_y),
            Avm2Value::make_number(max_x - min_x + 1), Avm2Value::make_number(max_y - min_y + 1)
        });
    });
    vm.add_native_method(bd_cls, "hitTest", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 3) return Avm2Value::make_bool(false);
        int32_t fx = v.get_property(a[0], "x").to_int();
        int32_t fy = v.get_property(a[0], "y").to_int();
        uint32_t fa = a[1].to_uint() & 0xFFu;
        if (!a[2].obj) return Avm2Value::make_bool(false);
        if (a[2].obj->is_bitmap_data) {
            const auto &other = *a[2].obj;
            int32_t ox = a.size() > 3 ? v.get_property(a[3], "x").to_int() : 0;
            int32_t oy = a.size() > 3 ? v.get_property(a[3], "y").to_int() : 0;
            uint32_t oa = a.size() > 4 ? (a[4].to_uint() & 0xFFu) : 1u;
            int32_t x0 = std::max(fx, ox), y0 = std::max(fy, oy);
            int32_t x1 = std::min(fx + static_cast<int32_t>(s.obj->bd_width), ox + static_cast<int32_t>(other.bd_width));
            int32_t y1 = std::min(fy + static_cast<int32_t>(s.obj->bd_height), oy + static_cast<int32_t>(other.bd_height));
            for (int32_t y = y0; y < y1; ++y) {
                for (int32_t x = x0; x < x1; ++x) {
                    uint32_t p1 = s.obj->bd_pixels[static_cast<size_t>(y - fy) * s.obj->bd_width + static_cast<size_t>(x - fx)];
                    uint32_t p2 = other.bd_pixels[static_cast<size_t>(y - oy) * other.bd_width + static_cast<size_t>(x - ox)];
                    if (((p1 >> 24) & 0xFFu) >= fa && ((p2 >> 24) & 0xFFu) >= oa) {
                        return Avm2Value::make_bool(true);
                    }
                }
            }
            return Avm2Value::make_bool(false);
        }
        // Rectangle / Point fallback
        int32_t rx = v.get_property(a[2], "x").to_int() - fx;
        int32_t ry = v.get_property(a[2], "y").to_int() - fy;
        int32_t rw = std::max<int32_t>(1, v.get_property(a[2], "width").to_int());
        int32_t rh = std::max<int32_t>(1, v.get_property(a[2], "height").to_int());
        int32_t x0 = std::max<int32_t>(0, rx), y0 = std::max<int32_t>(0, ry);
        int32_t x1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_width), rx + rw);
        int32_t y1 = std::min<int32_t>(static_cast<int32_t>(s.obj->bd_height), ry + rh);
        for (int32_t y = y0; y < y1; ++y) {
            for (int32_t x = x0; x < x1; ++x) {
                uint32_t p = s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + static_cast<size_t>(x)];
                if (((p >> 24) & 0xFFu) >= fa) return Avm2Value::make_bool(true);
            }
        }
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(bd_cls, "lock", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "unlock", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "perlinNoise", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 4) return Avm2Value::make_undefined();
        double base_x = a[0].to_number();
        double base_y = a[1].to_number();
        uint32_t octaves = std::max<uint32_t>(1u, a[2].to_uint());
        int32_t seed = a[3].to_int();
        bool stitch = a.size() > 4 && a[4].to_bool();
        bool fractal = a.size() > 5 && a[5].to_bool();
        uint32_t channels = a.size() > 6 ? a[6].to_uint() : 7u;
        bool gray = a.size() > 7 && a[7].to_bool();
        std::vector<std::pair<double, double>> offsets;
        if (a.size() > 8 && a[8].obj && a[8].obj->is_array) {
            for (const auto &pt : a[8].obj->array_items) {
                if (pt.obj) {
                    offsets.emplace_back(v.get_property(pt, "x").to_number(),
                                         v.get_property(pt, "y").to_number());
                }
            }
        }
        f3d_as3::perlin_noise(s.obj->bd_pixels, s.obj->bd_width, s.obj->bd_height,
                              s.obj->bd_transparent, base_x, base_y, octaves, seed,
                              stitch, fractal, channels, gray, offsets);
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "noise", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.empty()) return Avm2Value::make_undefined();
        int32_t seed = a[0].to_int();
        uint8_t low = static_cast<uint8_t>(std::max<int32_t>(0, std::min<int32_t>(255, a.size() > 1 ? a[1].to_int() : 0)));
        uint8_t high = static_cast<uint8_t>(std::max<int32_t>(0, std::min<int32_t>(255, a.size() > 2 ? a[2].to_int() : 255)));
        uint32_t channels = a.size() > 3 ? a[3].to_uint() : 7u;
        bool gray = a.size() > 4 && a[4].to_bool();
        f3d_as3::bitmap_noise(s.obj->bd_pixels, s.obj->bd_width, s.obj->bd_height,
                              s.obj->bd_transparent, seed, low, high, channels, gray);
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "scroll", [](Avm2VM &, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 2) return Avm2Value::make_undefined();
        int32_t dx = a[0].to_int(), dy = a[1].to_int();
        if (dx == 0 && dy == 0) return Avm2Value::make_undefined();
        const int32_t w = static_cast<int32_t>(s.obj->bd_width);
        const int32_t h = static_cast<int32_t>(s.obj->bd_height);
        std::vector<uint32_t> copy = s.obj->bd_pixels;
        for (int32_t y = 0; y < h; ++y) {
            int32_t sy = y - dy;
            if (sy < 0 || sy >= h) continue;
            for (int32_t x = 0; x < w; ++x) {
                int32_t sx = x - dx;
                if (sx < 0 || sx >= w) continue;
                s.obj->bd_pixels[static_cast<size_t>(y) * w + x] = copy[static_cast<size_t>(sy) * w + sx];
            }
        }
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "merge", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 7 || !a[0].obj || !a[0].obj->is_bitmap_data)
            return Avm2Value::make_undefined();
        auto src = a[0].obj;
        int32_t sx0 = a[1].obj ? v.get_property(a[1], "x").to_int() : 0;
        int32_t sy0 = a[1].obj ? v.get_property(a[1], "y").to_int() : 0;
        int32_t rw = a[1].obj ? v.get_property(a[1], "width").to_int() : static_cast<int32_t>(src->bd_width);
        int32_t rh = a[1].obj ? v.get_property(a[1], "height").to_int() : static_cast<int32_t>(src->bd_height);
        int32_t dx0 = a[2].obj ? v.get_property(a[2], "x").to_int() : 0;
        int32_t dy0 = a[2].obj ? v.get_property(a[2], "y").to_int() : 0;
        uint32_t rm = std::min<uint32_t>(256u, a[3].to_uint());
        uint32_t gm = std::min<uint32_t>(256u, a[4].to_uint());
        uint32_t bm = std::min<uint32_t>(256u, a[5].to_uint());
        uint32_t am = std::min<uint32_t>(256u, a[6].to_uint());
        for (int32_t y = 0; y < rh; ++y) {
            int32_t sy = sy0 + y, dy = dy0 + y;
            if (sy < 0 || sy >= static_cast<int32_t>(src->bd_height) || dy < 0 || dy >= static_cast<int32_t>(s.obj->bd_height)) continue;
            for (int32_t x = 0; x < rw; ++x) {
                int32_t sx = sx0 + x, dx = dx0 + x;
                if (sx < 0 || sx >= static_cast<int32_t>(src->bd_width) || dx < 0 || dx >= static_cast<int32_t>(s.obj->bd_width)) continue;
                uint32_t sp = src->bd_pixels[static_cast<size_t>(sy) * src->bd_width + sx];
                uint32_t dp = s.obj->bd_pixels[static_cast<size_t>(dy) * s.obj->bd_width + dx];
                uint32_t oa = ((((sp >> 24) & 0xFFu) * am) + (((dp >> 24) & 0xFFu) * (256u - am))) >> 8;
                uint32_t or_ = ((((sp >> 16) & 0xFFu) * rm) + (((dp >> 16) & 0xFFu) * (256u - rm))) >> 8;
                uint32_t og = ((((sp >> 8) & 0xFFu) * gm) + (((dp >> 8) & 0xFFu) * (256u - gm))) >> 8;
                uint32_t ob = (((sp & 0xFFu) * bm) + ((dp & 0xFFu) * (256u - bm))) >> 8;
                if (!s.obj->bd_transparent) oa = 255u;
                s.obj->bd_pixels[static_cast<size_t>(dy) * s.obj->bd_width + dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
            }
        }
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(bd_cls, "threshold", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 5 || !a[0].obj || !a[0].obj->is_bitmap_data)
            return Avm2Value::make_uint(0);
        auto src = a[0].obj;
        int32_t sx0 = a[1].obj ? v.get_property(a[1], "x").to_int() : 0;
        int32_t sy0 = a[1].obj ? v.get_property(a[1], "y").to_int() : 0;
        int32_t rw = a[1].obj ? v.get_property(a[1], "width").to_int() : static_cast<int32_t>(src->bd_width);
        int32_t rh = a[1].obj ? v.get_property(a[1], "height").to_int() : static_cast<int32_t>(src->bd_height);
        int32_t dx0 = a[2].obj ? v.get_property(a[2], "x").to_int() : 0;
        int32_t dy0 = a[2].obj ? v.get_property(a[2], "y").to_int() : 0;
        std::string op = a[3].to_string();
        uint32_t thresh = a[4].to_uint();
        uint32_t color = a.size() > 5 ? a[5].to_uint() : 0u;
        uint32_t mask = a.size() > 6 ? a[6].to_uint() : 0xFFFFFFFFu;
        bool copy_src = a.size() > 7 && a[7].to_bool();
        if (!s.obj->bd_transparent) color |= 0xFF000000u;
        uint32_t masked_t = thresh & mask;
        uint32_t hits = 0u;
        for (int32_t y = 0; y < rh; ++y) {
            int32_t sy = sy0 + y, dy = dy0 + y;
            if (sy < 0 || sy >= static_cast<int32_t>(src->bd_height) || dy < 0 || dy >= static_cast<int32_t>(s.obj->bd_height)) continue;
            for (int32_t x = 0; x < rw; ++x) {
                int32_t sx = sx0 + x, dx = dx0 + x;
                if (sx < 0 || sx >= static_cast<int32_t>(src->bd_width) || dx < 0 || dx >= static_cast<int32_t>(s.obj->bd_width)) continue;
                uint32_t sp = src->bd_pixels[static_cast<size_t>(sy) * src->bd_width + sx];
                uint32_t sv = sp & mask;
                bool match = false;
                if (op == "==") match = (sv == masked_t);
                else if (op == "!=") match = (sv != masked_t);
                else if (op == "<") match = (sv < masked_t);
                else if (op == "<=") match = (sv <= masked_t);
                else if (op == ">") match = (sv > masked_t);
                else if (op == ">=") match = (sv >= masked_t);
                if (match) {
                    s.obj->bd_pixels[static_cast<size_t>(dy) * s.obj->bd_width + dx] = color;
                    ++hits;
                } else if (copy_src) {
                    s.obj->bd_pixels[static_cast<size_t>(dy) * s.obj->bd_width + dx] = sp;
                }
            }
        }
        if (hits > 0 || copy_src) s.obj->bd_version++;
        return Avm2Value::make_uint(hits);
    });
    vm.add_native_method(bd_cls, "getPixels", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        auto ba = v.create_object(v.find_class("flash.utils.ByteArray"));
        ba->is_byte_array = true;
        if (!s.obj || !s.obj->is_bitmap_data || a.empty()) return Avm2Value::make_object(ba);
        int32_t rx = v.get_property(a[0], "x").to_int();
        int32_t ry = v.get_property(a[0], "y").to_int();
        int32_t rw = v.get_property(a[0], "width").to_int();
        int32_t rh = v.get_property(a[0], "height").to_int();
        for (int32_t y = ry; y < ry + rh; ++y) {
            if (y < 0 || y >= static_cast<int32_t>(s.obj->bd_height)) continue;
            for (int32_t x = rx; x < rx + rw; ++x) {
                if (x < 0 || x >= static_cast<int32_t>(s.obj->bd_width)) continue;
                uint32_t px = s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + x];
                ba->bytes.push_back(static_cast<uint8_t>((px >> 24) & 0xFFu));
                ba->bytes.push_back(static_cast<uint8_t>((px >> 16) & 0xFFu));
                ba->bytes.push_back(static_cast<uint8_t>((px >> 8) & 0xFFu));
                ba->bytes.push_back(static_cast<uint8_t>(px & 0xFFu));
            }
        }
        return Avm2Value::make_object(ba);
    });
    vm.add_native_method(bd_cls, "setPixels", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!s.obj || !s.obj->is_bitmap_data || a.size() < 2 || !a[1].obj || !a[1].obj->is_byte_array)
            return Avm2Value::make_undefined();
        auto ba = a[1].obj;
        int32_t rx = v.get_property(a[0], "x").to_int();
        int32_t ry = v.get_property(a[0], "y").to_int();
        int32_t rw = v.get_property(a[0], "width").to_int();
        int32_t rh = v.get_property(a[0], "height").to_int();
        for (int32_t y = ry; y < ry + rh; ++y) {
            if (y < 0 || y >= static_cast<int32_t>(s.obj->bd_height)) continue;
            for (int32_t x = rx; x < rx + rw; ++x) {
                if (x < 0 || x >= static_cast<int32_t>(s.obj->bd_width)) continue;
                if (ba->byte_pos + 4 > ba->bytes.size()) break;
                uint32_t px = 0;
                if (ba->big_endian) {
                    px = (static_cast<uint32_t>(ba->bytes[ba->byte_pos]) << 24) |
                         (static_cast<uint32_t>(ba->bytes[ba->byte_pos + 1]) << 16) |
                         (static_cast<uint32_t>(ba->bytes[ba->byte_pos + 2]) << 8) |
                         static_cast<uint32_t>(ba->bytes[ba->byte_pos + 3]);
                } else {
                    px = static_cast<uint32_t>(ba->bytes[ba->byte_pos]) |
                         (static_cast<uint32_t>(ba->bytes[ba->byte_pos + 1]) << 8) |
                         (static_cast<uint32_t>(ba->bytes[ba->byte_pos + 2]) << 16) |
                         (static_cast<uint32_t>(ba->bytes[ba->byte_pos + 3]) << 24);
                }
                ba->byte_pos += 4;
                if (!s.obj->bd_transparent) px |= 0xFF000000u;
                s.obj->bd_pixels[static_cast<size_t>(y) * s.obj->bd_width + x] = px;
            }
        }
        s.obj->bd_version++;
        return Avm2Value::make_undefined();
    });
    vm.register_native_class("flash.display", "SimpleButton", inter_cls)->is_display_class = true;
    auto loader_cls = vm.register_native_class("flash.display", "Loader", cont_cls);
    loader_cls->is_display_class = true;
    loader_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            auto li = v.create_object(v.find_class("flash.display.LoaderInfo"));
            li->props["bytesLoaded"] = Avm2Value::make_uint(0);
            li->props["bytesTotal"] = Avm2Value::make_uint(0);
            li->props["url"] = Avm2Value::make_string("");
            li->props["loaderURL"] = Avm2Value::make_string(
                v.base_url().empty() ? "app:/game.swf" : v.base_url());
            li->props["contentType"] = Avm2Value::make_string("application/x-shockwave-flash");
            li->props["sameDomain"] = Avm2Value::make_bool(true);
            li->props["childAllowsParent"] = Avm2Value::make_bool(true);
            li->props["parentAllowsChild"] = Avm2Value::make_bool(true);
            li->props["loader"] = self;
            li->props["content"] = Avm2Value::make_null();
            li->props["parameters"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
            if (auto ed_cls = v.find_class("flash.events.EventDispatcher")) {
                li->props["sharedEvents"] = Avm2Value::make_object(v.create_object(ed_cls));
            }
            if (auto ad = v.find_class("flash.system.ApplicationDomain")) {
                if (ad->static_object) {
                    auto ad_it = ad->static_object->props.find("currentDomain");
                    if (ad_it != ad->static_object->props.end()) li->props["applicationDomain"] = ad_it->second;
                }
            }
            self.obj->props["contentLoaderInfo"] = Avm2Value::make_object(li);
            self.obj->props["content"] = Avm2Value::make_null();
        }
        return self;
    };
    vm.add_native_method(loader_cls, "load", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        std::string url;
        if (!args.empty()) {
            const Avm2Value request_url = v.get_property(args[0], "url");
            url = request_url.type == Avm2ValueType::Undefined
                ? args[0].to_string() : request_url.to_string();
        }
        v.log_debug("Loader.load requested: " + (url.empty() ? std::string("<empty URL>") : url));
        std::shared_ptr<Avm2Object> li;
        if (self.obj) {
            auto it = self.obj->props.find("contentLoaderInfo");
            if (it != self.obj->props.end() && it->second.obj) {
                li = it->second.obj;
                if (!url.empty()) li->props["url"] = Avm2Value::make_string(url);
            }
        }
        if (self.obj && !url.empty()) {
            std::vector<uint8_t> raw;
            if (v.read_local_asset(url, raw)) {
                const uint32_t sz = static_cast<uint32_t>(raw.size());
                const bool nested_swf = raw.size() >= 3 &&
                    ((raw[0] == 'F' && raw[1] == 'W' && raw[2] == 'S') ||
                     (raw[0] == 'C' && raw[1] == 'W' && raw[2] == 'S') ||
                     (raw[0] == 'Z' && raw[1] == 'W' && raw[2] == 'S'));
                bool nested_scheduled = false;
                if (nested_swf) {
                    const std::string nested_path = embedded_swf_package_path(raw);
                    std::vector<uint8_t> nested_timeline;
                    nested_scheduled = v.nested_movie_request &&
                        v.read_local_asset(nested_path, nested_timeline) && !nested_timeline.empty();
                    if (nested_scheduled) {
                        v.nested_movie_request(nested_path);
                        v.record_compat("AVM2.Loader.load:nested_movie_redirect");
                    } else {
                        v.record_compat("AVM2.Loader.load:nested_swf_package_missing");
                    }
                }
                auto mc = v.create_object(v.find_class("flash.display.MovieClip"));
                if (mc) {
                    mc->is_display_object = true;
                    mc->parent = self.obj;
                    self.obj->children.push_back(mc);
                    self.obj->props["content"] = Avm2Value::make_object(mc);
                }
                if (li) {
                    li->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                    li->props["bytesTotal"] = Avm2Value::make_uint(sz);
                    if (mc) li->props["content"] = Avm2Value::make_object(mc);
                    auto progress = v.create_event("progress");
                    progress->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                    progress->props["bytesTotal"] = Avm2Value::make_uint(sz);
                    v.queue_event(li, "progress", progress);
                    v.queue_event(li, "init");
                    v.queue_event(li, "complete");
                }
                v.queue_event(self.obj, "complete");
                if (!nested_swf)
                    v.log_debug("Loader.load completed (local bytes available; nested content is a placeholder)");
                else if (nested_scheduled)
                    v.log_debug("Loader.load scheduled preconverted nested SWF");
                else
                    v.log_debug("Loader.load found a local SWF without a matching nested package");
                return Avm2Value::make_undefined();
            }
        }
        // Loader.load's URL identifies the requested content. BinaryData can hold
        // unrelated libraries (for example Mochi's API SWF); selecting the first
        // embedded SWF here can replace the whole game timeline with that library.
        // A converter-authored game-content marker allows a wrapper/preloader to
        // recover its actual embedded game when its remote Loader URL is offline.
        for (const auto &binary : v.binary_data()) {
            if (!schedule_embedded_game_package(v, binary.data)) continue;
            const uint32_t sz = static_cast<uint32_t>(binary.data.size());
            auto mc = v.create_object(v.find_class("flash.display.MovieClip"));
            if (mc) {
                mc->is_display_object = true;
                mc->parent = self.obj;
                self.obj->children.push_back(mc);
                self.obj->props["content"] = Avm2Value::make_object(mc);
            }
            if (li) {
                li->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                li->props["bytesTotal"] = Avm2Value::make_uint(sz);
                if (mc) li->props["content"] = Avm2Value::make_object(mc);
                auto progress = v.create_event("progress");
                progress->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                progress->props["bytesTotal"] = Avm2Value::make_uint(sz);
                v.queue_event(li, "progress", progress);
                v.queue_event(li, "init");
                v.queue_event(li, "complete");
            }
            v.queue_event(self.obj, "complete");
            v.record_compat("AVM2.Loader.load:embedded_game_fallback");
            v.log_debug("Loader.load used a matching preconverted embedded game after the offline request failed");
            return Avm2Value::make_undefined();
        }
        const bool offline_service_url =
            url.rfind("http://server.cpmstar.com/adviewas3.swf", 0) == 0 ||
            url.rfind("https://server.cpmstar.com/adviewas3.swf", 0) == 0 ||
            url.rfind("http://core.mochibot.com/my/core.swf", 0) == 0 ||
            url.rfind("https://core.mochibot.com/my/core.swf", 0) == 0;
        if (self.obj && offline_service_url) {
            // Match Ruffle for optional network APIs: notify the SWF that the
            // request failed so its own IOError path can release the preloader.
            auto io_ev = v.create_object(v.find_class("flash.events.IOErrorEvent"));
            if (io_ev) io_ev->props["text"] = Avm2Value::make_string("Offline service unavailable: " + url);
            if (self.obj) v.queue_event(self.obj, "ioError", io_ev);
            if (li) v.queue_event(li, "ioError", io_ev);
            v.record_compat("AVM2.offline_service:Loader.load:" + url.substr(0, url.find('/', url.find("://") + 3)));
            v.log_debug("Loader.load delivered IOError for unavailable optional offline service");
            return Avm2Value::make_undefined();
        }
        v.record_compat("AVM2.offline_stub:Loader.load");
        v.log_debug("Loader.load failed: no executable local SWF content available");
        if (self.obj) {
            auto io_ev = v.create_object(v.find_class("flash.events.IOErrorEvent"));
            if (io_ev) io_ev->props["text"] = Avm2Value::make_string("Offline stub: " + url);
            v.queue_event(self.obj, "ioError", io_ev);
            if (li) v.queue_event(li, "ioError", io_ev);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(loader_cls, "loadBytes", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        const size_t byte_count = (!args.empty() && args[0].obj && args[0].obj->is_byte_array)
            ? args[0].obj->bytes.size() : 0;
        v.log_debug("Loader.loadBytes requested: " + std::to_string(byte_count) + " bytes");
        if (!args.empty() && args[0].obj && args[0].obj->is_byte_array && args[0].obj->bytes.size() >= 8) {
            const auto &b = args[0].obj->bytes;
            const bool is_fws = (b[0] == 'F' && b[1] == 'W' && b[2] == 'S');
            const bool is_cws = (b[0] == 'C' && b[1] == 'W' && b[2] == 'S');
            const bool is_zws = (b[0] == 'Z' && b[1] == 'W' && b[2] == 'S');
            if (is_fws || is_cws || is_zws) {
                const bool has_nested_package = schedule_nested_swf_package(v, b);
                if (has_nested_package) {
                    v.record_compat("AVM2.Loader.loadBytes:nested_movie_redirect");
                } else {
                    v.record_compat("AVM2.Loader.loadBytes:embedded_swf_package_missing");
                }
                v.log_debug(std::string("Loader.loadBytes SWF signature: ") +
                    static_cast<char>(b[0]) + static_cast<char>(b[1]) + static_cast<char>(b[2]));
                if (self.obj) {
                    auto mc = v.create_object(v.find_class("flash.display.MovieClip"));
                    if (mc) {
                        mc->is_display_object = true;
                        mc->parent = self.obj;
                        self.obj->children.push_back(mc);
                        self.obj->props["content"] = Avm2Value::make_object(mc);
                    }
                    auto it = self.obj->props.find("contentLoaderInfo");
                    if (it != self.obj->props.end() && it->second.obj) {
                        it->second.obj->props["bytesLoaded"] = Avm2Value::make_uint(static_cast<uint32_t>(b.size()));
                        it->second.obj->props["bytesTotal"] = Avm2Value::make_uint(static_cast<uint32_t>(b.size()));
                        if (mc) it->second.obj->props["content"] = Avm2Value::make_object(mc);
                        auto progress = v.create_event("progress");
                        progress->props["bytesLoaded"] = Avm2Value::make_uint(static_cast<uint32_t>(b.size()));
                        progress->props["bytesTotal"] = Avm2Value::make_uint(static_cast<uint32_t>(b.size()));
                        v.queue_event(it->second.obj, "progress", progress);
                        v.queue_event(it->second.obj, "init");
                        v.queue_event(it->second.obj, "complete");
                    }
                    v.queue_event(self.obj, "complete");
                }
                v.log_debug(has_nested_package
                    ? "Loader.loadBytes scheduled preconverted nested SWF"
                    : "Loader.loadBytes completed with placeholder; nested package is unavailable");
                return Avm2Value::make_undefined();
            }
        }
        v.log_debug("Loader.loadBytes failed: argument is not a supported SWF ByteArray");
        v.record_compat("AVM2.offline_stub:Loader.loadBytes");
        if (self.obj) {
            v.queue_event(self.obj, "ioError");
            auto it = self.obj->props.find("contentLoaderInfo");
            if (it != self.obj->props.end() && it->second.obj)
                v.queue_event(it->second.obj, "ioError");
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(loader_cls, "unload", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->children.clear();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(loader_cls, "unloadAndStop", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->children.clear();
        return Avm2Value::make_undefined();
    });
    auto li_cls = vm.register_native_class("flash.display", "LoaderInfo", ed_cls);
    vm.add_native_getter(li_cls, "applicationDomain", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        if (auto ad = v.find_class("flash.system.ApplicationDomain")) {
            if (ad->static_object) {
                auto it = ad->static_object->props.find("currentDomain");
                if (it != ad->static_object->props.end() && !it->second.is_null_or_undefined()) {
                    return it->second;
                }
            }
            return Avm2Value::make_object(v.create_object(ad));
        }
        return Avm2Value::make_null();
    });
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
    vm.add_native_getter(pt_cls, "length", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        double x = v.get_property(self, "x").to_number();
        double y = v.get_property(self, "y").to_number();
        return Avm2Value::make_number(std::sqrt(x * x + y * y));
    });
    vm.add_native_method(pt_cls, "clone", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return v.construct_class(v.find_class("flash.geom.Point"), {v.get_property(self, "x"), v.get_property(self, "y")});
    });
    vm.add_native_method(pt_cls, "add", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        double x = v.get_property(self, "x").to_number() + (args.empty() ? 0.0 : v.get_property(args[0], "x").to_number());
        double y = v.get_property(self, "y").to_number() + (args.empty() ? 0.0 : v.get_property(args[0], "y").to_number());
        return v.construct_class(v.find_class("flash.geom.Point"), {Avm2Value::make_number(x), Avm2Value::make_number(y)});
    });
    vm.add_native_method(pt_cls, "subtract", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        double x = v.get_property(self, "x").to_number() - (args.empty() ? 0.0 : v.get_property(args[0], "x").to_number());
        double y = v.get_property(self, "y").to_number() - (args.empty() ? 0.0 : v.get_property(args[0], "y").to_number());
        return v.construct_class(v.find_class("flash.geom.Point"), {Avm2Value::make_number(x), Avm2Value::make_number(y)});
    });
    vm.add_native_method(pt_cls, "normalize", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        double x = v.get_property(self, "x").to_number();
        double y = v.get_property(self, "y").to_number();
        double len = std::sqrt(x * x + y * y);
        double thickness = args.empty() ? 1.0 : args[0].to_number();
        if (len > 1e-12) {
            v.set_property(self, "x", Avm2Value::make_number(x / len * thickness));
            v.set_property(self, "y", Avm2Value::make_number(y / len * thickness));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_static_method(pt_cls, "distance", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.size() < 2) return Avm2Value::make_number(0.0);
        double dx = v.get_property(args[0], "x").to_number() - v.get_property(args[1], "x").to_number();
        double dy = v.get_property(args[0], "y").to_number() - v.get_property(args[1], "y").to_number();
        return Avm2Value::make_number(std::sqrt(dx * dx + dy * dy));
    });
    vm.add_native_static_method(pt_cls, "interpolate", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.size() < 3) return v.construct_class(v.find_class("flash.geom.Point"), {});
        double f = args[2].to_number();
        double x1 = v.get_property(args[0], "x").to_number(), y1 = v.get_property(args[0], "y").to_number();
        double x2 = v.get_property(args[1], "x").to_number(), y2 = v.get_property(args[1], "y").to_number();
        return v.construct_class(v.find_class("flash.geom.Point"), {
            Avm2Value::make_number(x2 + (x1 - x2) * f),
            Avm2Value::make_number(y2 + (y1 - y2) * f)
        });
    });
    vm.add_native_static_method(pt_cls, "polar", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        double len = args.size() > 0 ? args[0].to_number() : 0.0;
        double ang = args.size() > 1 ? args[1].to_number() : 0.0;
        return v.construct_class(v.find_class("flash.geom.Point"), {
            Avm2Value::make_number(len * std::cos(ang)),
            Avm2Value::make_number(len * std::sin(ang))
        });
    });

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
    vm.add_native_getter(rect_cls, "left", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) { return v.get_property(s, "x"); });
    vm.add_native_getter(rect_cls, "top", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) { return v.get_property(s, "y"); });
    vm.add_native_getter(rect_cls, "right", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(v.get_property(s, "x").to_number() + v.get_property(s, "width").to_number());
    });
    vm.add_native_getter(rect_cls, "bottom", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_number(v.get_property(s, "y").to_number() + v.get_property(s, "height").to_number());
    });
    vm.add_native_method(rect_cls, "isEmpty", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(v.get_property(s, "width").to_number() <= 0.0 || v.get_property(s, "height").to_number() <= 0.0);
    });
    vm.add_native_method(rect_cls, "setEmpty", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        v.set_property(s, "x", Avm2Value::make_number(0));
        v.set_property(s, "y", Avm2Value::make_number(0));
        v.set_property(s, "width", Avm2Value::make_number(0));
        v.set_property(s, "height", Avm2Value::make_number(0));
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(rect_cls, "contains", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.size() < 2) return Avm2Value::make_bool(false);
        double x = args[0].to_number(), y = args[1].to_number();
        double rx = v.get_property(s, "x").to_number(), ry = v.get_property(s, "y").to_number();
        double rw = v.get_property(s, "width").to_number(), rh = v.get_property(s, "height").to_number();
        return Avm2Value::make_bool(x >= rx && x < rx + rw && y >= ry && y < ry + rh);
    });
    vm.add_native_method(rect_cls, "intersects", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_bool(false);
        double ax = v.get_property(s, "x").to_number(), ay = v.get_property(s, "y").to_number();
        double aw = v.get_property(s, "width").to_number(), ah = v.get_property(s, "height").to_number();
        double bx = v.get_property(args[0], "x").to_number(), by = v.get_property(args[0], "y").to_number();
        double bw = v.get_property(args[0], "width").to_number(), bh = v.get_property(args[0], "height").to_number();
        return Avm2Value::make_bool(ax < bx + bw && ax + aw > bx && ay < by + bh && ay + ah > by);
    });
    vm.add_native_method(rect_cls, "intersection", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return v.construct_class(v.find_class("flash.geom.Rectangle"), {});
        double ax = v.get_property(s, "x").to_number(), ay = v.get_property(s, "y").to_number();
        double aw = v.get_property(s, "width").to_number(), ah = v.get_property(s, "height").to_number();
        double bx = v.get_property(args[0], "x").to_number(), by = v.get_property(args[0], "y").to_number();
        double bw = v.get_property(args[0], "width").to_number(), bh = v.get_property(args[0], "height").to_number();
        double x0 = std::max(ax, bx), y0 = std::max(ay, by);
        double x1 = std::min(ax + aw, bx + bw), y1 = std::min(ay + ah, by + bh);
        if (x1 <= x0 || y1 <= y0) return v.construct_class(v.find_class("flash.geom.Rectangle"), {});
        return v.construct_class(v.find_class("flash.geom.Rectangle"), {
            Avm2Value::make_number(x0), Avm2Value::make_number(y0),
            Avm2Value::make_number(x1 - x0), Avm2Value::make_number(y1 - y0)
        });
    });
    vm.add_native_method(rect_cls, "union", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return v.call_property(s, "clone", {});
        double ax = v.get_property(s, "x").to_number(), ay = v.get_property(s, "y").to_number();
        double aw = v.get_property(s, "width").to_number(), ah = v.get_property(s, "height").to_number();
        double bx = v.get_property(args[0], "x").to_number(), by = v.get_property(args[0], "y").to_number();
        double bw = v.get_property(args[0], "width").to_number(), bh = v.get_property(args[0], "height").to_number();
        bool ae = (aw <= 0.0 || ah <= 0.0), be = (bw <= 0.0 || bh <= 0.0);
        if (ae && be) return v.construct_class(v.find_class("flash.geom.Rectangle"), {});
        if (ae) return v.call_property(args[0], "clone", {});
        if (be) return v.call_property(s, "clone", {});
        double x0 = std::min(ax, bx), y0 = std::min(ay, by);
        double x1 = std::max(ax + aw, bx + bw), y1 = std::max(ay + ah, by + bh);
        return v.construct_class(v.find_class("flash.geom.Rectangle"), {
            Avm2Value::make_number(x0), Avm2Value::make_number(y0),
            Avm2Value::make_number(x1 - x0), Avm2Value::make_number(y1 - y0)
        });
    });
    vm.add_native_method(rect_cls, "clone", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return v.construct_class(v.find_class("flash.geom.Rectangle"), {
            v.get_property(s, "x"), v.get_property(s, "y"), v.get_property(s, "width"), v.get_property(s, "height")
        });
    });

    auto mat_cls = vm.register_native_class("flash.geom", "Matrix", obj_cls);
    mat_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["a"] = Avm2Value::make_number(args.size() > 0 ? args[0].to_number() : 1.0);
            self.obj->props["b"] = Avm2Value::make_number(args.size() > 1 ? args[1].to_number() : 0.0);
            self.obj->props["c"] = Avm2Value::make_number(args.size() > 2 ? args[2].to_number() : 0.0);
            self.obj->props["d"] = Avm2Value::make_number(args.size() > 3 ? args[3].to_number() : 1.0);
            self.obj->props["tx"] = Avm2Value::make_number(args.size() > 4 ? args[4].to_number() : 0.0);
            self.obj->props["ty"] = Avm2Value::make_number(args.size() > 5 ? args[5].to_number() : 0.0);
        }
        return self;
    };
    vm.add_native_method(mat_cls, "identity", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        v.set_property(s, "a", Avm2Value::make_number(1)); v.set_property(s, "b", Avm2Value::make_number(0));
        v.set_property(s, "c", Avm2Value::make_number(0)); v.set_property(s, "d", Avm2Value::make_number(1));
        v.set_property(s, "tx", Avm2Value::make_number(0)); v.set_property(s, "ty", Avm2Value::make_number(0));
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "translate", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (a.size() >= 2) {
            v.set_property(s, "tx", Avm2Value::make_number(v.get_property(s, "tx").to_number() + a[0].to_number()));
            v.set_property(s, "ty", Avm2Value::make_number(v.get_property(s, "ty").to_number() + a[1].to_number()));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "scale", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (a.size() >= 2) {
            double sx = a[0].to_number(), sy = a[1].to_number();
            v.set_property(s, "a", Avm2Value::make_number(v.get_property(s, "a").to_number() * sx));
            v.set_property(s, "b", Avm2Value::make_number(v.get_property(s, "b").to_number() * sy));
            v.set_property(s, "c", Avm2Value::make_number(v.get_property(s, "c").to_number() * sx));
            v.set_property(s, "d", Avm2Value::make_number(v.get_property(s, "d").to_number() * sy));
            v.set_property(s, "tx", Avm2Value::make_number(v.get_property(s, "tx").to_number() * sx));
            v.set_property(s, "ty", Avm2Value::make_number(v.get_property(s, "ty").to_number() * sy));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "rotate", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (!a.empty()) {
            double ang = a[0].to_number();
            double cs = std::cos(ang), sn = std::sin(ang);
            double ma = v.get_property(s, "a").to_number(), mb = v.get_property(s, "b").to_number();
            double mc = v.get_property(s, "c").to_number(), md = v.get_property(s, "d").to_number();
            double mtx = v.get_property(s, "tx").to_number(), mty = v.get_property(s, "ty").to_number();
            v.set_property(s, "a", Avm2Value::make_number(ma * cs - mb * sn));
            v.set_property(s, "b", Avm2Value::make_number(ma * sn + mb * cs));
            v.set_property(s, "c", Avm2Value::make_number(mc * cs - md * sn));
            v.set_property(s, "d", Avm2Value::make_number(mc * sn + md * cs));
            v.set_property(s, "tx", Avm2Value::make_number(mtx * cs - mty * sn));
            v.set_property(s, "ty", Avm2Value::make_number(mtx * sn + mty * cs));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "invert", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        double a = v.get_property(s, "a").to_number(), b = v.get_property(s, "b").to_number();
        double c = v.get_property(s, "c").to_number(), d = v.get_property(s, "d").to_number();
        double tx = v.get_property(s, "tx").to_number(), ty = v.get_property(s, "ty").to_number();
        double det = a * d - b * c;
        if (std::fabs(det) < 1e-18) {
            v.set_property(s, "a", Avm2Value::make_number(0)); v.set_property(s, "b", Avm2Value::make_number(0));
            v.set_property(s, "c", Avm2Value::make_number(0)); v.set_property(s, "d", Avm2Value::make_number(0));
            v.set_property(s, "tx", Avm2Value::make_number(0)); v.set_property(s, "ty", Avm2Value::make_number(0));
        } else {
            double inv = 1.0 / det;
            double na = d * inv, nb = -b * inv, nc = -c * inv, nd = a * inv;
            v.set_property(s, "a", Avm2Value::make_number(na));
            v.set_property(s, "b", Avm2Value::make_number(nb));
            v.set_property(s, "c", Avm2Value::make_number(nc));
            v.set_property(s, "d", Avm2Value::make_number(nd));
            v.set_property(s, "tx", Avm2Value::make_number(-(na * tx + nc * ty)));
            v.set_property(s, "ty", Avm2Value::make_number(-(nb * tx + nd * ty)));
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "concat", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_undefined();
        double a1 = v.get_property(s, "a").to_number(), b1 = v.get_property(s, "b").to_number();
        double c1 = v.get_property(s, "c").to_number(), d1 = v.get_property(s, "d").to_number();
        double tx1 = v.get_property(s, "tx").to_number(), ty1 = v.get_property(s, "ty").to_number();
        double a2 = v.get_property(args[0], "a").to_number(), b2 = v.get_property(args[0], "b").to_number();
        double c2 = v.get_property(args[0], "c").to_number(), d2 = v.get_property(args[0], "d").to_number();
        double tx2 = v.get_property(args[0], "tx").to_number(), ty2 = v.get_property(args[0], "ty").to_number();
        v.set_property(s, "a", Avm2Value::make_number(a1 * a2 + b1 * c2));
        v.set_property(s, "b", Avm2Value::make_number(a1 * b2 + b1 * d2));
        v.set_property(s, "c", Avm2Value::make_number(c1 * a2 + d1 * c2));
        v.set_property(s, "d", Avm2Value::make_number(c1 * b2 + d1 * d2));
        v.set_property(s, "tx", Avm2Value::make_number(tx1 * a2 + ty1 * c2 + tx2));
        v.set_property(s, "ty", Avm2Value::make_number(tx1 * b2 + ty1 * d2 + ty2));
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(mat_cls, "transformPoint", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return v.construct_class(v.find_class("flash.geom.Point"), {});
        double px = v.get_property(args[0], "x").to_number(), py = v.get_property(args[0], "y").to_number();
        double a = v.get_property(s, "a").to_number(), b = v.get_property(s, "b").to_number();
        double c = v.get_property(s, "c").to_number(), d = v.get_property(s, "d").to_number();
        double tx = v.get_property(s, "tx").to_number(), ty = v.get_property(s, "ty").to_number();
        return v.construct_class(v.find_class("flash.geom.Point"), {
            Avm2Value::make_number(a * px + c * py + tx),
            Avm2Value::make_number(b * px + d * py + ty)
        });
    });
    vm.add_native_method(mat_cls, "deltaTransformPoint", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &args) {
        if (args.empty()) return v.construct_class(v.find_class("flash.geom.Point"), {});
        double px = v.get_property(args[0], "x").to_number(), py = v.get_property(args[0], "y").to_number();
        double a = v.get_property(s, "a").to_number(), b = v.get_property(s, "b").to_number();
        double c = v.get_property(s, "c").to_number(), d = v.get_property(s, "d").to_number();
        return v.construct_class(v.find_class("flash.geom.Point"), {
            Avm2Value::make_number(a * px + c * py),
            Avm2Value::make_number(b * px + d * py)
        });
    });
    vm.add_native_method(mat_cls, "clone", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        return v.construct_class(v.find_class("flash.geom.Matrix"), {
            v.get_property(s, "a"), v.get_property(s, "b"), v.get_property(s, "c"),
            v.get_property(s, "d"), v.get_property(s, "tx"), v.get_property(s, "ty")
        });
    });
    auto ct_cls = vm.register_native_class("flash.geom", "ColorTransform", obj_cls);
    ct_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &a) {
        if (self.obj) {
            self.obj->props["redMultiplier"] = Avm2Value::make_number(a.size() > 0 ? a[0].to_number() : 1.0);
            self.obj->props["greenMultiplier"] = Avm2Value::make_number(a.size() > 1 ? a[1].to_number() : 1.0);
            self.obj->props["blueMultiplier"] = Avm2Value::make_number(a.size() > 2 ? a[2].to_number() : 1.0);
            self.obj->props["alphaMultiplier"] = Avm2Value::make_number(a.size() > 3 ? a[3].to_number() : 1.0);
            self.obj->props["redOffset"] = Avm2Value::make_number(a.size() > 4 ? a[4].to_number() : 0.0);
            self.obj->props["greenOffset"] = Avm2Value::make_number(a.size() > 5 ? a[5].to_number() : 0.0);
            self.obj->props["blueOffset"] = Avm2Value::make_number(a.size() > 6 ? a[6].to_number() : 0.0);
            self.obj->props["alphaOffset"] = Avm2Value::make_number(a.size() > 7 ? a[7].to_number() : 0.0);
        }
        return self;
    };
    vm.add_native_getter(ct_cls, "color", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        uint32_t r = static_cast<uint32_t>(std::max(0.0, std::min(255.0, v.get_property(s, "redOffset").to_number())));
        uint32_t g = static_cast<uint32_t>(std::max(0.0, std::min(255.0, v.get_property(s, "greenOffset").to_number())));
        uint32_t b = static_cast<uint32_t>(std::max(0.0, std::min(255.0, v.get_property(s, "blueOffset").to_number())));
        return Avm2Value::make_uint((r << 16) | (g << 8) | b);
    });
    vm.add_native_setter(ct_cls, "color", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        uint32_t c = a.empty() ? 0u : a[0].to_uint();
        v.set_property(s, "redMultiplier", Avm2Value::make_number(0.0));
        v.set_property(s, "greenMultiplier", Avm2Value::make_number(0.0));
        v.set_property(s, "blueMultiplier", Avm2Value::make_number(0.0));
        v.set_property(s, "redOffset", Avm2Value::make_number(static_cast<double>((c >> 16) & 0xFFu)));
        v.set_property(s, "greenOffset", Avm2Value::make_number(static_cast<double>((c >> 8) & 0xFFu)));
        v.set_property(s, "blueOffset", Avm2Value::make_number(static_cast<double>(c & 0xFFu)));
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ct_cls, "concat", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &a) {
        if (a.empty()) return Avm2Value::make_undefined();
        auto mul_off = [&](const char *m, const char *o) {
            double sm = v.get_property(s, m).to_number();
            double so = v.get_property(s, o).to_number();
            double om = v.get_property(a[0], m).to_number();
            double oo = v.get_property(a[0], o).to_number();
            v.set_property(s, o, Avm2Value::make_number(oo * sm + so));
            v.set_property(s, m, Avm2Value::make_number(sm * om));
        };
        mul_off("redMultiplier", "redOffset");
        mul_off("greenMultiplier", "greenOffset");
        mul_off("blueMultiplier", "blueOffset");
        mul_off("alphaMultiplier", "alphaOffset");
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ct_cls, "toString", [](Avm2VM &v, const Avm2Value &s, const std::vector<Avm2Value> &) {
        std::ostringstream oss;
        oss << "(redMultiplier=" << v.get_property(s, "redMultiplier").to_number()
            << ", greenMultiplier=" << v.get_property(s, "greenMultiplier").to_number()
            << ", blueMultiplier=" << v.get_property(s, "blueMultiplier").to_number()
            << ", alphaMultiplier=" << v.get_property(s, "alphaMultiplier").to_number()
            << ", redOffset=" << v.get_property(s, "redOffset").to_number()
            << ", greenOffset=" << v.get_property(s, "greenOffset").to_number()
            << ", blueOffset=" << v.get_property(s, "blueOffset").to_number()
            << ", alphaOffset=" << v.get_property(s, "alphaOffset").to_number() << ")";
        return Avm2Value::make_string(oss.str());
    });
    auto tr_cls = vm.register_native_class("flash.geom", "Transform", obj_cls);
    tr_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &a) {
        if (self.obj) {
            self.obj->props["__target"] = a.empty() ? Avm2Value::make_null() : a[0];
            self.obj->props["matrix"] = v.construct_class(v.find_class("flash.geom.Matrix"), {});
            self.obj->props["colorTransform"] = v.construct_class(v.find_class("flash.geom.ColorTransform"), {});
        }
        return self;
    };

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
    vm.add_native_getter(tf_cls, "length", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(self.obj ? static_cast<int32_t>(self.obj->text.size()) : 0);
    });
    vm.add_native_getter(tf_cls, "htmlText", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return Avm2Value::make_string(self.obj ? self.obj->text : "");
    });
    vm.add_native_setter(tf_cls, "htmlText", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            // Strip basic HTML tags so plain-text rendering remains readable.
            std::string raw = args[0].to_string();
            std::string plain;
            plain.reserve(raw.size());
            bool in_tag = false;
            for (char ch : raw) {
                if (ch == '<') { in_tag = true; continue; }
                if (ch == '>') { in_tag = false; continue; }
                if (!in_tag) plain.push_back(ch);
            }
            self.obj->text = std::move(plain);
            self.obj->props["__htmlText"] = args[0];
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(tf_cls, "appendText", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) self.obj->text += args[0].to_string();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(tf_cls, "replaceText", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 3) {
            size_t len = self.obj->text.size();
            size_t b = static_cast<size_t>(std::max<int32_t>(0, std::min<int32_t>(static_cast<int32_t>(len), args[0].to_int())));
            size_t e = static_cast<size_t>(std::max<int32_t>(static_cast<int32_t>(b), std::min<int32_t>(static_cast<int32_t>(len), args[1].to_int())));
            self.obj->text.replace(b, e - b, args[2].to_string());
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(tf_cls, "setTextFormat", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) self.obj->props["defaultTextFormat"] = args[0];
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(tf_cls, "getTextFormat", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            auto it = self.obj->props.find("defaultTextFormat");
            if (it != self.obj->props.end()) return it->second;
        }
        return v.construct_class(v.find_class("flash.text.TextFormat"), {});
    });
    auto tfmt_cls = vm.register_native_class("flash.text", "TextFormat", obj_cls);
    tfmt_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &a) {
        if (self.obj) {
            const char *names[] = {
                "font", "size", "color", "bold", "italic", "underline",
                "url", "target", "align", "leftMargin", "rightMargin", "indent", "leading"
            };
            for (size_t i = 0; i < 13; ++i) {
                if (i < a.size()) self.obj->props[names[i]] = a[i];
                else self.obj->props[names[i]] = Avm2Value::make_null();
            }
        }
        return self;
    };
    vm.register_native_class("flash.text", "TextFormatAlign", obj_cls);
    vm.register_native_class("flash.text", "TextFieldAutoSize", obj_cls);
    vm.register_native_class("flash.text", "AntiAliasType", obj_cls);
    auto font_cls = vm.register_native_class("flash.text", "Font", obj_cls);
    vm.add_native_getter(font_cls, "fontName", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return v.get_property(self, "__fontName");
    });
    vm.add_native_getter(font_cls, "fontStyle", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return v.get_property(self, "__fontStyle");
    });
    vm.add_native_getter(font_cls, "fontType", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        return v.get_property(self, "__fontType");
    });
    if (font_cls && font_cls->static_object) {
        font_cls->static_object->props["__registeredFonts"] = Avm2Value::make_object(vm.create_array());
    }
    vm.add_native_static_method(font_cls, "enumerateFonts", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        auto out = v.create_array();
        auto fcls = v.find_class("flash.text.Font");
        if (fcls && fcls->static_object) {
            auto it = fcls->static_object->props.find("__registeredFonts");
            if (it != fcls->static_object->props.end() && it->second.obj) {
                for (const auto &entry : it->second.obj->array_items) {
                    out->array_items.push_back(entry);
                }
            }
        }
        return Avm2Value::make_object(out);
    });
    vm.add_native_static_method(font_cls, "registerFont", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (args.empty()) return Avm2Value::make_undefined();
        auto fcls = v.find_class("flash.text.Font");
        if (!fcls || !fcls->static_object) return Avm2Value::make_undefined();
        Avm2Value font_obj = args[0];
        std::string font_name = v.get_property(font_obj, "fontName").to_string();
        if (font_name.empty() || font_name == "undefined") {
            font_name = font_obj.cls ? font_obj.cls->name : font_obj.to_string();
        }
        auto reg_it = fcls->static_object->props.find("__registeredFonts");
        if (reg_it == fcls->static_object->props.end() || !reg_it->second.obj) {
            fcls->static_object->props["__registeredFonts"] = Avm2Value::make_object(v.create_array());
            reg_it = fcls->static_object->props.find("__registeredFonts");
        }
        for (const auto &existing : reg_it->second.obj->array_items) {
            if (v.get_property(existing, "__fontName").to_string() == font_name) {
                return Avm2Value::make_undefined();
            }
        }
        auto inst = v.create_object(fcls);
        inst->props["__fontName"] = Avm2Value::make_string(font_name);
        inst->props["__fontStyle"] = Avm2Value::make_string("regular");
        inst->props["__fontType"] = Avm2Value::make_string("embedded");
        reg_it->second.obj->array_items.push_back(Avm2Value::make_object(inst));
        return Avm2Value::make_undefined();
    });

    // Context menus have no platform UI in Flash3DS, but their objects and
    // menu items remain available to game scripts that configure them.
    auto context_menu_item_cls = vm.register_native_class("flash.ui", "ContextMenuItem", ed_cls);
    context_menu_item_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["caption"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
            self.obj->props["separatorBefore"] = Avm2Value::make_bool(args.size() > 1 && args[1].to_bool());
            self.obj->props["enabled"] = Avm2Value::make_bool(true);
            self.obj->props["visible"] = Avm2Value::make_bool(true);
        }
        return self;
    };
    vm.add_native_method(context_menu_item_cls, "clone", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        auto copy = v.construct_class(v.find_class("flash.ui.ContextMenuItem"), {
            v.get_property(self, "caption"), v.get_property(self, "separatorBefore")
        });
        for (const char *name : {"enabled", "visible"})
            v.set_property(copy, name, v.get_property(self, name));
        return copy;
    });
    auto context_menu_cls = vm.register_native_class("flash.ui", "ContextMenu", ed_cls);
    context_menu_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["items"] = Avm2Value::make_object(v.create_array());
            self.obj->props["builtInItems"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
            self.obj->props["customItems"] = Avm2Value::make_object(v.create_array());
            self.obj->props["clipboardMenu"] = Avm2Value::make_bool(false);
        }
        return self;
    };
    vm.add_native_method(context_menu_cls, "hideBuiltInItems", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->props["__builtInItemsHidden"] = Avm2Value::make_bool(true);
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(context_menu_cls, "clone", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        auto copy = v.construct_class(v.find_class("flash.ui.ContextMenu"), {});
        v.set_property(copy, "items", v.get_property(self, "items"));
        v.set_property(copy, "customItems", v.get_property(self, "customItems"));
        v.set_property(copy, "clipboardMenu", v.get_property(self, "clipboardMenu"));
        return copy;
    });

    // flash.media
    auto snd_cls = vm.register_native_class("flash.media", "Sound", ed_cls);
    vm.add_native_method(snd_cls, "play", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        auto ch = v.create_object(v.find_class("flash.media.SoundChannel"));
        if (self.obj && v.sound_player && self.obj->symbol_id != 0) {
            uint16_t loops = args.size() > 1 ? static_cast<uint16_t>(std::max<int32_t>(1, args[1].to_int())) : 1;
            uint8_t vol = 100;
            if (args.size() > 2 && args[2].obj) {
                double tv = v.get_property(args[2], "volume").to_number();
                if (!std::isnan(tv)) vol = static_cast<uint8_t>(std::max(0.0, std::min(100.0, tv * 100.0)));
            }
            ch->sound_instance_id = v.sound_player(self.obj->symbol_id, loops, vol);
        }
        return Avm2Value::make_object(ch);
    });
    auto sc_cls = vm.register_native_class("flash.media", "SoundChannel", ed_cls);
    vm.add_native_method(sc_cls, "stop", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->sound_instance_id != 0 && v.sound_stopper) {
            v.sound_stopper(self.obj->sound_instance_id);
            self.obj->sound_instance_id = 0;
        }
        return Avm2Value::make_undefined();
    });
    auto st_cls = vm.register_native_class("flash.media", "SoundTransform", obj_cls);
    st_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &a) {
        if (self.obj) {
            self.obj->props["volume"] = Avm2Value::make_number(a.size() > 0 ? a[0].to_number() : 1.0);
            self.obj->props["pan"] = Avm2Value::make_number(a.size() > 1 ? a[1].to_number() : 0.0);
        }
        return self;
    };
    auto sm_cls = vm.register_native_class("flash.media", "SoundMixer", obj_cls);
    vm.add_native_static_method(sm_cls, "stopAll", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        if (v.sound_stop_all) v.sound_stop_all();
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
    vm.add_native_method(ba_cls, "writeInt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            uint32_t v = static_cast<uint32_t>(args[0].to_int());
            if (self.obj->byte_pos + 4 > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 4);
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> sh) & 0xFF);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readInt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 4 <= self.obj->bytes.size()) {
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                v |= static_cast<uint32_t>(self.obj->bytes[self.obj->byte_pos++]) << sh;
            }
            return Avm2Value::make_int(static_cast<int32_t>(v));
        }
        return Avm2Value::make_int(0);
    });
    vm.add_native_method(ba_cls, "clear", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array) {
            self.obj->bytes.clear();
            self.obj->byte_pos = 0;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "writeShort", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            uint16_t v = static_cast<uint16_t>(args[0].to_int() & 0xFFFF);
            if (self.obj->byte_pos + 2 > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 2);
            if (self.obj->big_endian) {
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> 8) & 0xFF);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>(v & 0xFF);
            } else {
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>(v & 0xFF);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> 8) & 0xFF);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readShort", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 2 <= self.obj->bytes.size()) {
            uint8_t b0 = self.obj->bytes[self.obj->byte_pos++];
            uint8_t b1 = self.obj->bytes[self.obj->byte_pos++];
            uint16_t v = self.obj->big_endian ? static_cast<uint16_t>((b0 << 8) | b1) : static_cast<uint16_t>((b1 << 8) | b0);
            return Avm2Value::make_int(static_cast<int16_t>(v));
        }
        return Avm2Value::make_int(0);
    });
    vm.add_native_method(ba_cls, "writeFloat", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            float f = static_cast<float>(args[0].to_number());
            uint32_t v = 0; std::memcpy(&v, &f, 4);
            if (self.obj->byte_pos + 4 > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 4);
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> sh) & 0xFF);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readFloat", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 4 <= self.obj->bytes.size()) {
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                v |= static_cast<uint32_t>(self.obj->bytes[self.obj->byte_pos++]) << sh;
            }
            float f = 0.0f; std::memcpy(&f, &v, 4);
            return Avm2Value::make_number(static_cast<double>(f));
        }
        return Avm2Value::make_number(0.0);
    });
    vm.add_native_method(ba_cls, "writeUTFBytes", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            std::string s = args[0].to_string();
            if (self.obj->byte_pos + s.size() > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + s.size());
            std::memcpy(self.obj->bytes.data() + self.obj->byte_pos, s.data(), s.size());
            self.obj->byte_pos += s.size();
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readUTFBytes", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            size_t len = static_cast<size_t>(std::max<int32_t>(0, args[0].to_int()));
            if (self.obj->byte_pos + len > self.obj->bytes.size()) len = self.obj->bytes.size() - self.obj->byte_pos;
            std::string out(reinterpret_cast<const char *>(self.obj->bytes.data() + self.obj->byte_pos), len);
            self.obj->byte_pos += len;
            return Avm2Value::make_string(out);
        }
        return Avm2Value::make_string("");
    });
    vm.add_native_method(ba_cls, "readUnsignedByte", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos < self.obj->bytes.size()) {
            return Avm2Value::make_uint(self.obj->bytes[self.obj->byte_pos++]);
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(ba_cls, "readUnsignedShort", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 2 <= self.obj->bytes.size()) {
            uint8_t b0 = self.obj->bytes[self.obj->byte_pos++];
            uint8_t b1 = self.obj->bytes[self.obj->byte_pos++];
            uint16_t v = self.obj->big_endian ? static_cast<uint16_t>((b0 << 8) | b1) : static_cast<uint16_t>((b1 << 8) | b0);
            return Avm2Value::make_uint(v);
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(ba_cls, "writeUnsignedInt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty() && self.obj->byte_pos + 4 <= f3d_as3::kMaxByteArrayLength) {
            uint32_t v = args[0].to_uint();
            if (self.obj->byte_pos + 4 > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 4);
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> sh) & 0xFF);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readUnsignedInt", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 4 <= self.obj->bytes.size()) {
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i) {
                int sh = self.obj->big_endian ? (24 - i * 8) : (i * 8);
                v |= static_cast<uint32_t>(self.obj->bytes[self.obj->byte_pos++]) << sh;
            }
            return Avm2Value::make_uint(v);
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(ba_cls, "writeDouble", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty() && self.obj->byte_pos + 8 <= f3d_as3::kMaxByteArrayLength) {
            double d = args[0].to_number();
            uint64_t v = 0; std::memcpy(&v, &d, 8);
            if (self.obj->byte_pos + 8 > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 8);
            for (int i = 0; i < 8; ++i) {
                int sh = self.obj->big_endian ? (56 - i * 8) : (i * 8);
                self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((v >> sh) & 0xFF);
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readDouble", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 8 <= self.obj->bytes.size()) {
            uint64_t v = 0;
            for (int i = 0; i < 8; ++i) {
                int sh = self.obj->big_endian ? (56 - i * 8) : (i * 8);
                v |= static_cast<uint64_t>(self.obj->bytes[self.obj->byte_pos++]) << sh;
            }
            double d = 0.0; std::memcpy(&d, &v, 8);
            return Avm2Value::make_number(d);
        }
        return Avm2Value::make_number(0.0);
    });
    vm.add_native_method(ba_cls, "writeBoolean", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty() && self.obj->byte_pos + 1 <= f3d_as3::kMaxByteArrayLength) {
            if (self.obj->byte_pos >= self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 1);
            self.obj->bytes[self.obj->byte_pos++] = args[0].to_bool() ? 1u : 0u;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readBoolean", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos < self.obj->bytes.size()) {
            return Avm2Value::make_bool(self.obj->bytes[self.obj->byte_pos++] != 0);
        }
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(ba_cls, "writeUTF", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty()) {
            std::string s = args[0].to_string();
            uint16_t len = static_cast<uint16_t>(std::min<size_t>(s.size(), 65535u));
            if (self.obj->byte_pos + 2 + len <= f3d_as3::kMaxByteArrayLength) {
                if (self.obj->byte_pos + 2 + len > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + 2 + len);
                if (self.obj->big_endian) {
                    self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((len >> 8) & 0xFF);
                    self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>(len & 0xFF);
                } else {
                    self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>(len & 0xFF);
                    self.obj->bytes[self.obj->byte_pos++] = static_cast<uint8_t>((len >> 8) & 0xFF);
                }
                std::memcpy(self.obj->bytes.data() + self.obj->byte_pos, s.data(), len);
                self.obj->byte_pos += len;
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readUTF", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos + 2 <= self.obj->bytes.size()) {
            uint8_t b0 = self.obj->bytes[self.obj->byte_pos++];
            uint8_t b1 = self.obj->bytes[self.obj->byte_pos++];
            uint16_t len = self.obj->big_endian ? static_cast<uint16_t>((b0 << 8) | b1) : static_cast<uint16_t>((b1 << 8) | b0);
            size_t avail = std::min<size_t>(len, self.obj->bytes.size() - self.obj->byte_pos);
            std::string out(reinterpret_cast<const char *>(self.obj->bytes.data() + self.obj->byte_pos), avail);
            self.obj->byte_pos += avail;
            return Avm2Value::make_string(out);
        }
        return Avm2Value::make_string("");
    });
    vm.add_native_method(ba_cls, "writeBytes", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty() && args[0].obj && args[0].obj->is_byte_array) {
            const auto &src = args[0].obj->bytes;
            size_t offset = args.size() > 1 ? static_cast<size_t>(args[1].to_uint()) : 0u;
            size_t length = args.size() > 2 ? static_cast<size_t>(args[2].to_uint()) : 0u;
            if (offset >= src.size()) return Avm2Value::make_undefined();
            size_t avail = src.size() - offset;
            size_t n = (length == 0u) ? avail : std::min(length, avail);
            if (self.obj->byte_pos + n <= f3d_as3::kMaxByteArrayLength) {
                if (self.obj->byte_pos + n > self.obj->bytes.size()) self.obj->bytes.resize(self.obj->byte_pos + n);
                std::memmove(self.obj->bytes.data() + self.obj->byte_pos, src.data() + offset, n);
                self.obj->byte_pos += n;
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readBytes", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && self.obj->is_byte_array && !args.empty() && args[0].obj && args[0].obj->is_byte_array) {
            auto &dst = args[0].obj->bytes;
            size_t offset = args.size() > 1 ? static_cast<size_t>(args[1].to_uint()) : 0u;
            size_t length = args.size() > 2 ? static_cast<size_t>(args[2].to_uint()) : 0u;
            if (self.obj->byte_pos >= self.obj->bytes.size()) return Avm2Value::make_undefined();
            size_t avail = self.obj->bytes.size() - self.obj->byte_pos;
            size_t n = (length == 0u) ? avail : std::min(length, avail);
            if (offset + n <= f3d_as3::kMaxByteArrayLength) {
                if (offset + n > dst.size()) dst.resize(offset + n, 0);
                std::memmove(dst.data() + offset, self.obj->bytes.data() + self.obj->byte_pos, n);
                self.obj->byte_pos += n;
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "toString", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->is_byte_array || self.obj->bytes.empty()) {
            return Avm2Value::make_string("");
        }
        const uint8_t *p = self.obj->bytes.data();
        size_t n = self.obj->bytes.size();
        if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
            p += 3;
            n -= 3;
        }
        const uint8_t *nul = static_cast<const uint8_t *>(std::memchr(p, 0, n));
        if (nul) n = static_cast<size_t>(nul - p);
        return Avm2Value::make_string(std::string(reinterpret_cast<const char *>(p), n));
    });
    vm.add_native_getter(ba_cls, "bytesAvailable", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && self.obj->is_byte_array && self.obj->byte_pos < self.obj->bytes.size()) {
            return Avm2Value::make_uint(static_cast<uint32_t>(self.obj->bytes.size() - self.obj->byte_pos));
        }
        return Avm2Value::make_uint(0);
    });
    vm.add_native_method(ba_cls, "compress", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || !self.obj->is_byte_array) return Avm2Value::make_undefined();
        std::string alg = args.empty() ? "zlib" : args[0].to_string();
        std::vector<uint8_t> out;
        if (alg == "deflate") {
            f3d_as3::deflate_stored(self.obj->bytes.data(), self.obj->bytes.size(), out);
        } else {
            f3d_as3::zlib_compress(self.obj->bytes.data(), self.obj->bytes.size(), out);
        }
        self.obj->bytes = std::move(out);
        self.obj->byte_pos = self.obj->bytes.size();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "uncompress", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || !self.obj->is_byte_array) return Avm2Value::make_undefined();
        std::string alg = args.empty() ? "zlib" : args[0].to_string();
        std::vector<uint8_t> out;
        bool ok = (alg == "deflate")
                      ? f3d_as3::inflate_raw(self.obj->bytes.data(), self.obj->bytes.size(), out, f3d_as3::kMaxByteArrayLength)
                      : f3d_as3::zlib_uncompress(self.obj->bytes.data(), self.obj->bytes.size(), out, f3d_as3::kMaxByteArrayLength);
        if (ok) {
            self.obj->bytes = std::move(out);
            self.obj->byte_pos = 0;
        } else {
            v.record_compat("AVM2.ByteArray.uncompress_failed:" + alg);
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "deflate", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->is_byte_array) return Avm2Value::make_undefined();
        std::vector<uint8_t> out;
        f3d_as3::deflate_stored(self.obj->bytes.data(), self.obj->bytes.size(), out);
        self.obj->bytes = std::move(out);
        self.obj->byte_pos = self.obj->bytes.size();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "inflate", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->is_byte_array) return Avm2Value::make_undefined();
        std::vector<uint8_t> out;
        if (f3d_as3::inflate_raw(self.obj->bytes.data(), self.obj->bytes.size(), out, f3d_as3::kMaxByteArrayLength)) {
            self.obj->bytes = std::move(out);
            self.obj->byte_pos = 0;
        } else {
            v.record_compat("AVM2.ByteArray.inflate_failed");
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "writeObject", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || !self.obj->is_byte_array || args.empty()) return Avm2Value::make_undefined();
        amf3::Encoder enc{self.obj->bytes, self.obj->byte_pos, {}, 0, {}, 0};
        enc.write_value(args[0]);
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(ba_cls, "readObject", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->is_byte_array) return Avm2Value::make_undefined();
        amf3::Decoder dec{self.obj->bytes, self.obj->byte_pos, v, {}, {}, false};
        Avm2Value out = dec.read_value();
        if (dec.eof) {
            auto e = v.create_object(v.find_class("Error"));
            e->props["name"] = Avm2Value::make_string("EOFError");
            e->props["message"] = Avm2Value::make_string("Error #2030: End of file was encountered.");
            e->props["errorID"] = Avm2Value::make_int(2030);
            v.throw_exception(Avm2Value::make_object(e));
        }
        return out;
    });
    auto dict_cls = vm.register_native_class("flash.utils", "Dictionary", obj_cls);
    dict_cls->is_dictionary_class = true;
    auto proxy_cls = vm.register_native_class("flash.utils", "Proxy", obj_cls);
    vm.add_native_method(proxy_cls, "getProperty", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(proxy_cls, "setProperty", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(proxy_cls, "hasProperty", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(proxy_cls, "deleteProperty", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_bool(false);
    });
    vm.add_native_method(proxy_cls, "nextNameIndex", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_int(0);
    });
    vm.add_native_method(proxy_cls, "nextName", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(proxy_cls, "nextValue", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    auto timer_cls = vm.register_native_class("flash.utils", "Timer", ed_cls);
    timer_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            if (!args.empty()) self.obj->timer_delay_ms = args[0].to_number();
            if (args.size() > 1) self.obj->timer_repeat = args[1].to_int();
        }
        return self;
    };
    vm.add_native_method(timer_cls, "start", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->timer_running = true;
            self.obj->timer_last_tick_ms = static_cast<double>(now_ms());
            v.register_timer(self.obj);
        }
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

    // flash.filters (full properties + clone)
    auto bf_cls = vm.register_native_class("flash.filters", "BitmapFilter", obj_cls);
    vm.add_native_method(bf_cls, "clone", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->cls) return Avm2Value::make_null();
        auto copy = v.create_object(self.obj->cls);
        copy->props = self.obj->props;
        return Avm2Value::make_object(copy);
    });
    auto glow_cls = vm.register_native_class("flash.filters", "GlowFilter", bf_cls);
    glow_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["color"] = args.size() > 0 ? args[0] : Avm2Value::make_uint(0xFF0000u);
            self.obj->props["alpha"] = args.size() > 1 ? args[1] : Avm2Value::make_number(1.0);
            self.obj->props["blurX"] = args.size() > 2 ? args[2] : Avm2Value::make_number(6.0);
            self.obj->props["blurY"] = args.size() > 3 ? args[3] : Avm2Value::make_number(6.0);
            self.obj->props["strength"] = args.size() > 4 ? args[4] : Avm2Value::make_number(2.0);
            self.obj->props["quality"] = args.size() > 5 ? args[5] : Avm2Value::make_int(1);
            self.obj->props["inner"] = args.size() > 6 ? args[6] : Avm2Value::make_bool(false);
            self.obj->props["knockout"] = args.size() > 7 ? args[7] : Avm2Value::make_bool(false);
        }
        return self;
    };
    auto ds_cls = vm.register_native_class("flash.filters", "DropShadowFilter", bf_cls);
    ds_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["distance"] = args.size() > 0 ? args[0] : Avm2Value::make_number(4.0);
            self.obj->props["angle"] = args.size() > 1 ? args[1] : Avm2Value::make_number(45.0);
            self.obj->props["color"] = args.size() > 2 ? args[2] : Avm2Value::make_uint(0u);
            self.obj->props["alpha"] = args.size() > 3 ? args[3] : Avm2Value::make_number(1.0);
            self.obj->props["blurX"] = args.size() > 4 ? args[4] : Avm2Value::make_number(4.0);
            self.obj->props["blurY"] = args.size() > 5 ? args[5] : Avm2Value::make_number(4.0);
            self.obj->props["strength"] = args.size() > 6 ? args[6] : Avm2Value::make_number(1.0);
            self.obj->props["quality"] = args.size() > 7 ? args[7] : Avm2Value::make_int(1);
            self.obj->props["inner"] = args.size() > 8 ? args[8] : Avm2Value::make_bool(false);
            self.obj->props["knockout"] = args.size() > 9 ? args[9] : Avm2Value::make_bool(false);
            self.obj->props["hideObject"] = args.size() > 10 ? args[10] : Avm2Value::make_bool(false);
        }
        return self;
    };
    auto blur_cls = vm.register_native_class("flash.filters", "BlurFilter", bf_cls);
    blur_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["blurX"] = args.size() > 0 ? args[0] : Avm2Value::make_number(4.0);
            self.obj->props["blurY"] = args.size() > 1 ? args[1] : Avm2Value::make_number(4.0);
            self.obj->props["quality"] = args.size() > 2 ? args[2] : Avm2Value::make_int(1);
        }
        return self;
    };
    auto cmf_cls = vm.register_native_class("flash.filters", "ColorMatrixFilter", bf_cls);
    cmf_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["matrix"] = args.size() > 0 ? args[0] : Avm2Value::make_object(v.create_array({}));
        }
        return self;
    };
    auto bevel_cls = vm.register_native_class("flash.filters", "BevelFilter", bf_cls);
    bevel_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["distance"] = args.size() > 0 ? args[0] : Avm2Value::make_number(4.0);
            self.obj->props["angle"] = args.size() > 1 ? args[1] : Avm2Value::make_number(45.0);
            self.obj->props["highlightColor"] = args.size() > 2 ? args[2] : Avm2Value::make_uint(0xFFFFFFu);
            self.obj->props["highlightAlpha"] = args.size() > 3 ? args[3] : Avm2Value::make_number(1.0);
            self.obj->props["shadowColor"] = args.size() > 4 ? args[4] : Avm2Value::make_uint(0u);
            self.obj->props["shadowAlpha"] = args.size() > 5 ? args[5] : Avm2Value::make_number(1.0);
            self.obj->props["blurX"] = args.size() > 6 ? args[6] : Avm2Value::make_number(4.0);
            self.obj->props["blurY"] = args.size() > 7 ? args[7] : Avm2Value::make_number(4.0);
            self.obj->props["strength"] = args.size() > 8 ? args[8] : Avm2Value::make_number(1.0);
            self.obj->props["quality"] = args.size() > 9 ? args[9] : Avm2Value::make_int(1);
            self.obj->props["type"] = args.size() > 10 ? args[10] : Avm2Value::make_string("inner");
            self.obj->props["knockout"] = args.size() > 11 ? args[11] : Avm2Value::make_bool(false);
        }
        return self;
    };
    auto conv_cls = vm.register_native_class("flash.filters", "ConvolutionFilter", bf_cls);
    conv_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["matrixX"] = args.size() > 0 ? args[0] : Avm2Value::make_number(0.0);
            self.obj->props["matrixY"] = args.size() > 1 ? args[1] : Avm2Value::make_number(0.0);
            self.obj->props["matrix"] = args.size() > 2 ? args[2] : Avm2Value::make_object(v.create_array({}));
            self.obj->props["divisor"] = args.size() > 3 ? args[3] : Avm2Value::make_number(1.0);
            self.obj->props["bias"] = args.size() > 4 ? args[4] : Avm2Value::make_number(0.0);
            self.obj->props["preserveAlpha"] = args.size() > 5 ? args[5] : Avm2Value::make_bool(true);
            self.obj->props["clamp"] = args.size() > 6 ? args[6] : Avm2Value::make_bool(true);
            self.obj->props["color"] = args.size() > 7 ? args[7] : Avm2Value::make_uint(0u);
            self.obj->props["alpha"] = args.size() > 8 ? args[8] : Avm2Value::make_number(0.0);
        }
        return self;
    };
    vm.register_native_class("flash.filters", "GradientGlowFilter", bf_cls);
    vm.register_native_class("flash.filters", "GradientBevelFilter", bf_cls);
    vm.register_native_class("flash.filters", "DisplacementMapFilter", bf_cls);
    vm.register_native_class("flash.filters", "BitmapFilterQuality", obj_cls);
    vm.register_native_class("flash.filters", "BitmapFilterType", obj_cls);

    // flash.errors
    auto err_base = vm.find_class("Error");
    for (const char *ename : {"IllegalOperationError", "IOError", "EOFError",
                              "MemoryError", "ScriptTimeoutError",
                              "StackOverflowError", "InvalidSWFError"}) {
        auto ec = vm.register_native_class("flash.errors", ename, err_base ? err_base : obj_cls);
        ec->native_ctor = [ename](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
            if (self.obj) {
                self.obj->props["name"] = Avm2Value::make_string(ename);
                self.obj->props["message"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
                self.obj->props["errorID"] = args.size() > 1 ? args[1] : Avm2Value::make_int(0);
            }
            return self;
        };
    }

    // flash.accessibility
    auto acc_cls = vm.register_native_class("flash.accessibility", "Accessibility", obj_cls);
    acc_cls->static_object->props["active"] = Avm2Value::make_bool(false);
    vm.add_native_static_method(acc_cls, "updateProperties", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    auto accp_cls = vm.register_native_class("flash.accessibility", "AccessibilityProperties", obj_cls);
    accp_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["name"] = Avm2Value::make_string("");
            self.obj->props["description"] = Avm2Value::make_string("");
            self.obj->props["shortcut"] = Avm2Value::make_string("");
            self.obj->props["silent"] = Avm2Value::make_bool(false);
            self.obj->props["forceSimple"] = Avm2Value::make_bool(false);
            self.obj->props["noAutoLabeling"] = Avm2Value::make_bool(false);
        }
        return self;
    };

    // flash.xml
    auto xmlnode_cls = vm.register_native_class("flash.xml", "XMLNode", obj_cls);
    xmlnode_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["nodeType"] = args.size() > 0 ? args[0] : Avm2Value::make_uint(1u);
            self.obj->props["nodeValue"] = args.size() > 1 ? args[1] : Avm2Value::make_null();
            self.obj->props["nodeName"] = Avm2Value::make_null();
            self.obj->props["firstChild"] = Avm2Value::make_null();
            self.obj->props["lastChild"] = Avm2Value::make_null();
            self.obj->props["parentNode"] = Avm2Value::make_null();
            self.obj->props["nextSibling"] = Avm2Value::make_null();
            self.obj->props["previousSibling"] = Avm2Value::make_null();
            self.obj->props["childNodes"] = Avm2Value::make_object(v.create_array({}));
            self.obj->props["attributes"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        }
        return self;
    };
    vm.add_native_method(xmlnode_cls, "appendChild", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty() && args[0].obj) {
            auto cit = self.obj->props.find("childNodes");
            if (cit != self.obj->props.end() && cit->second.obj && cit->second.obj->is_array) {
                auto &arr = cit->second.obj->array_items;
                if (!arr.empty() && arr.back().obj) {
                    arr.back().obj->props["nextSibling"] = args[0];
                    args[0].obj->props["previousSibling"] = arr.back();
                } else {
                    self.obj->props["firstChild"] = args[0];
                }
                args[0].obj->props["parentNode"] = self;
                arr.push_back(args[0]);
                self.obj->props["lastChild"] = args[0];
            }
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(xmlnode_cls, "hasChildNodes", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj) return Avm2Value::make_bool(false);
        auto cit = self.obj->props.find("childNodes");
        return Avm2Value::make_bool(cit != self.obj->props.end() && cit->second.obj &&
                                    cit->second.obj->is_array && !cit->second.obj->array_items.empty());
    });
    vm.add_native_method(xmlnode_cls, "removeNode", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->props["parentNode"] = Avm2Value::make_null();
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(xmlnode_cls, "cloneNode", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj || !self.obj->cls) return Avm2Value::make_null();
        auto c = v.create_object(self.obj->cls);
        c->props = self.obj->props;
        return Avm2Value::make_object(c);
    });
    auto xmldoc_cls = vm.register_native_class("flash.xml", "XMLDocument", xmlnode_cls);
    xmldoc_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["nodeType"] = Avm2Value::make_uint(1u);
            self.obj->props["ignoreWhite"] = Avm2Value::make_bool(false);
            self.obj->props["childNodes"] = Avm2Value::make_object(v.create_array({}));
            self.obj->props["attributes"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        }
        return self;
    };
    vm.add_native_method(xmldoc_cls, "parseXML", [xmlnode_cls](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (!self.obj || args.empty()) return Avm2Value::make_undefined();
        const std::string src = args[0].to_string();
        bool ignore_white = false;
        if (auto iwit = self.obj->props.find("ignoreWhite"); iwit != self.obj->props.end())
            ignore_white = iwit->second.to_bool();
        auto make_node = [&](uint32_t type, const std::string &name, const std::string &val) {
            auto n = v.create_object(xmlnode_cls);
            n->props["nodeType"] = Avm2Value::make_uint(type);
            n->props["nodeName"] = type == 1 ? Avm2Value::make_string(name) : Avm2Value::make_null();
            n->props["nodeValue"] = type == 3 ? Avm2Value::make_string(val) : Avm2Value::make_null();
            n->props["firstChild"] = Avm2Value::make_null();
            n->props["lastChild"] = Avm2Value::make_null();
            n->props["parentNode"] = Avm2Value::make_null();
            n->props["nextSibling"] = Avm2Value::make_null();
            n->props["previousSibling"] = Avm2Value::make_null();
            n->props["childNodes"] = Avm2Value::make_object(v.create_array({}));
            n->props["attributes"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
            return n;
        };
        auto append = [&](const std::shared_ptr<Avm2Object> &parent, const std::shared_ptr<Avm2Object> &child) {
            auto &arr = parent->props["childNodes"].obj->array_items;
            Avm2Value cv = Avm2Value::make_object(child);
            if (!arr.empty() && arr.back().obj) {
                arr.back().obj->props["nextSibling"] = cv;
                child->props["previousSibling"] = arr.back();
            } else {
                parent->props["firstChild"] = cv;
            }
            child->props["parentNode"] = Avm2Value::make_object(parent);
            arr.push_back(cv);
            parent->props["lastChild"] = cv;
        };
        auto decode_entities = [](const std::string &in) {
            std::string out;
            out.reserve(in.size());
            for (size_t i = 0; i < in.size(); ++i) {
                if (in[i] == '&') {
                    if (in.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 3; continue; }
                    if (in.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 3; continue; }
                    if (in.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 4; continue; }
                    if (in.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 5; continue; }
                    if (in.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 5; continue; }
                }
                out.push_back(in[i]);
            }
            return out;
        };
        // Reset root document children
        self.obj->props["childNodes"] = Avm2Value::make_object(v.create_array({}));
        self.obj->props["firstChild"] = Avm2Value::make_null();
        self.obj->props["lastChild"] = Avm2Value::make_null();
        std::vector<std::shared_ptr<Avm2Object>> stack = {self.obj};
        size_t pos = 0;
        int safety = 0;
        while (pos < src.size() && safety++ < 4096) {
            size_t lt = src.find('<', pos);
            if (lt == std::string::npos) {
                std::string text = src.substr(pos);
                bool all_ws = text.find_first_not_of(" \t\r\n") == std::string::npos;
                if (!text.empty() && !(ignore_white && all_ws) && !stack.empty())
                    append(stack.back(), make_node(3, "", decode_entities(text)));
                break;
            }
            if (lt > pos) {
                std::string text = src.substr(pos, lt - pos);
                bool all_ws = text.find_first_not_of(" \t\r\n") == std::string::npos;
                if (!text.empty() && !(ignore_white && all_ws) && !stack.empty())
                    append(stack.back(), make_node(3, "", decode_entities(text)));
            }
            if (src.compare(lt, 4, "<!--") == 0) {
                size_t end = src.find("-->", lt + 4);
                pos = end == std::string::npos ? src.size() : end + 3;
                continue;
            }
            if (src.compare(lt, 2, "<?") == 0) {
                size_t end = src.find("?>", lt + 2);
                pos = end == std::string::npos ? src.size() : end + 2;
                continue;
            }
            size_t gt = src.find('>', lt + 1);
            if (gt == std::string::npos) break;
            if (lt + 1 < gt && src[lt + 1] == '/') {
                if (stack.size() > 1) stack.pop_back();
                pos = gt + 1;
                continue;
            }
            bool self_close = (gt > lt + 1 && src[gt - 1] == '/');
            std::string inner = src.substr(lt + 1, gt - lt - 1 - (self_close ? 1 : 0));
            size_t sp = inner.find_first_of(" \t\r\n");
            std::string tag = sp == std::string::npos ? inner : inner.substr(0, sp);
            auto elem = make_node(1, tag, "");
            if (sp != std::string::npos) {
                size_t ap = sp;
                auto attrs = elem->props["attributes"].obj;
                while (ap < inner.size()) {
                    ap = inner.find_first_not_of(" \t\r\n", ap);
                    if (ap == std::string::npos) break;
                    size_t eq = inner.find('=', ap);
                    if (eq == std::string::npos) break;
                    std::string ak = inner.substr(ap, eq - ap);
                    while (!ak.empty() && (ak.back() == ' ' || ak.back() == '\t')) ak.pop_back();
                    size_t qstart = inner.find_first_of("\"'", eq + 1);
                    if (qstart == std::string::npos) break;
                    char qch = inner[qstart];
                    size_t qend = inner.find(qch, qstart + 1);
                    if (qend == std::string::npos) break;
                    attrs->props[ak] = Avm2Value::make_string(decode_entities(inner.substr(qstart + 1, qend - qstart - 1)));
                    ap = qend + 1;
                }
            }
            append(stack.back(), elem);
            if (!self_close && stack.size() < 64) stack.push_back(elem);
            pos = gt + 1;
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(xmldoc_cls, "createElement", [xmlnode_cls](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        auto n = v.create_object(xmlnode_cls);
        n->props["nodeType"] = Avm2Value::make_uint(1u);
        n->props["nodeName"] = args.empty() ? Avm2Value::make_null() : args[0];
        n->props["childNodes"] = Avm2Value::make_object(v.create_array({}));
        n->props["attributes"] = Avm2Value::make_object(v.create_object(v.find_class("Object")));
        return Avm2Value::make_object(n);
    });
    vm.add_native_method(xmldoc_cls, "createTextNode", [xmlnode_cls](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        auto n = v.create_object(xmlnode_cls);
        n->props["nodeType"] = Avm2Value::make_uint(3u);
        n->props["nodeValue"] = args.empty() ? Avm2Value::make_string("") : args[0];
        return Avm2Value::make_object(n);
    });

    // flash.printing
    auto pj_cls = vm.register_native_class("flash.printing", "PrintJob", ed_cls);
    vm.add_native_method(pj_cls, "start", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_bool(false); });
    vm.add_native_method(pj_cls, "addPage", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    vm.add_native_method(pj_cls, "send", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    vm.register_native_class("flash.printing", "PrintJobOptions", obj_cls);
    auto pjo_cls = vm.register_native_class("flash.printing", "PrintJobOrientation", obj_cls);
    pjo_cls->static_object->props["LANDSCAPE"] = Avm2Value::make_string("landscape");
    pjo_cls->static_object->props["PORTRAIT"] = Avm2Value::make_string("portrait");

    // Offline stubs: flash.net, flash.external, flash.system
    auto url_request_cls = vm.register_native_class("flash.net", "URLRequest", obj_cls);
    url_request_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["url"] = Avm2Value::make_string(args.empty() ? "" : args[0].to_string());
            self.obj->props["method"] = Avm2Value::make_string("GET");
            self.obj->props["data"] = Avm2Value::make_undefined();
        }
        return self;
    };
    auto urm_cls = vm.register_native_class("flash.net", "URLRequestMethod", obj_cls);
    urm_cls->static_object->props["GET"] = Avm2Value::make_string("GET");
    urm_cls->static_object->props["POST"] = Avm2Value::make_string("POST");
    auto urlv_cls = vm.register_native_class("flash.net", "URLVariables", obj_cls);
    urlv_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            std::string qs = args[0].to_string();
            size_t start = 0;
            while (start < qs.size()) {
                size_t amp = qs.find('&', start);
                std::string pair = qs.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
                size_t eq = pair.find('=');
                if (eq != std::string::npos) {
                    self.obj->props[pair.substr(0, eq)] = Avm2Value::make_string(pair.substr(eq + 1));
                }
                if (amp == std::string::npos) break;
                start = amp + 1;
            }
        }
        return self;
    };
    vm.add_native_method(urlv_cls, "toString", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (!self.obj) return Avm2Value::make_string("");
        auto encode_component = [](const std::string &value) {
            static constexpr char hex[] = "0123456789ABCDEF";
            std::string out;
            out.reserve(value.size());
            for (unsigned char c : value) {
                const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
                if (safe) out.push_back(static_cast<char>(c));
                else if (c == ' ') out.push_back('+');
                else {
                    out.push_back('%');
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 0x0F]);
                }
            }
            return out;
        };
        std::string out;
        for (const auto &entry : self.obj->props) {
            if (!out.empty()) out.push_back('&');
            out += encode_component(entry.first);
            out.push_back('=');
            out += encode_component(entry.second.to_string());
        }
        return Avm2Value::make_string(out);
    });
    auto ad_cls = vm.register_native_class("flash.system", "ApplicationDomain", obj_cls);
    vm.add_native_method(ad_cls, "hasDefinition", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_bool(!args.empty() && v.resolve_class(args[0].to_string()) != nullptr);
    });
    vm.add_native_method(ad_cls, "getDefinition", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        if (!args.empty()) {
            if (auto c = v.resolve_class(args[0].to_string())) return Avm2Value::make_class(c);
        }
        return Avm2Value::make_null();
    });
    ad_cls->static_object->props["currentDomain"] = Avm2Value::make_object(vm.create_object(ad_cls));
    auto urll_cls = vm.register_native_class("flash.net", "URLLoader", ed_cls);
    urll_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["data"] = Avm2Value::make_undefined();
            self.obj->props["bytesLoaded"] = Avm2Value::make_int(0);
            self.obj->props["bytesTotal"] = Avm2Value::make_int(0);
            self.obj->props["dataFormat"] = Avm2Value::make_string("text");
        }
        return self;
    };
    vm.add_native_method(urll_cls, "load", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && !args.empty()) {
            const Avm2Value request_url = v.get_property(args[0], "url");
            const std::string url = request_url.type == Avm2ValueType::Undefined
                ? args[0].to_string() : request_url.to_string();
            v.log_debug("URLLoader.load requested: " + url);
            if (!url.empty()) {
                std::vector<uint8_t> raw;
                if (v.read_local_asset(url, raw)) {
                    const uint32_t sz = static_cast<uint32_t>(raw.size());
                    self.obj->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                    self.obj->props["bytesTotal"] = Avm2Value::make_uint(sz);
                    auto fmt_it = self.obj->props.find("dataFormat");
                    const bool is_binary = fmt_it != self.obj->props.end() &&
                        fmt_it->second.to_string() == "binary";
                    if (is_binary) {
                        auto ba = v.create_object(v.find_class("flash.utils.ByteArray"));
                        if (ba) {
                            ba->is_byte_array = true;
                            ba->bytes = std::move(raw);
                            ba->byte_pos = 0;
                            self.obj->props["data"] = Avm2Value::make_object(ba);
                        }
                    } else {
                        self.obj->props["data"] = Avm2Value::make_string(
                            std::string(reinterpret_cast<const char *>(raw.data()), raw.size()));
                    }
                    auto progress = v.create_event("progress");
                    progress->props["bytesLoaded"] = Avm2Value::make_uint(sz);
                    progress->props["bytesTotal"] = Avm2Value::make_uint(sz);
                    v.queue_event(self.obj, "progress", progress);
                    v.queue_event(self.obj, "complete");
                    v.log_debug("URLLoader.load completed (" + std::to_string(sz) + " bytes)");
                    return Avm2Value::make_undefined();
                }
            }
        }
        v.record_compat("AVM2.offline_stub:URLLoader.load");
        v.log_debug("URLLoader.load failed: local resource missing or remote network unavailable");
        if (self.obj) {
            auto io_ev = v.create_object(v.find_class("flash.events.IOErrorEvent"));
            if (io_ev) io_ev->props["text"] = Avm2Value::make_string("Offline stub");
            v.queue_event(self.obj, "ioError", io_ev);
        }
        return Avm2Value::make_undefined();
    });
    auto navigate_fn = std::make_shared<Avm2Function>();
    navigate_fn->name = "navigateToURL";
    navigate_fn->is_native = true;
    navigate_fn->native_fn = [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        std::string url;
        if (!args.empty()) {
            const Avm2Value request_url = v.get_property(args[0], "url");
            url = request_url.type == Avm2ValueType::Undefined
                ? args[0].to_string() : request_url.to_string();
        }
        v.record_compat("AVM2.offline_stub:navigateToURL:" + url);
        return Avm2Value::make_undefined();
    };
    vm.global()->props["navigateToURL"] = Avm2Value::make_function(navigate_fn);
    auto so_cls = vm.register_native_class("flash.net", "SharedObject", ed_cls);
    vm.add_native_static_method(so_cls, "getLocal", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        auto so = v.create_object(v.find_class("flash.net.SharedObject"));
        auto data = v.create_object(v.find_class("Object"));
        std::string key = "as3-" + (args.empty() ? std::string("default") : args[0].to_string());
        if (v.save_reader) {
            std::vector<uint8_t> raw;
            if (v.save_reader(key, raw) && raw.size() >= 6 && std::memcmp(raw.data(), "F3DAMF", 6) == 0) {
                size_t pos = 6;
                auto read_u32 = [&]() -> uint32_t {
                    if (pos + 4 > raw.size()) return 0;
                    uint32_t x = static_cast<uint32_t>(raw[pos]) |
                                 (static_cast<uint32_t>(raw[pos + 1]) << 8) |
                                 (static_cast<uint32_t>(raw[pos + 2]) << 16) |
                                 (static_cast<uint32_t>(raw[pos + 3]) << 24);
                    pos += 4;
                    return x;
                };
                auto read_str = [&]() -> std::string {
                    uint32_t len = read_u32();
                    if (pos + len > raw.size()) { pos = raw.size(); return ""; }
                    std::string s(reinterpret_cast<const char *>(raw.data() + pos), len);
                    pos += len;
                    return s;
                };
                std::function<Avm2Value(int)> decode = [&](int depth) -> Avm2Value {
                    if (depth > 8 || pos >= raw.size()) return Avm2Value::make_undefined();
                    uint8_t tag = raw[pos++];
                    switch (tag) {
                        case 0: return Avm2Value::make_undefined();
                        case 1: return Avm2Value::make_null();
                        case 2: return Avm2Value::make_bool(false);
                        case 3: return Avm2Value::make_bool(true);
                        case 4: return Avm2Value::make_int(static_cast<int32_t>(read_u32()));
                        case 5: {
                            if (pos + 8 > raw.size()) return Avm2Value::make_number(0.0);
                            double d = 0.0; std::memcpy(&d, raw.data() + pos, 8); pos += 8;
                            return Avm2Value::make_number(d);
                        }
                        case 6: return Avm2Value::make_string(read_str());
                        case 7: { // Array
                            uint32_t n = read_u32();
                            std::vector<Avm2Value> items;
                            items.reserve(std::min<uint32_t>(n, 4096));
                            for (uint32_t i = 0; i < n && pos < raw.size(); ++i) items.push_back(decode(depth + 1));
                            return Avm2Value::make_object(v.create_array(std::move(items)));
                        }
                        case 8: { // Object
                            uint32_t n = read_u32();
                            auto o = v.create_object(v.find_class("Object"));
                            for (uint32_t i = 0; i < n && pos < raw.size(); ++i) {
                                std::string k = read_str();
                                o->props[k] = decode(depth + 1);
                            }
                            return Avm2Value::make_object(o);
                        }
                        default: return Avm2Value::make_undefined();
                    }
                };
                Avm2Value decoded = decode(0);
                if (decoded.type == Avm2ValueType::Object && decoded.obj) data = decoded.obj;
            }
        }
        so->props["data"] = Avm2Value::make_object(data);
        so->name = key;
        return Avm2Value::make_object(so);
    });
    vm.add_native_method(so_cls, "flush", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj && v.save_writer) {
            auto it = self.obj->props.find("data");
            if (it != self.obj->props.end() && it->second.obj) {
                std::vector<uint8_t> out = {'F', '3', 'D', 'A', 'M', 'F'};
                auto write_u32 = [&](uint32_t x) {
                    out.push_back(static_cast<uint8_t>(x & 0xFF));
                    out.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
                    out.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
                    out.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
                };
                auto write_str = [&](const std::string &s) {
                    write_u32(static_cast<uint32_t>(s.size()));
                    out.insert(out.end(), s.begin(), s.end());
                };
                std::function<void(const Avm2Value &, int)> encode = [&](const Avm2Value &val, int depth) {
                    if (depth > 8 || out.size() > 60000) { out.push_back(0); return; }
                    switch (val.type) {
                        case Avm2ValueType::Undefined: out.push_back(0); break;
                        case Avm2ValueType::Null: out.push_back(1); break;
                        case Avm2ValueType::Bool: out.push_back(val.num.b ? 3 : 2); break;
                        case Avm2ValueType::Int: out.push_back(4); write_u32(static_cast<uint32_t>(val.num.i)); break;
                        case Avm2ValueType::UInt: out.push_back(4); write_u32(val.num.u); break;
                        case Avm2ValueType::Number: {
                            out.push_back(5);
                            const uint8_t *p = reinterpret_cast<const uint8_t *>(&val.num.d);
                            out.insert(out.end(), p, p + 8);
                            break;
                        }
                        case Avm2ValueType::String: out.push_back(6); write_str(val.str); break;
                        case Avm2ValueType::Object:
                            if (!val.obj) { out.push_back(1); break; }
                            if (val.obj->is_array) {
                                out.push_back(7);
                                write_u32(static_cast<uint32_t>(val.obj->array_items.size()));
                                for (const auto &item : val.obj->array_items) encode(item, depth + 1);
                            } else {
                                out.push_back(8);
                                write_u32(static_cast<uint32_t>(val.obj->props.size()));
                                for (const auto &kv : val.obj->props) {
                                    write_str(kv.first);
                                    encode(kv.second, depth + 1);
                                }
                            }
                            break;
                        default: out.push_back(0); break;
                    }
                };
                encode(it->second, 0);
                v.save_writer(self.obj->name, out.data(), out.size());
            }
        }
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
    vm.add_native_static_method(sec_cls, "loadPolicyFile", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) { return Avm2Value::make_undefined(); });
    auto cap_cls = vm.register_native_class("flash.system", "Capabilities", obj_cls);
    cap_cls->static_object->props["playerType"] = Avm2Value::make_string("StandAlone");
    cap_cls->static_object->props["language"] = Avm2Value::make_string("fr");
    cap_cls->static_object->props["version"] = Avm2Value::make_string("F3D 11,0,0,0");
    cap_cls->static_object->props["os"] = Avm2Value::make_string("Windows 10");
    cap_cls->static_object->props["manufacturer"] = Avm2Value::make_string("Adobe Windows");
    cap_cls->static_object->props["screenResolutionX"] = Avm2Value::make_number(1280.0);
    cap_cls->static_object->props["screenResolutionY"] = Avm2Value::make_number(720.0);
    cap_cls->static_object->props["screenDPI"] = Avm2Value::make_number(96.0);
    cap_cls->static_object->props["pixelAspectRatio"] = Avm2Value::make_number(1.0);
    cap_cls->static_object->props["isDebugger"] = Avm2Value::make_bool(false);
    cap_cls->static_object->props["hasAudio"] = Avm2Value::make_bool(true);
    cap_cls->static_object->props["hasMP3"] = Avm2Value::make_bool(true);
    cap_cls->static_object->props["avHardwareDisable"] = Avm2Value::make_bool(true);
    cap_cls->static_object->props["localFileReadDisable"] = Avm2Value::make_bool(false);

    // fl.transitions
    auto tween_cls = vm.register_native_class("fl.transitions", "Tween", ed_cls);
    tween_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() >= 5) {
            // Jump directly to final value so menus/transitions never stall
            v.set_property(args[0], args[1].to_string(), args[4]);
            self.obj->props["finish"] = args[4];
            self.obj->props["position"] = args[4];
        }
        return self;
    };
    for (const char *m : {"start", "stop", "rewind", "fforward", "resume"}) {
        vm.add_native_method(tween_cls, m, [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
            return Avm2Value::make_undefined();
        });
    }
    vm.register_native_class("fl.transitions", "TweenEvent", ev_cls);
    vm.register_native_class("fl.transitions.easing", "None", obj_cls);
    vm.register_native_class("fl.transitions.easing", "Regular", obj_cls);

    // Additional flash.* constant/API classes used by AS3 games
    auto bdc_cls = vm.register_native_class("flash.display", "BitmapDataChannel", obj_cls);
    bdc_cls->static_object->props["RED"] = Avm2Value::make_uint(1u);
    bdc_cls->static_object->props["GREEN"] = Avm2Value::make_uint(2u);
    bdc_cls->static_object->props["BLUE"] = Avm2Value::make_uint(4u);
    bdc_cls->static_object->props["ALPHA"] = Avm2Value::make_uint(8u);

    auto caps_cls = vm.register_native_class("flash.display", "CapsStyle", obj_cls);
    caps_cls->static_object->props["NONE"] = Avm2Value::make_string("none");
    caps_cls->static_object->props["ROUND"] = Avm2Value::make_string("round");
    caps_cls->static_object->props["SQUARE"] = Avm2Value::make_string("square");

    auto joint_cls = vm.register_native_class("flash.display", "JointStyle", obj_cls);
    joint_cls->static_object->props["BEVEL"] = Avm2Value::make_string("bevel");
    joint_cls->static_object->props["MITER"] = Avm2Value::make_string("miter");
    joint_cls->static_object->props["ROUND"] = Avm2Value::make_string("round");

    auto frame_label_cls = vm.register_native_class("flash.display", "FrameLabel", ed_cls);
    frame_label_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["name"] = args.size() > 0 ? args[0] : Avm2Value::make_string("");
            self.obj->props["frame"] = args.size() > 1 ? Avm2Value::make_int(args[1].to_int()) : Avm2Value::make_int(1);
        }
        return self;
    };

    auto scene_cls = vm.register_native_class("flash.display", "Scene", obj_cls);
    scene_cls->native_ctor = [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["name"] = args.size() > 0 ? args[0] : Avm2Value::make_string("");
            self.obj->props["labels"] = args.size() > 1 ? args[1] : Avm2Value::make_object(v.create_array({}));
            self.obj->props["numFrames"] = args.size() > 2 ? Avm2Value::make_int(args[2].to_int()) : Avm2Value::make_int(1);
        }
        return self;
    };

    auto err_ev_cls = vm.register_native_class("flash.events", "ErrorEvent", ev_cls);
    err_ev_cls->static_object->props["ERROR"] = Avm2Value::make_string("error");
    err_ev_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["type"] = args.size() > 0 ? args[0] : Avm2Value::make_string("error");
            self.obj->props["bubbles"] = args.size() > 1 ? Avm2Value::make_bool(args[1].to_bool()) : Avm2Value::make_bool(false);
            self.obj->props["cancelable"] = args.size() > 2 ? Avm2Value::make_bool(args[2].to_bool()) : Avm2Value::make_bool(false);
            self.obj->props["text"] = args.size() > 3 ? args[3] : Avm2Value::make_string("");
            self.obj->props["errorID"] = args.size() > 4 ? Avm2Value::make_int(args[4].to_int()) : Avm2Value::make_int(0);
        }
        return self;
    };

    auto http_ev_cls = vm.register_native_class("flash.events", "HTTPStatusEvent", ev_cls);
    http_ev_cls->static_object->props["HTTP_STATUS"] = Avm2Value::make_string("httpStatus");
    http_ev_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["type"] = args.size() > 0 ? args[0] : Avm2Value::make_string("httpStatus");
            self.obj->props["bubbles"] = args.size() > 1 ? Avm2Value::make_bool(args[1].to_bool()) : Avm2Value::make_bool(false);
            self.obj->props["cancelable"] = args.size() > 2 ? Avm2Value::make_bool(args[2].to_bool()) : Avm2Value::make_bool(false);
            self.obj->props["status"] = args.size() > 3 ? Avm2Value::make_int(args[3].to_int()) : Avm2Value::make_int(0);
        }
        return self;
    };

    auto lc_cls = vm.register_native_class("flash.net", "LocalConnection", ed_cls);
    lc_cls->static_object->props["isSupported"] = Avm2Value::make_bool(false);
    lc_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["client"] = self;
            self.obj->props["domain"] = Avm2Value::make_string("localhost");
        }
        return self;
    };
    vm.add_native_method(lc_cls, "connect", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(lc_cls, "send", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &args) {
        std::string nm = args.empty() ? "" : args[0].to_string();
        v.record_compat("AVM2.offline_stub:LocalConnection.send(" + nm + ")");
        return Avm2Value::make_undefined();
    });
    for (const char *m : {"close", "allowDomain", "allowInsecureDomain"}) {
        vm.add_native_method(lc_cls, m, [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
            return Avm2Value::make_undefined();
        });
    }

    auto nc_cls = vm.register_native_class("flash.net", "NetConnection", ed_cls);
    nc_cls->static_object->props["defaultObjectEncoding"] = Avm2Value::make_uint(3u);
    nc_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) {
            self.obj->props["connected"] = Avm2Value::make_bool(false);
            self.obj->props["client"] = self;
            self.obj->props["objectEncoding"] = Avm2Value::make_uint(3u);
            self.obj->props["uri"] = Avm2Value::make_null();
            self.obj->props["proxyType"] = Avm2Value::make_string("none");
        }
        return self;
    };
    vm.add_native_method(nc_cls, "connect", [](Avm2VM &v, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            const bool is_local = args.empty() || args[0].is_null_or_undefined();
            self.obj->props["connected"] = Avm2Value::make_bool(is_local);
            if (!is_local) v.record_compat("AVM2.offline_stub:NetConnection.connect");
        }
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(nc_cls, "close", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &) {
        if (self.obj) self.obj->props["connected"] = Avm2Value::make_bool(false);
        return Avm2Value::make_undefined();
    });
    vm.add_native_method(nc_cls, "call", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        v.record_compat("AVM2.offline_stub:NetConnection.call");
        return Avm2Value::make_undefined();
    });

    auto obj_enc_cls = vm.register_native_class("flash.net", "ObjectEncoding", obj_cls);
    obj_enc_cls->static_object->props["AMF0"] = Avm2Value::make_uint(0u);
    obj_enc_cls->static_object->props["AMF3"] = Avm2Value::make_uint(3u);
    obj_enc_cls->static_object->props["DEFAULT"] = Avm2Value::make_uint(3u);

    auto resp_cls = vm.register_native_class("flash.net", "Responder", obj_cls);
    resp_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["result"] = args.size() > 0 ? args[0] : Avm2Value::make_null();
            self.obj->props["status"] = args.size() > 1 ? args[1] : Avm2Value::make_null();
        }
        return self;
    };

    auto so_flush_cls = vm.register_native_class("flash.net", "SharedObjectFlushStatus", obj_cls);
    so_flush_cls->static_object->props["FLUSHED"] = Avm2Value::make_string("flushed");
    so_flush_cls->static_object->props["PENDING"] = Avm2Value::make_string("pending");

    auto url_fmt_cls = vm.register_native_class("flash.net", "URLLoaderDataFormat", obj_cls);
    url_fmt_cls->static_object->props["BINARY"] = Avm2Value::make_string("binary");
    url_fmt_cls->static_object->props["TEXT"] = Avm2Value::make_string("text");
    url_fmt_cls->static_object->props["VARIABLES"] = Avm2Value::make_string("variables");

    auto url_hdr_cls = vm.register_native_class("flash.net", "URLRequestHeader", obj_cls);
    url_hdr_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["name"] = args.size() > 0 ? args[0] : Avm2Value::make_string("");
            self.obj->props["value"] = args.size() > 1 ? args[1] : Avm2Value::make_string("");
        }
        return self;
    };

    auto lctx_cls = vm.register_native_class("flash.system", "LoaderContext", obj_cls);
    lctx_cls->native_ctor = [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj) {
            self.obj->props["checkPolicyFile"] = args.size() > 0 ? Avm2Value::make_bool(args[0].to_bool()) : Avm2Value::make_bool(false);
            self.obj->props["applicationDomain"] = args.size() > 1 ? args[1] : Avm2Value::make_null();
            self.obj->props["securityDomain"] = args.size() > 2 ? args[2] : Avm2Value::make_null();
            self.obj->props["allowCodeImport"] = Avm2Value::make_bool(true);
        }
        return self;
    };

    auto sdom_cls = vm.register_native_class("flash.system", "SecurityDomain", obj_cls);
    sdom_cls->static_object->props["currentDomain"] = Avm2Value::make_object(vm.create_object(sdom_cls));

    auto sys_cls = vm.register_native_class("flash.system", "System", obj_cls);
    sys_cls->static_object->props["totalMemory"] = Avm2Value::make_uint(16u * 1024u * 1024u);
    sys_cls->static_object->props["totalMemoryNumber"] = Avm2Value::make_number(16.0 * 1024.0 * 1024.0);
    sys_cls->static_object->props["useCodePage"] = Avm2Value::make_bool(false);
    sys_cls->static_object->props["vmVersion"] = Avm2Value::make_string("F3D 1.0");
    vm.add_native_static_method(sys_cls, "gc", [](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &) {
        v.collect_cycles();
        return Avm2Value::make_undefined();
    });
    for (const char *m : {"setClipboard", "exit", "pause", "resume"}) {
        vm.add_native_static_method(sys_cls, m, [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
            return Avm2Value::make_undefined();
        });
    }

    auto gft_cls = vm.register_native_class("flash.text", "GridFitType", obj_cls);
    gft_cls->static_object->props["NONE"] = Avm2Value::make_string("none");
    gft_cls->static_object->props["PIXEL"] = Avm2Value::make_string("pixel");
    gft_cls->static_object->props["SUBPIXEL"] = Avm2Value::make_string("subpixel");

    auto tft_cls = vm.register_native_class("flash.text", "TextFieldType", obj_cls);
    tft_cls->static_object->props["DYNAMIC"] = Avm2Value::make_string("dynamic");
    tft_cls->static_object->props["INPUT"] = Avm2Value::make_string("input");

    auto endian_cls = vm.register_native_class("flash.utils", "Endian", obj_cls);
    endian_cls->static_object->props["BIG_ENDIAN"] = Avm2Value::make_string("bigEndian");
    endian_cls->static_object->props["LITTLE_ENDIAN"] = Avm2Value::make_string("littleEndian");
}

} // namespace f3d_avm2

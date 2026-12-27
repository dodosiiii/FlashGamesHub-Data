#include "avm2_abc.hpp"
#include "avm2_vm.hpp"

#include <cassert>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using namespace f3d_avm2;

static int run_unit_tests() {
    Avm2VM vm;

    // Value semantics
    assert(Avm2Value::make_int(42).to_int() == 42);
    assert(Avm2Value::make_int(42).to_string() == "42");
    assert(Avm2Value::make_bool(true).to_bool() == true);
    assert(Avm2Value::make_string("").to_bool() == false);
    assert(Avm2Value::make_string("ok").to_bool() == true);
    assert(Avm2Value::make_int(1).abstract_equals(Avm2Value::make_number(1.0)));
    assert(Avm2Value::make_null().abstract_equals(Avm2Value::make_undefined()));
    assert(!Avm2Value::make_null().strict_equals(Avm2Value::make_undefined()));

    // Built-in classes exist
    assert(vm.find_class("Object") != nullptr);
    assert(vm.find_class("Array") != nullptr);
    assert(vm.find_class("Math") != nullptr);
    assert(vm.find_class("flash.display.MovieClip") != nullptr);
    assert(vm.find_class("flash.display.Sprite") != nullptr);
    assert(vm.find_class("flash.display.Stage") != nullptr);
    assert(vm.find_class("flash.events.Event") != nullptr);
    assert(vm.find_class("flash.events.MouseEvent") != nullptr);
    assert(vm.find_class("flash.geom.Point") != nullptr);
    assert(vm.find_class("flash.geom.Rectangle") != nullptr);
    assert(vm.find_class("flash.utils.ByteArray") != nullptr);
    assert(vm.find_class("flash.net.SharedObject") != nullptr);
    assert(vm.find_class("flash.external.ExternalInterface") != nullptr);
    assert(vm.find_class("flash.text.Font") != nullptr);
    assert(vm.find_class("flash.ui.ContextMenu") != nullptr);
    assert(vm.find_class("flash.ui.ContextMenuItem") != nullptr);
    assert(vm.find_class("flash.events.ContextMenuEvent") != nullptr);
    assert(vm.find_class("flash.utils.Proxy") != nullptr);
    assert(vm.find_class("flash.display.Loader") != nullptr);

    // The document class's addedToStage handler must see its named timeline
    // children when the runtime defers lifecycle delivery until after binding.
    Avm2VM lifecycle_vm;
    F3d2Package lifecycle_pkg;
    lifecycle_pkg.width = 320;
    lifecycle_pkg.height = 240;
    lifecycle_pkg.frame_rate = 30.0f;
    lifecycle_pkg.symbol_classes = {{0, "audit.Root"}, {1, "audit.Menu"}};
    lifecycle_pkg.abc_files.emplace_back();
    std::string lifecycle_error;
    assert(lifecycle_vm.load_package(lifecycle_pkg, lifecycle_error));
    bool root_saw_child = false;
    auto lifecycle_root_cls = lifecycle_vm.register_native_class(
        "audit", "Root", lifecycle_vm.find_class("flash.display.MovieClip"));
    lifecycle_root_cls->native_ctor = [&root_saw_child](Avm2VM &v, const Avm2Value &self,
        const std::vector<Avm2Value> &) {
        auto handler = std::make_shared<Avm2Function>();
        handler->is_native = true;
        handler->native_fn = [&root_saw_child](Avm2VM &inner, const Avm2Value &receiver,
            const std::vector<Avm2Value> &) {
            root_saw_child = inner.get_property(receiver, "menu").obj != nullptr;
            return Avm2Value::make_undefined();
        };
        v.call_property(self, "addEventListener", {
            Avm2Value::make_string("addedToStage"), Avm2Value::make_function(handler)
        });
        return self;
    };
    lifecycle_vm.register_native_class(
        "audit", "Menu", lifecycle_vm.find_class("flash.display.MovieClip"));
    auto lifecycle_root = lifecycle_vm.instantiate_document_class(lifecycle_error, false);
    assert(lifecycle_root && !root_saw_child);
    assert(lifecycle_vm.ensure_named_child(lifecycle_root, "menu", 1, 0, 0, 80, 30));
    lifecycle_vm.dispatch_event(lifecycle_root, "added");
    lifecycle_vm.dispatch_event(lifecycle_root, "addedToStage");
    assert(root_saw_child);

    auto menu = vm.construct_class(vm.find_class("flash.ui.ContextMenu"), {});
    assert(vm.get_property(menu, "items").obj && vm.get_property(menu, "items").obj->is_array);
    auto menu_item = vm.construct_class(vm.find_class("flash.ui.ContextMenuItem"), {
        Avm2Value::make_string("Options"), Avm2Value::make_bool(true)
    });
    assert(vm.get_property(menu_item, "caption").to_string() == "Options");
    assert(vm.get_property(menu_item, "separatorBefore").to_bool());

    auto proxy_probe_cls = vm.register_native_class(
        "audit", "ProxyProbe", vm.find_class("flash.utils.Proxy"));
    vm.add_native_method(proxy_probe_cls, "getProperty", [](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &args) {
        return Avm2Value::make_string(args.empty() ? "virtual" : "virtual:" + args[0].to_string());
    });
    vm.add_native_method(proxy_probe_cls, "setProperty", [](Avm2VM &, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        if (self.obj && args.size() > 1) self.obj->props[args[0].to_string()] = args[1];
        return Avm2Value::make_undefined();
    });
    auto proxy_probe = vm.construct_class(proxy_probe_cls, {});
    assert(vm.get_property(proxy_probe, "missing").to_string() == "virtual:missing");
    vm.set_property(proxy_probe, "stored", Avm2Value::make_int(9));
    assert(vm.get_property(proxy_probe, "stored").to_int() == 9);

    // Script-level functions are visible through the global object, and hasnext
    // returns the next enumerable index for an array.
    AbcFile enum_abc;
    enum_abc.strings = {"", "nextArrayIndex", "enumerationSeed", "getNamedDescendants", "node", "validateXml"};
    enum_abc.ints = {0, 42};
    enum_abc.multinames.resize(6);
    enum_abc.multinames[1].kind = MN_QName;
    enum_abc.multinames[1].name = 1;
    enum_abc.multinames[2].kind = MN_QName;
    enum_abc.multinames[2].name = 2;
    enum_abc.multinames[3].kind = MN_QName;
    enum_abc.multinames[3].name = 4;
    enum_abc.multinames[4].kind = MN_QName;
    enum_abc.multinames[4].name = 3;
    enum_abc.multinames[5].kind = MN_QName;
    enum_abc.multinames[5].name = 5;
    enum_abc.methods.resize(3);
    enum_abc.methods[0].param_types.push_back(0);
    enum_abc.methods[0].body_index = 0;
    enum_abc.methods[1].param_types.push_back(0);
    enum_abc.methods[1].body_index = 1;
    enum_abc.methods[2].param_types.push_back(0);
    enum_abc.methods[2].body_index = 2;
    AbcMethodBody enum_body;
    enum_body.local_count = 2;
    enum_body.code = {0xD1, 0x24, 0x00, 0x1F, 0x48}; // getlocal_1, pushbyte 0, hasnext, returnvalue
    enum_abc.bodies.push_back(enum_body);
    AbcMethodBody descendants_body;
    descendants_body.local_count = 2;
    descendants_body.code = {0xD1, 0x59, 0x03, 0x48}; // getlocal_1, getdescendants node, returnvalue
    enum_abc.bodies.push_back(descendants_body);
    AbcMethodBody checkfilter_body;
    checkfilter_body.local_count = 2;
    checkfilter_body.code = {0xD1, 0x78, 0x48}; // getlocal_1, checkfilter, returnvalue
    enum_abc.bodies.push_back(checkfilter_body);
    AbcScriptInfo enum_script;
    enum_script.init = 0;
    AbcTrait enum_trait;
    enum_trait.name = 1;
    enum_trait.kind = TRAIT_Function;
    enum_trait.method_or_class = 0;
    enum_script.traits.push_back(enum_trait);
    AbcTrait enum_slot;
    enum_slot.name = 2;
    enum_slot.kind = TRAIT_Slot;
    enum_slot.slot_id = 1;
    enum_slot.vindex = 1;
    enum_slot.vkind = CONSTANT_Int;
    enum_script.traits.push_back(enum_slot);
    AbcTrait descendants_trait;
    descendants_trait.name = 4;
    descendants_trait.kind = TRAIT_Function;
    descendants_trait.method_or_class = 1;
    enum_script.traits.push_back(descendants_trait);
    AbcTrait checkfilter_trait;
    checkfilter_trait.name = 5;
    checkfilter_trait.kind = TRAIT_Function;
    checkfilter_trait.method_or_class = 2;
    enum_script.traits.push_back(checkfilter_trait);
    enum_abc.scripts.push_back(enum_script);
    std::string enum_error;
    assert(vm.run_abc(enum_abc, enum_error));
    auto enum_fn = vm.get_property(Avm2Value::make_object(vm.global()), "nextArrayIndex");
    assert(enum_fn.type == Avm2ValueType::Function && enum_fn.fn);
    assert(vm.get_property(Avm2Value::make_object(vm.global()), "enumerationSeed").to_int() == 42);
    auto enum_array = Avm2Value::make_object(vm.create_array({
        Avm2Value::make_int(10), Avm2Value::make_int(20)
    }));
    assert(vm.call_function(enum_fn.fn, Avm2Value::make_object(vm.global()), {enum_array}).to_int() == 1);
    auto descendants_fn = vm.get_property(Avm2Value::make_object(vm.global()), "getNamedDescendants");
    auto xml = vm.construct_class(vm.find_class("XML"), {
        Avm2Value::make_string("<root><node>one</node><other/><node><node>two</node></node></root>")
    });
    auto descendants = vm.call_function(descendants_fn.fn, Avm2Value::make_object(vm.global()), {xml});
    assert(descendants.obj && descendants.obj->is_array && descendants.obj->array_items.size() == 3);
    auto checkfilter_fn = vm.get_property(Avm2Value::make_object(vm.global()), "validateXml");
    assert(vm.call_function(checkfilter_fn.fn, Avm2Value::make_object(vm.global()), {xml}).obj == xml.obj);
    auto url_variables = vm.construct_class(vm.find_class("flash.net.URLVariables"), {});
    vm.set_property(url_variables, "score", Avm2Value::make_string("a b&c"));
    auto encoded_variables = vm.call_property(url_variables, "toString", {}).to_string();
    assert(encoded_variables == "score=a+b%26c");
    auto loader = vm.construct_class(vm.find_class("flash.display.Loader"), {});
    auto empty_bytes = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    vm.call_property(loader, "loadBytes", {empty_bytes});
    assert(vm.compat_counts().find("AVM2.offline_stub:Loader.loadBytes") != vm.compat_counts().end());

    // Math.sqrt(16) == 4
    Avm2Value math_cls = Avm2Value::make_class(vm.find_class("Math"));
    Avm2Value sqrt_res = vm.call_property(math_cls, "sqrt", {Avm2Value::make_number(16.0)});
    assert(sqrt_res.to_number() == 4.0);

    // Array push/pop/length
    auto arr = vm.create_array();
    Avm2Value arr_val = Avm2Value::make_object(arr);
    vm.call_property(arr_val, "push", {Avm2Value::make_int(10), Avm2Value::make_int(20)});
    assert(vm.get_property(arr_val, "length").to_int() == 2);
    assert(vm.call_property(arr_val, "pop", {}).to_int() == 20);
    assert(vm.get_property(arr_val, "length").to_int() == 1);

    // DisplayObject hierarchy & enterFrame event
    auto mc = vm.construct_class(vm.find_class("flash.display.MovieClip"), {});
    vm.set_property(mc, "x", Avm2Value::make_number(123.5));
    assert(vm.get_property(mc, "x").to_number() == 123.5);
    mc.obj->total_frames = 8;
    vm.call_property(mc, "gotoAndStop", {Avm2Value::make_int(5)});
    assert(vm.get_property(mc, "currentFrame").to_int() == 5);
    vm.call_property(Avm2Value::make_object(vm.stage()), "addChild", {mc});
    assert(vm.get_property(Avm2Value::make_object(vm.stage()), "numChildren").to_int() == 1);

    // Display transforms round-trip through local/global coordinates.
    auto parent = vm.construct_class(vm.find_class("flash.display.Sprite"), {});
    vm.set_property(parent, "x", Avm2Value::make_number(10));
    vm.set_property(parent, "y", Avm2Value::make_number(20));
    vm.set_property(parent, "scaleX", Avm2Value::make_number(2));
    vm.set_property(parent, "scaleY", Avm2Value::make_number(3));
    vm.call_property(Avm2Value::make_object(vm.stage()), "addChild", {parent});
    auto child = vm.construct_class(vm.find_class("flash.display.Sprite"), {});
    vm.set_property(child, "x", Avm2Value::make_number(5));
    vm.set_property(child, "y", Avm2Value::make_number(6));
    vm.set_property(child, "width", Avm2Value::make_number(10));
    vm.set_property(child, "height", Avm2Value::make_number(10));
    vm.call_property(parent, "addChild", {child});
    auto p_in = vm.construct_class(vm.find_class("flash.geom.Point"), {
        Avm2Value::make_number(1), Avm2Value::make_number(2)
    });
    auto p_global = vm.call_property(child, "localToGlobal", {p_in});
    assert(vm.get_property(p_global, "x").to_number() == 22.0);
    assert(vm.get_property(p_global, "y").to_number() == 44.0);
    auto p_local = vm.call_property(child, "globalToLocal", {p_global});
    assert(vm.get_property(p_local, "x").to_number() == 1.0);
    assert(vm.get_property(p_local, "y").to_number() == 2.0);
    assert(vm.call_property(child, "hitTestPoint", {
        Avm2Value::make_number(22), Avm2Value::make_number(44)
    }).to_bool());

    // Graphics bounds participate in hit testing even without width/height set.
    auto drawn = vm.construct_class(vm.find_class("flash.display.Sprite"), {});
    auto graphics = vm.get_property(drawn, "graphics");
    vm.call_property(graphics, "beginFill", {Avm2Value::make_uint(0xFFFFFF)});
    vm.call_property(graphics, "drawRect", {Avm2Value::make_int(3), Avm2Value::make_int(4),
                                              Avm2Value::make_int(8), Avm2Value::make_int(9)});
    vm.call_property(parent, "addChild", {drawn});
    vm.set_property(drawn, "x", Avm2Value::make_number(30));
    vm.set_property(drawn, "y", Avm2Value::make_number(40));
    auto drawn_hit = vm.call_property(drawn, "hitTestPoint", {
        Avm2Value::make_number(82), Avm2Value::make_number(164)
    });
    assert(drawn_hit.to_bool());

    // Bubbling and stopPropagation follow the event's bubbles/cancelable flags.
    int32_t child_events = 0, stage_events = 0;
    auto child_listener_fn = std::make_shared<Avm2Function>();
    child_listener_fn->is_native = true;
    child_listener_fn->native_fn = [&](Avm2VM &v, const Avm2Value &, const std::vector<Avm2Value> &a) {
        ++child_events;
        if (!a.empty()) v.call_property(a[0], "stopPropagation", {});
        return Avm2Value::make_undefined();
    };
    auto stage_listener_fn = std::make_shared<Avm2Function>();
    stage_listener_fn->is_native = true;
    stage_listener_fn->native_fn = [&](Avm2VM &, const Avm2Value &, const std::vector<Avm2Value> &) {
        ++stage_events;
        return Avm2Value::make_undefined();
    };
    vm.call_property(child, "addEventListener", {Avm2Value::make_string("audit"), Avm2Value::make_function(child_listener_fn)});
    vm.call_property(Avm2Value::make_object(vm.stage()), "addEventListener",
        {Avm2Value::make_string("audit"), Avm2Value::make_function(stage_listener_fn)});
    auto event = vm.construct_class(vm.find_class("flash.events.Event"), {
        Avm2Value::make_string("audit"), Avm2Value::make_bool(true), Avm2Value::make_bool(true)
    });
    assert(vm.call_property(child, "dispatchEvent", {event}).to_bool());
    assert(child_events == 1 && stage_events == 0);

    // Point constructor
    auto pt = vm.construct_class(vm.find_class("flash.geom.Point"), {Avm2Value::make_number(3), Avm2Value::make_number(4)});
    assert(vm.get_property(pt, "x").to_number() == 3.0);
    assert(vm.get_property(pt, "y").to_number() == 4.0);

    // ByteArray writeByte/readByte/writeInt/readInt/writeShort/readShort/writeFloat/readFloat/writeUTFBytes/readUTFBytes
    auto ba = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    vm.call_property(ba, "writeByte", {Avm2Value::make_int(0x7A)});
    vm.call_property(ba, "writeShort", {Avm2Value::make_int(-1234)});
    vm.call_property(ba, "writeInt", {Avm2Value::make_int(0x12345678)});
    vm.call_property(ba, "writeFloat", {Avm2Value::make_number(3.5)});
    vm.call_property(ba, "writeUTFBytes", {Avm2Value::make_string("F3D")});
    vm.set_property(ba, "position", Avm2Value::make_int(0));
    assert(vm.call_property(ba, "readByte", {}).to_int() == 0x7A);
    assert(vm.call_property(ba, "readShort", {}).to_int() == -1234);
    assert(vm.call_property(ba, "readInt", {}).to_int() == 0x12345678);
    assert(vm.call_property(ba, "readFloat", {}).to_number() == 3.5);
    assert(vm.call_property(ba, "readUTFBytes", {Avm2Value::make_int(3)}).to_string() == "F3D");

    // BitmapData setPixel/getPixel/fillRect/dispose
    auto bd = vm.construct_class(vm.find_class("flash.display.BitmapData"), {
        Avm2Value::make_int(16), Avm2Value::make_int(16), Avm2Value::make_bool(true), Avm2Value::make_uint(0xFF000000u)
    });
    assert(vm.get_property(bd, "width").to_int() == 16);
    vm.call_property(bd, "setPixel", {Avm2Value::make_int(2), Avm2Value::make_int(3), Avm2Value::make_uint(0x00112233u)});
    assert(vm.call_property(bd, "getPixel", {Avm2Value::make_int(2), Avm2Value::make_int(3)}).to_uint() == 0x00112233u);
    auto r = vm.construct_class(vm.find_class("flash.geom.Rectangle"), {
        Avm2Value::make_int(0), Avm2Value::make_int(0), Avm2Value::make_int(8), Avm2Value::make_int(8)
    });
    vm.call_property(bd, "fillRect", {r, Avm2Value::make_uint(0xFFABCDEFu)});
    assert(vm.call_property(bd, "getPixel32", {Avm2Value::make_int(4), Avm2Value::make_int(4)}).to_uint() == 0xFFABCDEFu);
    vm.call_property(bd, "dispose", {});
    assert(vm.get_property(bd, "width").to_int() == 0);

    // Rectangle intersects/contains & Point distance
    auto r2 = vm.construct_class(vm.find_class("flash.geom.Rectangle"), {
        Avm2Value::make_int(4), Avm2Value::make_int(4), Avm2Value::make_int(8), Avm2Value::make_int(8)
    });
    assert(vm.call_property(r, "intersects", {r2}).to_bool() == true);
    assert(vm.call_property(r, "contains", {Avm2Value::make_int(2), Avm2Value::make_int(2)}).to_bool() == true);

    // Cycle collector test: two objects referencing each other should be freed
    {
        auto a = vm.create_object(vm.find_class("Object"));
        auto b = vm.create_object(vm.find_class("Object"));
        a->props["peer"] = Avm2Value::make_object(b);
        b->props["peer"] = Avm2Value::make_object(a);
    }
    size_t freed = vm.collect_cycles();
    assert(freed >= 2);

    std::cout << "[PASS] AVM2 unit tests (GC freed " << freed << " cyclic objects)\n";
    return 0;
}

static int run_f3d2_smoke(const std::string &path) {
    F3d2Package pkg;
    std::string err;
    if (!load_f3d2_file(path, pkg, err)) {
        std::cerr << "[FAIL] Load " << path << ": " << err << "\n";
        return 1;
    }

    std::cout << "=== " << path << " ===\n";
    std::cout << "  SWF v" << pkg.swf_version << ", " << pkg.width << "x" << pkg.height
              << "@" << pkg.frame_rate << "fps, " << pkg.frame_count << " frames\n";
    std::cout << "  ABC blocks: " << pkg.abc_files.size()
              << ", SymbolClasses: " << pkg.symbol_classes.size()
              << ", BinaryData: " << pkg.binary_data.size() << "\n";

    Avm2VM vm;
    vm.set_step_limit(500000);
    if (!vm.load_package(pkg, err)) {
        std::cerr << "[FAIL] vm.load_package: " << err << "\n";
        return 1;
    }
    if (!vm.run_scripts(err)) {
        std::cerr << "[FAIL] Run scripts " << path << ": " << err << "\n";
        return 1;
    }
    std::string doc_err;
    auto root = vm.instantiate_document_class(doc_err);
    if (root) {
        root->total_frames = pkg.frame_count > 0 ? pkg.frame_count : 1;
        for (int f = 0; f < 60; ++f) {
            vm.tick_timers(static_cast<double>(f) * 33.3);
            vm.dispatch_enter_frame(static_cast<double>(f) * 33.3);
            if (f == 15) {
                vm.dispatch_mouse_event("mouseDown", pkg.width * 0.5, pkg.height * 0.5);
                vm.dispatch_mouse_event("mouseUp", pkg.width * 0.5, pkg.height * 0.5);
                vm.dispatch_mouse_event("click", pkg.width * 0.5, pkg.height * 0.5);
            }
        }
        std::vector<Avm2VM::DisplayNode> dlist;
        vm.collect_display_list(dlist);
    } else {
        std::cerr << "[FAIL] Document root " << path << ": " << doc_err << "\n";
        return 1;
    }

    const auto &st = vm.stats();
    std::cout << "  Stats: scripts=" << st.scripts_run
              << ", classes=" << st.classes_registered
              << ", calls=" << st.calls_executed
              << ", insns=" << st.instructions_executed
              << ", exc_thrown=" << st.exceptions_thrown
              << ", exc_caught=" << st.exceptions_caught << "\n";

    if (!vm.trace_output().empty()) {
        std::cout << "  Traces (" << vm.trace_output().size() << "): " << vm.trace_output()[0] << "\n";
    }
    std::string report = vm.compat_report();
    size_t lines = 0;
    for (char c : report) if (c == '\n') ++lines;
    std::cout << "  Compat entries: " << lines << "\n";
    if (lines > 0) {
        size_t pos = 0, shown = 0;
        while (pos < report.size() && shown < 50) {
            size_t nl = report.find('\n', pos);
            if (nl == std::string::npos) break;
            std::cout << "    " << report.substr(pos, nl - pos) << "\n";
            pos = nl + 1;
            ++shown;
        }
        if (lines > 50) std::cout << "    ... (+" << (lines - 50) << " more)\n";
    }
    return 0;
}

int main(int argc, char **argv) {
    std::cout.setf(std::ios::unitbuf);
    if (run_unit_tests() != 0) return 1;
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        if (run_f3d2_smoke(argv[i]) != 0) rc = 1;
    }
    return rc;
}

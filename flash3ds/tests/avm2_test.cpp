#include "as3_math.hpp"
#include "avm2_abc.hpp"
#include "avm2_vm.hpp"
#include "as3_async_log.hpp"
#include "as3_bitmap_pages.hpp"
#include "as3_xml.hpp"
#include "as3_raster.hpp"
#include "as3_sound_env.hpp"
#include "platform_3ds_perf.hpp"

#include <cassert>
#include <cmath>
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
    assert(vm.find_class("flash.display.BitmapDataChannel") != nullptr);
    assert(vm.find_class("flash.display.CapsStyle") != nullptr);
    assert(vm.find_class("flash.display.JointStyle") != nullptr);
    assert(vm.find_class("flash.display.FrameLabel") != nullptr);
    assert(vm.find_class("flash.display.Scene") != nullptr);
    assert(vm.find_class("flash.events.ErrorEvent") != nullptr);
    assert(vm.find_class("flash.events.HTTPStatusEvent") != nullptr);
    assert(vm.find_class("flash.net.LocalConnection") != nullptr);
    assert(vm.find_class("flash.net.NetConnection") != nullptr);
    assert(vm.find_class("flash.net.ObjectEncoding") != nullptr);
    assert(vm.find_class("flash.net.Responder") != nullptr);
    assert(vm.find_class("flash.net.SharedObjectFlushStatus") != nullptr);
    assert(vm.find_class("flash.net.URLLoaderDataFormat") != nullptr);
    assert(vm.find_class("flash.net.URLRequestHeader") != nullptr);
    assert(vm.find_class("flash.system.LoaderContext") != nullptr);
    assert(vm.find_class("flash.system.SecurityDomain") != nullptr);
    assert(vm.find_class("flash.system.System") != nullptr);
    assert(vm.find_class("flash.text.GridFitType") != nullptr);
    assert(vm.find_class("flash.text.TextFieldType") != nullptr);
    assert(vm.find_class("flash.utils.Endian") != nullptr);

    // URLRequest paths used by converted/offline games resolve inside the
    // packaged ROMFS instead of being mistaken for network or absolute paths.
    {
        Avm2VM asset_vm;
        std::string requested_path;
        asset_vm.file_reader = [&requested_path](const std::string &path,
                                                   std::vector<uint8_t> &out) {
            requested_path = path;
            if (path != "assets/config data.json" &&
                path != "external/www8.agame.com/games/flash/f/Flakboy_2/dep.swf") return false;
            const char payload[] = "{\"ready\":true}";
            out.assign(payload, payload + sizeof(payload) - 1);
            return true;
        };
        auto url_loader = asset_vm.construct_class(
            asset_vm.find_class("flash.net.URLLoader"), {});
        asset_vm.call_property(url_loader, "load", {
            Avm2Value::make_string("app:/assets/config%20data.json?cache=1")
        });
        assert(requested_path == "assets/config data.json");
        assert(asset_vm.get_property(url_loader, "data").to_string() ==
               "{\"ready\":true}");
        assert(asset_vm.compat_counts().find("AVM2.offline_stub:URLLoader.load") ==
               asset_vm.compat_counts().end());
        std::vector<uint8_t> rejected;
        asset_vm.set_base_url(
            "http://www8.agame.com/games/flash/f/Flakboy_2/Flakboy2_Teens.swf");
        assert(asset_vm.read_local_asset("http://www8.agame.com/games/flash/f/Flakboy_2/dep.swf", rejected));
        assert(requested_path ==
               "external/www8.agame.com/games/flash/f/Flakboy_2/dep.swf");
        assert(!asset_vm.read_local_asset("app:/../secret.json", rejected));
        assert(!asset_vm.read_local_asset("https://example.invalid/asset.json", rejected));
    }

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

    // URL loading is asynchronous in Flash. In particular, an offline/network
    // failure must not beat an IOError listener installed immediately after load().
    auto url_loader = vm.construct_class(vm.find_class("flash.net.URLLoader"), {});
    auto saw_io_error = std::make_shared<bool>(false);
    auto on_io_error = std::make_shared<Avm2Function>();
    on_io_error->is_native = true;
    on_io_error->native_fn = [saw_io_error](Avm2VM &, const Avm2Value &,
                                             const std::vector<Avm2Value> &) {
        *saw_io_error = true;
        return Avm2Value::make_undefined();
    };
    vm.call_property(url_loader, "addEventListener", {
        Avm2Value::make_string("ioError"), Avm2Value::make_function(on_io_error)
    });
    vm.call_property(url_loader, "load", {Avm2Value::make_string("https://offline.invalid/data")});
    assert(!*saw_io_error);
    vm.dispatch_pending_events();
    assert(*saw_io_error);

    auto offline_service_loader = vm.construct_class(vm.find_class("flash.display.Loader"), {});
    auto saw_service_error = std::make_shared<bool>(false);
    auto on_service_error = std::make_shared<Avm2Function>();
    on_service_error->is_native = true;
    on_service_error->native_fn = [saw_service_error](Avm2VM &, const Avm2Value &,
                                                            const std::vector<Avm2Value> &) {
        *saw_service_error = true;
        return Avm2Value::make_undefined();
    };
    vm.call_property(offline_service_loader, "addEventListener", {
        Avm2Value::make_string("ioError"), Avm2Value::make_function(on_service_error)
    });
    vm.call_property(offline_service_loader, "load", {
        Avm2Value::make_string("http://core.mochibot.com/my/core.swf")
    });
    assert(!*saw_service_error);
    vm.dispatch_pending_events();
    assert(*saw_service_error);
    assert(vm.get_property(offline_service_loader, "content").is_null_or_undefined());
    assert(vm.compat_counts().find(
        "AVM2.offline_service:Loader.load:http://core.mochibot.com") != vm.compat_counts().end());
    auto offline_children = vm.call_property(Avm2Value::make_null(), "children", {});
    assert(offline_children.obj && offline_children.obj->is_array);
    assert(vm.call_property(offline_children, "length", {}).to_int() == 0);

    std::string requested_nested_path;
    vm.file_reader = [](const std::string &path, std::vector<uint8_t> &out) {
        const std::string suffix = "/romfs/timeline.bin";
        if (path.rfind("nested/", 0) != 0 || path.size() < suffix.size() ||
            path.compare(path.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
        out = {1};
        return true;
    };
    vm.nested_movie_request = [&requested_nested_path](const std::string &path) {
        requested_nested_path = path;
    };
    auto nested_loader = vm.construct_class(vm.find_class("flash.display.Loader"), {});
    auto embedded_swf = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    embedded_swf.obj->bytes = {'F', 'W', 'S', 10, 8, 0, 0, 0};
    vm.call_property(nested_loader, "loadBytes", {embedded_swf});
    assert(requested_nested_path.rfind("nested/", 0) == 0);
    const std::string nested_suffix = "/romfs/timeline.bin";
    assert(requested_nested_path.size() >= nested_suffix.size() &&
           requested_nested_path.compare(requested_nested_path.size() - nested_suffix.size(),
                                         nested_suffix.size(), nested_suffix) == 0);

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

    // AS3 Number/String coercion & parseInt/parseFloat (flashporter/as3 semantics)
    assert(Avm2Value::make_string("").to_number() == 0.0);
    assert(Avm2Value::make_string("   \t\n").to_number() == 0.0);
    assert(Avm2Value::make_string("0xFF").to_number() == 255.0);
    assert(std::isnan(Avm2Value::make_string("123abc").to_number()));
    assert(std::isnan(Avm2Value::make_string("inf").to_number()));
    assert(std::isinf(Avm2Value::make_string("-Infinity").to_number()) &&
           Avm2Value::make_string("-Infinity").to_number() < 0.0);

    auto g = Avm2Value::make_object(vm.global());
    assert(vm.call_property(g, "parseFloat", {Avm2Value::make_string("3.5e2px")}).to_number() == 350.0);
    assert(vm.call_property(g, "parseFloat", {Avm2Value::make_string("0x10")}).to_number() == 0.0);
    assert(std::isnan(vm.call_property(g, "parseFloat", {Avm2Value::make_string("")}).to_number()));
    assert(std::isnan(vm.call_property(g, "parseFloat", {Avm2Value::make_string("abc")}).to_number()));
    assert(std::isinf(vm.call_property(g, "parseFloat", {Avm2Value::make_string("-Infinity")}).to_number()));

    assert(std::isnan(vm.call_property(g, "parseInt", {}).to_number()));
    assert(std::isnan(vm.call_property(g, "parseInt", {Avm2Value::make_string("")}).to_number()));
    assert(vm.call_property(g, "parseInt", {Avm2Value::make_string("08")}).to_number() == 8.0);
    assert(vm.call_property(g, "parseInt", {Avm2Value::make_string("0xFF")}).to_number() == 255.0);
    assert(vm.call_property(g, "parseInt", {Avm2Value::make_string("ff"), Avm2Value::make_int(16)}).to_number() == 255.0);
    assert(vm.call_property(g, "parseInt", {Avm2Value::make_string("101"), Avm2Value::make_int(2)}).to_number() == 5.0);
    assert(std::isnan(vm.call_property(g, "parseInt", {Avm2Value::make_string("12"), Avm2Value::make_int(99)}).to_number()));

    // Number / Boolean primitive methods
    assert(vm.call_property(Avm2Value::make_int(255), "toString", {Avm2Value::make_int(16)}).to_string() == "ff");
    assert(vm.call_property(Avm2Value::make_number(3.75), "toString", {Avm2Value::make_int(2)}).to_string() == "11");
    assert(vm.call_property(Avm2Value::make_number(2.5), "toFixed", {Avm2Value::make_int(0)}).to_string() == "3");
    assert(vm.call_property(Avm2Value::make_number(-0.0), "toFixed", {Avm2Value::make_int(2)}).to_string() == "0.00");
    assert(vm.call_property(Avm2Value::make_number(12.345), "toFixed", {Avm2Value::make_int(2)}).to_string() == "12.35");
    assert(vm.call_property(Avm2Value::make_number(12.5), "valueOf", {}).to_number() == 12.5);
    assert(vm.call_property(Avm2Value::make_bool(true), "toString", {}).to_string() == "true");
    assert(vm.call_property(Avm2Value::make_bool(false), "valueOf", {}).to_bool() == false);

    // Function.call / Function.apply
    auto add_fn = std::make_shared<Avm2Function>();
    add_fn->is_native = true;
    add_fn->native_fn = [](Avm2VM &inner, const Avm2Value &self, const std::vector<Avm2Value> &args) {
        double base = self.obj ? inner.get_property(self, "base").to_number() : 0.0;
        double sum = base;
        for (const auto &a : args) sum += a.to_number();
        return Avm2Value::make_number(sum);
    };
    auto ctx_obj = Avm2Value::make_object(vm.create_object(vm.find_class("Object")));
    vm.set_property(ctx_obj, "base", Avm2Value::make_int(10));
    assert(vm.call_property(Avm2Value::make_function(add_fn), "call",
                            {ctx_obj, Avm2Value::make_int(2), Avm2Value::make_int(3)}).to_number() == 15.0);
    auto apply_args = Avm2Value::make_object(vm.create_array({Avm2Value::make_int(4), Avm2Value::make_int(5)}));
    assert(vm.call_property(Avm2Value::make_function(add_fn), "apply",
                            {ctx_obj, apply_args}).to_number() == 19.0);

    // Array join/slice/unshift/reverse/concat/lastIndexOf/sort
    auto test_arr = Avm2Value::make_object(vm.create_array({
        Avm2Value::make_int(10), Avm2Value::make_null(), Avm2Value::make_undefined(), Avm2Value::make_int(2)
    }));
    assert(vm.call_property(test_arr, "join", {Avm2Value::make_string(",")}).to_string() == "10,,,2");
    auto tail = vm.call_property(test_arr, "slice", {Avm2Value::make_int(-2)});
    assert(tail.obj && tail.obj->array_items.size() == 2 && tail.obj->array_items[1].to_int() == 2);
    auto sort_arr = Avm2Value::make_object(vm.create_array({
        Avm2Value::make_int(10), Avm2Value::make_int(2), Avm2Value::make_int(30)
    }));
    vm.call_property(sort_arr, "sort", {Avm2Value::make_uint(16u)}); // Array.NUMERIC
    assert(sort_arr.obj->array_items[0].to_int() == 2);
    assert(sort_arr.obj->array_items[1].to_int() == 10);
    assert(sort_arr.obj->array_items[2].to_int() == 30);
    vm.call_property(sort_arr, "reverse", {});
    assert(sort_arr.obj->array_items[0].to_int() == 30);
    assert(vm.call_property(sort_arr, "unshift", {Avm2Value::make_int(99)}).to_uint() == 4u);
    assert(sort_arr.obj->array_items[0].to_int() == 99);
    assert(vm.call_property(sort_arr, "lastIndexOf", {Avm2Value::make_int(10)}).to_int() == 2);
    auto merged = vm.call_property(sort_arr, "concat", {Avm2Value::make_int(1)});
    assert(merged.obj && merged.obj->array_items.size() == 5 && merged.obj->array_items[4].to_int() == 1);

    // AVM1 15-digit number formatting (flashporter/as3/avm1_number.inc)
    char avm1_buf[64];
    f3d_as3::avm1_format_number(0.1 + 0.2, avm1_buf, sizeof(avm1_buf));
    assert(std::string(avm1_buf) == "0.3");
    f3d_as3::avm1_format_number(1.0 / 3.0, avm1_buf, sizeof(avm1_buf));
    assert(std::string(avm1_buf) == "0.333333333333333");
    f3d_as3::avm1_format_number(1e15, avm1_buf, sizeof(avm1_buf));
    assert(std::string(avm1_buf) == "1e+15");
    f3d_as3::avm1_format_number(0.000001, avm1_buf, sizeof(avm1_buf));
    assert(std::string(avm1_buf) == "1e-6");
    f3d_as3::avm1_format_number(-0.0, avm1_buf, sizeof(avm1_buf));
    assert(std::string(avm1_buf) == "0");

    // UTF-16 String semantics (flashporter/as3/as3rt.c)
    assert(f3d_as3::as3_streq("hello", "hello"));
    assert(!f3d_as3::as3_streq("hello", "world"));
    assert(!f3d_as3::as3_streq("hello", nullptr));
    auto cafe = Avm2Value::make_string("caf\xC3\xA9"); // "café" in UTF-8
    assert(vm.get_property(cafe, "length").to_int() == 4);
    assert(vm.call_property(cafe, "charAt", {Avm2Value::make_int(3)}).to_string() == "\xC3\xA9");
    assert(vm.call_property(cafe, "charCodeAt", {Avm2Value::make_int(3)}).to_number() == 0xE9);
    assert(std::isnan(vm.call_property(cafe, "charCodeAt", {Avm2Value::make_int(99)}).to_number()));
    assert(vm.call_property(cafe, "indexOf", {Avm2Value::make_string("\xC3\xA9")}).to_int() == 3);
    assert(vm.call_property(cafe, "lastIndexOf", {Avm2Value::make_string("a")}).to_int() == 1);
    assert(vm.call_property(cafe, "substr", {Avm2Value::make_int(-2)}).to_string() == "f\xC3\xA9");
    assert(vm.call_property(cafe, "substring", {Avm2Value::make_int(2), Avm2Value::make_int(4)}).to_string() == "f\xC3\xA9");
    assert(vm.call_property(cafe, "slice", {Avm2Value::make_int(-2)}).to_string() == "f\xC3\xA9");
    auto chars = vm.call_property(cafe, "split", {Avm2Value::make_string("")});
    assert(chars.obj && chars.obj->array_items.size() == 4 && chars.obj->array_items[3].to_string() == "\xC3\xA9");
    assert(vm.call_property(Avm2Value::make_class(vm.find_class("String")), "fromCharCode",
                            {Avm2Value::make_int(65), Avm2Value::make_int(66), Avm2Value::make_int(67)}).to_string() == "ABC");
    auto re_g = vm.construct_class(vm.find_class("RegExp"), {Avm2Value::make_string("a"), Avm2Value::make_string("g")});
    assert(vm.call_property(Avm2Value::make_string("banana"), "replace", {re_g, Avm2Value::make_string("o")}).to_string() == "bonono");

    // ByteArray writeBoolean / readBoolean / clear
    auto ba_bool = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    vm.call_property(ba_bool, "writeBoolean", {Avm2Value::make_bool(true)});
    vm.call_property(ba_bool, "writeBoolean", {Avm2Value::make_bool(false)});
    vm.set_property(ba_bool, "position", Avm2Value::make_uint(0));
    assert(vm.call_property(ba_bool, "readBoolean", {}).to_bool() == true);
    assert(vm.call_property(ba_bool, "readBoolean", {}).to_bool() == false);
    vm.call_property(ba_bool, "clear", {});
    assert(vm.get_property(ba_bool, "length").to_uint() == 0u);
    assert(vm.get_property(ba_bool, "position").to_uint() == 0u);

    // ByteArray zlib compress/uncompress & raw deflate/inflate round-trip
    auto ba_z = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    const std::string payload = "Flash3DS zlib round-trip payload! 1234567890";
    vm.call_property(ba_z, "writeUTFBytes", {Avm2Value::make_string(payload)});
    vm.call_property(ba_z, "compress", {});
    assert(vm.get_property(ba_z, "length").to_uint() > 6u);
    vm.call_property(ba_z, "uncompress", {});
    assert(vm.call_property(ba_z, "readUTFBytes", {Avm2Value::make_uint(static_cast<uint32_t>(payload.size()))}).to_string() == payload);
    vm.call_property(ba_z, "deflate", {});
    vm.call_property(ba_z, "inflate", {});
    assert(vm.call_property(ba_z, "toString", {}).to_string() == payload);

    // Real DOM XML parsing & traversal
    auto dom_xml = vm.construct_class(vm.find_class("XML"), {
        Avm2Value::make_string("<?xml version=\"1.0\"?><!--c--><ns:root id=\"42\" name='A&amp;B'><item k=\"1\">hi</item><item k=\"2\"><![CDATA[<raw>]]></item></ns:root>")
    });
    assert(vm.call_property(dom_xml, "name", {}).to_string() == "ns:root");
    assert(vm.call_property(dom_xml, "localName", {}).to_string() == "root");
    assert(vm.call_property(dom_xml, "attribute", {Avm2Value::make_string("id")}).to_string() == "42");
    assert(vm.call_property(dom_xml, "attribute", {Avm2Value::make_string("name")}).to_string() == "A&B");
    assert(vm.call_property(dom_xml, "hasComplexContent", {}).to_bool() == true);
    auto items = vm.call_property(dom_xml, "child", {Avm2Value::make_string("item")});
    assert(items.obj && items.obj->array_items.size() == 2);
    auto first_item = items.obj->array_items[0];
    assert(vm.call_property(first_item, "text", {}).to_string() == "hi");
    assert(vm.call_property(first_item, "attribute", {Avm2Value::make_string("k")}).to_string() == "1");
    assert(vm.call_property(first_item, "hasSimpleContent", {}).to_bool() == true);
    assert(vm.call_property(first_item, "parent", {}).obj == dom_xml.obj);
    assert(vm.call_property(items.obj->array_items[1], "text", {}).to_string() == "<raw>");

    // AMF3 ByteArray writeObject / readObject round-trip & EOFError #2030
    auto ba_amf = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    auto src_obj = vm.create_object(vm.find_class("Object"));
    src_obj->props["title"] = Avm2Value::make_string("Flash3DS");
    src_obj->props["score"] = Avm2Value::make_int(4200);
    src_obj->props["pi"] = Avm2Value::make_number(3.14);
    src_obj->props["ok"] = Avm2Value::make_bool(true);
    src_obj->props["list"] = Avm2Value::make_object(vm.create_array({
        Avm2Value::make_int(7), Avm2Value::make_string("Flash3DS")
    }));
    vm.call_property(ba_amf, "writeObject", {Avm2Value::make_object(src_obj)});
    vm.set_property(ba_amf, "position", Avm2Value::make_uint(0));
    auto decoded = vm.call_property(ba_amf, "readObject", {});
    assert(decoded.obj != nullptr);
    assert(decoded.obj->props["title"].to_string() == "Flash3DS");
    assert(decoded.obj->props["score"].to_int() == 4200);
    assert(std::fabs(decoded.obj->props["pi"].to_number() - 3.14) < 1e-9);
    assert(decoded.obj->props["ok"].to_bool() == true);
    assert(decoded.obj->props["list"].obj && decoded.obj->props["list"].obj->is_array);
    assert(decoded.obj->props["list"].obj->array_items.size() == 2);
    assert(decoded.obj->props["list"].obj->array_items[1].to_string() == "Flash3DS");
    // Reading past EOF throws EOFError #2030
    vm.clear_exception();
    vm.call_property(ba_amf, "readObject", {});
    assert(vm.has_exception());
    assert(vm.get_property(vm.current_exception(), "errorID").to_int() == 2030);
    vm.clear_exception();

    // RangeError #1002 / #1003 on invalid Number format arguments
    vm.call_property(Avm2Value::make_int(10), "toString", {Avm2Value::make_int(99)});
    assert(vm.has_exception() && vm.get_property(vm.current_exception(), "errorID").to_int() == 1003);
    vm.clear_exception();
    vm.call_property(Avm2Value::make_number(1.5), "toFixed", {Avm2Value::make_int(99)});
    assert(vm.has_exception() && vm.get_property(vm.current_exception(), "errorID").to_int() == 1002);
    vm.clear_exception();

    // Live object memory census (flashporter/as3/as3gc_census.c)
    auto census = vm.memory_census();
    assert(!census.empty());
    assert(census["Object"] > 0);

    // Live BitmapData.applyFilter (BlurFilter, ColorMatrixFilter, GlowFilter)
    auto f_src = vm.construct_class(vm.find_class("flash.display.BitmapData"), {
        Avm2Value::make_int(8), Avm2Value::make_int(8), Avm2Value::make_bool(true), Avm2Value::make_uint(0x00000000u)
    });
    auto f_dst = vm.construct_class(vm.find_class("flash.display.BitmapData"), {
        Avm2Value::make_int(8), Avm2Value::make_int(8), Avm2Value::make_bool(true), Avm2Value::make_uint(0x00000000u)
    });
    vm.call_property(f_src, "setPixel32", {Avm2Value::make_int(4), Avm2Value::make_int(4), Avm2Value::make_uint(0xFFFF0000u)});
    auto f_rect = vm.construct_class(vm.find_class("flash.geom.Rectangle"), {
        Avm2Value::make_int(0), Avm2Value::make_int(0), Avm2Value::make_int(8), Avm2Value::make_int(8)
    });
    auto f_pt = vm.construct_class(vm.find_class("flash.geom.Point"), {Avm2Value::make_int(0), Avm2Value::make_int(0)});
    auto blur_f = vm.construct_class(vm.find_class("flash.filters.BlurFilter"), {
        Avm2Value::make_number(4), Avm2Value::make_number(4), Avm2Value::make_int(1)
    });
    vm.call_property(f_dst, "applyFilter", {f_src, f_rect, f_pt, blur_f});
    assert(((vm.call_property(f_dst, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(4)}).to_uint() >> 24) & 0xFFu) > 0u);
    auto inv_mat = Avm2Value::make_object(vm.create_array({
        Avm2Value::make_number(-1), Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(255),
        Avm2Value::make_number(0), Avm2Value::make_number(-1), Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(255),
        Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(-1), Avm2Value::make_number(0), Avm2Value::make_number(255),
        Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(1), Avm2Value::make_number(0)
    }));
    auto cm_f = vm.construct_class(vm.find_class("flash.filters.ColorMatrixFilter"), {inv_mat});
    vm.call_property(f_dst, "applyFilter", {f_src, f_rect, f_pt, cm_f});
    assert(vm.call_property(f_dst, "getPixel32", {Avm2Value::make_int(4), Avm2Value::make_int(4)}).to_uint() == 0xFF00FFFFu);

    // flash.geom Matrix.invert / transformPoint / deltaTransformPoint, Rectangle.union / intersection, Point.polar / interpolate
    auto gm = vm.construct_class(vm.find_class("flash.geom.Matrix"), {
        Avm2Value::make_number(2), Avm2Value::make_number(0), Avm2Value::make_number(0),
        Avm2Value::make_number(3), Avm2Value::make_number(10), Avm2Value::make_number(20)
    });
    auto gp = vm.construct_class(vm.find_class("flash.geom.Point"), {Avm2Value::make_number(5), Avm2Value::make_number(4)});
    auto gp_t = vm.call_property(gm, "transformPoint", {gp});
    assert(vm.get_property(gp_t, "x").to_number() == 20.0 && vm.get_property(gp_t, "y").to_number() == 32.0);
    auto gp_d = vm.call_property(gm, "deltaTransformPoint", {gp});
    assert(vm.get_property(gp_d, "x").to_number() == 10.0 && vm.get_property(gp_d, "y").to_number() == 12.0);
    vm.call_property(gm, "invert", {});
    auto gp_back = vm.call_property(gm, "transformPoint", {gp_t});
    assert(std::fabs(vm.get_property(gp_back, "x").to_number() - 5.0) < 1e-9);
    assert(std::fabs(vm.get_property(gp_back, "y").to_number() - 4.0) < 1e-9);
    auto ra = vm.construct_class(vm.find_class("flash.geom.Rectangle"), {
        Avm2Value::make_number(0), Avm2Value::make_number(0), Avm2Value::make_number(10), Avm2Value::make_number(10)
    });
    auto rb = vm.construct_class(vm.find_class("flash.geom.Rectangle"), {
        Avm2Value::make_number(5), Avm2Value::make_number(5), Avm2Value::make_number(10), Avm2Value::make_number(10)
    });
    auto ri = vm.call_property(ra, "intersection", {rb});
    assert(vm.get_property(ri, "width").to_number() == 5.0 && vm.get_property(ri, "height").to_number() == 5.0);
    auto ru = vm.call_property(ra, "union", {rb});
    assert(vm.get_property(ru, "width").to_number() == 15.0 && vm.get_property(ru, "height").to_number() == 15.0);
    auto p_pol = vm.call_property(Avm2Value::make_class(vm.find_class("flash.geom.Point")), "polar",
                                 {Avm2Value::make_number(10), Avm2Value::make_number(0)});
    assert(std::fabs(vm.get_property(p_pol, "x").to_number() - 10.0) < 1e-9);

    // BitmapData extended operations (perlinNoise, noise, scroll, merge, threshold, getPixels/setPixels,
    // DisplacementMapFilter, ConvolutionFilter)
    {
        auto bd_cls = vm.find_class("flash.display.BitmapData");
        auto rect_cls = vm.find_class("flash.geom.Rectangle");
        auto pt_cls = vm.find_class("flash.geom.Point");
        auto bd_a = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                Avm2Value::make_bool(true), Avm2Value::make_uint(0xFFFF0000u)});
        auto full_rect = vm.construct_class(rect_cls, {Avm2Value::make_number(0), Avm2Value::make_number(0),
                                                       Avm2Value::make_number(8), Avm2Value::make_number(8)});
        auto origin_pt = vm.construct_class(pt_cls, {Avm2Value::make_number(0), Avm2Value::make_number(0)});
        auto bd_b = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                Avm2Value::make_bool(true), Avm2Value::make_uint(0xFF0000FFu)});

        // merge 50% red + 50% blue
        vm.call_property(bd_a, "merge", {bd_b, full_rect, origin_pt,
            Avm2Value::make_uint(128), Avm2Value::make_uint(128),
            Avm2Value::make_uint(128), Avm2Value::make_uint(256)});
        uint32_t merged_px = vm.call_property(bd_a, "getPixel32", {Avm2Value::make_int(0), Avm2Value::make_int(0)}).to_uint();
        assert(((merged_px >> 16) & 0xFFu) >= 126u && ((merged_px >> 16) & 0xFFu) <= 128u);
        assert((merged_px & 0xFFu) >= 126u && (merged_px & 0xFFu) <= 128u);

        // threshold
        uint32_t hits = vm.call_property(bd_b, "threshold", {bd_b, full_rect, origin_pt,
            Avm2Value::make_string("=="), Avm2Value::make_uint(0xFF0000FFu),
            Avm2Value::make_uint(0xFF00FF00u)}).to_uint();
        assert(hits == 64u);
        assert(vm.call_property(bd_b, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(3)}).to_uint() == 0xFF00FF00u);

        // scroll
        vm.call_property(bd_b, "setPixel32", {Avm2Value::make_int(1), Avm2Value::make_int(1), Avm2Value::make_uint(0xFFFFFFFFu)});
        vm.call_property(bd_b, "scroll", {Avm2Value::make_int(2), Avm2Value::make_int(1)});
        assert(vm.call_property(bd_b, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(2)}).to_uint() == 0xFFFFFFFFu);

        // getPixels / setPixels round-trip
        auto px_ba = vm.call_property(bd_b, "getPixels", {full_rect});
        assert(px_ba.obj && px_ba.obj->bytes.size() == 8u * 8u * 4u);
        auto bd_c = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                Avm2Value::make_bool(true), Avm2Value::make_uint(0u)});
        px_ba.obj->byte_pos = 0;
        vm.call_property(bd_c, "setPixels", {full_rect, px_ba});
        assert(vm.call_property(bd_c, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(2)}).to_uint() == 0xFFFFFFFFu);

        // perlinNoise & noise
        vm.call_property(bd_c, "perlinNoise", {Avm2Value::make_number(4), Avm2Value::make_number(4),
            Avm2Value::make_uint(2), Avm2Value::make_int(42), Avm2Value::make_bool(true),
            Avm2Value::make_bool(true), Avm2Value::make_uint(7), Avm2Value::make_bool(true)});
        uint32_t pn_px = vm.call_property(bd_c, "getPixel32", {Avm2Value::make_int(2), Avm2Value::make_int(2)}).to_uint();
        assert(((pn_px >> 16) & 0xFFu) == ((pn_px >> 8) & 0xFFu) && ((pn_px >> 8) & 0xFFu) == (pn_px & 0xFFu));

        vm.call_property(bd_c, "noise", {Avm2Value::make_int(7), Avm2Value::make_int(10),
            Avm2Value::make_int(200), Avm2Value::make_uint(7), Avm2Value::make_bool(false)});

        // DisplacementMapFilter (identity map with 128)
        auto dmf_map = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                   Avm2Value::make_bool(true), Avm2Value::make_uint(0x80808080u)});
        auto dmf_cls = vm.find_class("flash.filters.DisplacementMapFilter");
        auto dmf = vm.construct_class(dmf_cls, {});
        vm.set_property(dmf, "mapBitmap", dmf_map);
        vm.set_property(dmf, "mapPoint", origin_pt);
        vm.set_property(dmf, "componentX", Avm2Value::make_uint(1));
        vm.set_property(dmf, "componentY", Avm2Value::make_uint(2));
        vm.set_property(dmf, "scaleX", Avm2Value::make_number(16));
        vm.set_property(dmf, "scaleY", Avm2Value::make_number(16));
        vm.set_property(dmf, "mode", Avm2Value::make_string("clamp"));
        auto dmf_dst = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                   Avm2Value::make_bool(true), Avm2Value::make_uint(0u)});
        vm.call_property(dmf_dst, "applyFilter", {bd_b, full_rect, origin_pt, dmf});
        assert(vm.call_property(dmf_dst, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(2)}).to_uint() == 0xFFFFFFFFu);

        // ConvolutionFilter (identity 3x3 kernel)
        auto cf_cls = vm.find_class("flash.filters.ConvolutionFilter");
        auto cf = vm.construct_class(cf_cls, {});
        auto mat = vm.create_array();
        double id3[9] = {0,0,0, 0,1,0, 0,0,0};
        for (double v : id3) mat->array_items.push_back(Avm2Value::make_number(v));
        vm.set_property(cf, "matrixX", Avm2Value::make_int(3));
        vm.set_property(cf, "matrixY", Avm2Value::make_int(3));
        vm.set_property(cf, "matrix", Avm2Value::make_object(mat));
        vm.set_property(cf, "divisor", Avm2Value::make_number(1));
        vm.set_property(cf, "bias", Avm2Value::make_number(0));
        vm.set_property(cf, "preserveAlpha", Avm2Value::make_bool(true));
        vm.set_property(cf, "clamp", Avm2Value::make_bool(true));
        auto cf_dst = vm.construct_class(bd_cls, {Avm2Value::make_int(8), Avm2Value::make_int(8),
                                                  Avm2Value::make_bool(true), Avm2Value::make_uint(0u)});
        vm.call_property(cf_dst, "applyFilter", {bd_b, full_rect, origin_pt, cf});
        assert(vm.call_property(cf_dst, "getPixel32", {Avm2Value::make_int(3), Avm2Value::make_int(2)}).to_uint() == 0xFFFFFFFFu);

        // BevelFilter & GradientGlowFilter wired through BitmapData.applyFilter
        auto bev_cls = vm.find_class("flash.filters.BevelFilter");
        auto bev = vm.construct_class(bev_cls, {});
        vm.set_property(bev, "blurX", Avm2Value::make_number(2));
        vm.set_property(bev, "blurY", Avm2Value::make_number(2));
        vm.set_property(bev, "strength", Avm2Value::make_number(1));
        vm.set_property(bev, "distance", Avm2Value::make_number(1));
        vm.set_property(bev, "angle", Avm2Value::make_number(45));
        vm.call_property(cf_dst, "applyFilter", {bd_b, full_rect, origin_pt, bev});
        assert(vm.compat_counts().find("AVM2.BitmapData.applyFilter:BevelFilter") == vm.compat_counts().end());

        auto gg_cls = vm.find_class("flash.filters.GradientGlowFilter");
        auto gg = vm.construct_class(gg_cls, {});
        auto gg_colors = vm.create_array();
        gg_colors->array_items = {Avm2Value::make_uint(0x000000), Avm2Value::make_uint(0xFF0000)};
        auto gg_alphas = vm.create_array();
        gg_alphas->array_items = {Avm2Value::make_number(0.0), Avm2Value::make_number(1.0)};
        auto gg_ratios = vm.create_array();
        gg_ratios->array_items = {Avm2Value::make_number(0.0), Avm2Value::make_number(255.0)};
        vm.set_property(gg, "colors", Avm2Value::make_object(gg_colors));
        vm.set_property(gg, "alphas", Avm2Value::make_object(gg_alphas));
        vm.set_property(gg, "ratios", Avm2Value::make_object(gg_ratios));
        vm.set_property(gg, "blurX", Avm2Value::make_number(2));
        vm.set_property(gg, "blurY", Avm2Value::make_number(2));
        vm.set_property(gg, "strength", Avm2Value::make_number(1));
        vm.call_property(cf_dst, "applyFilter", {bd_b, full_rect, origin_pt, gg});
        assert(vm.compat_counts().find("AVM2.BitmapData.applyFilter:GradientGlowFilter") == vm.compat_counts().end());
    }

    // XML/E4X entity & attribute helpers (inspired by flashporter/as3/as3xml.c)
    {
        assert(f3d_as3::xml_decode_entities("a&lt;b&gt;&amp;&quot;&apos;&#65;&#x42;") == "a<b>&\"'AB");
        assert(f3d_as3::xml_decode_entities("&#65;&#x42;") == "AB");
        assert(f3d_as3::xml_encode_entities("<a&b>") == "&lt;a&amp;b&gt;");
        std::string attr;
        assert(f3d_as3::xml_extract_attr("<node name=\"hero&#33;\">", "name", attr) && attr == "hero!");
        assert(f3d_as3::xml_text_content("<p>Hi <![CDATA[<world>]]> &amp; friends</p>") == "Hi <world> & friends");
    }

    // Gradient ramp & scanline polygon rasterizer (inspired by flashporter/flash/raster.c)
    {
        f3d_as3::GradientRamp ramp;
        ramp.build({0xFF0000, 0x0000FF}, {1.0, 1.0}, {0.0, 255.0}, f3d_as3::GradientSpread::Pad, false);
        assert((ramp.sample(0.0) & 0xFFFFFFu) == 0xFF0000u);
        assert((ramp.sample(1.0) & 0xFFFFFFu) == 0x0000FFu);
        assert((ramp.sample(std::numeric_limits<double>::quiet_NaN()) & 0xFFFFFFu) == 0xFF0000u);
        std::vector<uint32_t> fb(16u * 16u, 0u);
        std::vector<f3d_as3::RasterPoint> quad = {{2, 2}, {10, 2}, {10, 10}, {2, 10}};
        f3d_as3::raster_fill_polygon(fb, 16, 16, quad, false,
            [](int32_t, int32_t) { return 0xFF00FF00u; });
        assert(fb[5u * 16u + 5u] == 0xFF00FF00u);
        assert(fb[0] == 0u);
    }

    // 3DS performance helpers (ReadAheadTracker, FramePacer, VramBudgetTracker)
    {
        f3d_perf::ReadAheadTracker read_ahead(128, 3);
        assert(read_ahead.mark_hint(42));
        assert(!read_ahead.mark_hint(42));
        read_ahead.begin_frame(); read_ahead.begin_frame(); read_ahead.begin_frame();
        assert(read_ahead.mark_hint(42));

        f3d_perf::FramePacer pacer(30.0, 2);
        assert(pacer.advance(40.0) == 1u);
        assert(pacer.advance(200.0) == 2u);

        f3d_perf::VramBudgetTracker vram(1000);
        assert(vram.can_allocate(500));
        vram.track_alloc(900);
        assert(vram.needs_eviction(85));
        vram.track_free(400);
        assert(vram.used_bytes() == 500u && vram.peak_bytes() == 900u);
    }

    // Sound envelope / fade mixer (inspired by flashporter/as3/avm1.h fading[8])
    {
        f3d_as3::SoundEnvelopeMixer<8> mixer;
        mixer.start(7, 100.0, {
            {0u, 32768u, 32768u},
            {44100u, 0u, 16384u}
        });
        assert(mixer.active_count() == 1u);
        double last_vol = -1.0, last_pan = 0.0;
        mixer.tick(600.0, [&](int32_t voice, double vol, double pan) {
            assert(voice == 7);
            last_vol = vol;
            last_pan = pan;
        });
        assert(last_vol > 70.0 && last_vol < 80.0);
        assert(last_pan > 0.0);
        mixer.tick(1200.0, [&](int32_t, double vol, double) { last_vol = vol; });
        assert(mixer.active_count() == 0u);
    }

    // Paged 256x256 bitmap storage & async log ring buffer (inspired by FlashPorter)
    {
        f3d_as3::PagedBitmap pb(600, 400, 0xFF000000u);
        assert(pb.page_cols() == 3u && pb.page_rows() == 2u);
        assert(pb.allocated_pages() == 0u);
        assert(pb.get_pixel(500, 300) == 0xFF000000u);
        pb.set_pixel(500, 300, 0xFFFF00FFu);
        assert(pb.allocated_pages() == 1u);
        assert(pb.get_pixel(500, 300) == 0xFFFF00FFu);
        assert(pb.is_page_dirty(1, 1));
        pb.clear_dirty();
        assert(!pb.is_page_dirty(1, 1));

        f3d_perf::AsyncLogRing<4> log;
        log.push("a"); log.push("b"); log.push("c"); log.push("d"); log.push("e");
        assert(log.size() == 4u && log.dropped() == 1u);
        std::vector<std::string> flushed;
        log.flush([&](const std::string &s) { flushed.push_back(s); });
        assert(flushed.size() == 4u && flushed[0] == "b" && flushed[3] == "e");
    }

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

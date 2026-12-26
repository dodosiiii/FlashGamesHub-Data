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
    vm.call_property(mc, "gotoAndStop", {Avm2Value::make_int(5)});
    assert(vm.get_property(mc, "currentFrame").to_int() == 5);
    vm.call_property(Avm2Value::make_object(vm.stage()), "addChild", {mc});
    assert(vm.get_property(Avm2Value::make_object(vm.stage()), "numChildren").to_int() == 1);

    // Point constructor
    auto pt = vm.construct_class(vm.find_class("flash.geom.Point"), {Avm2Value::make_number(3), Avm2Value::make_number(4)});
    assert(vm.get_property(pt, "x").to_number() == 3.0);
    assert(vm.get_property(pt, "y").to_number() == 4.0);

    // ByteArray writeByte/readByte
    auto ba = vm.construct_class(vm.find_class("flash.utils.ByteArray"), {});
    vm.call_property(ba, "writeByte", {Avm2Value::make_int(0x7A)});
    vm.set_property(ba, "position", Avm2Value::make_int(0));
    assert(vm.call_property(ba, "readByte", {}).to_int() == 0x7A);

    std::cout << "[PASS] AVM2 unit tests\n";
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
    vm.run_scripts(err);
    std::string doc_err;
    auto root = vm.instantiate_document_class(doc_err);
    if (root) {
        std::cout << "  Document root instantiated: " << (root->cls ? root->cls->full_name : "?")
                  << " (children=" << root->children.size() << ")\n";
        for (int f = 0; f < 3; ++f) {
            vm.dispatch_enter_frame();
        }
    } else {
        std::cout << "  Document root note: " << doc_err << "\n";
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
        while (pos < report.size() && shown < 10) {
            size_t nl = report.find('\n', pos);
            if (nl == std::string::npos) break;
            std::cout << "    " << report.substr(pos, nl - pos) << "\n";
            pos = nl + 1;
            ++shown;
        }
        if (lines > 10) std::cout << "    ... (+" << (lines - 10) << " more)\n";
    }
    return 0;
}

int main(int argc, char **argv) {
    if (run_unit_tests() != 0) return 1;
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        if (run_f3d2_smoke(argv[i]) != 0) rc = 1;
    }
    return rc;
}

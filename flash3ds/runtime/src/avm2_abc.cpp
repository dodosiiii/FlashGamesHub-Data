#include "avm2_abc.hpp"

#include <cstdio>
#include <cstring>

namespace f3d_avm2 {

namespace {

bool read_u8(const uint8_t *buf, size_t len, size_t &pos, uint8_t &out) {
    if (pos >= len) return false;
    out = buf[pos++];
    return true;
}

bool read_u16_le(const uint8_t *buf, size_t len, size_t &pos, uint16_t &out) {
    if (pos + 2 > len) return false;
    out = static_cast<uint16_t>(buf[pos]) | (static_cast<uint16_t>(buf[pos + 1]) << 8);
    pos += 2;
    return true;
}

bool read_u32_le(const uint8_t *buf, size_t len, size_t &pos, uint32_t &out) {
    if (pos + 4 > len) return false;
    out = static_cast<uint32_t>(buf[pos]) |
          (static_cast<uint32_t>(buf[pos + 1]) << 8) |
          (static_cast<uint32_t>(buf[pos + 2]) << 16) |
          (static_cast<uint32_t>(buf[pos + 3]) << 24);
    pos += 4;
    return true;
}

bool read_f32_le(const uint8_t *buf, size_t len, size_t &pos, float &out) {
    uint32_t bits = 0;
    if (!read_u32_le(buf, len, pos, bits)) return false;
    std::memcpy(&out, &bits, sizeof(float));
    return true;
}

bool read_f64_le(const uint8_t *buf, size_t len, size_t &pos, double &out) {
    if (pos + 8 > len) return false;
    std::memcpy(&out, buf + pos, sizeof(double));
    pos += 8;
    return true;
}

bool parse_traits(const uint8_t *data, size_t size, size_t &pos,
                  std::vector<AbcTrait> &traits, std::string &error) {
    uint32_t count = 0;
    if (!read_u30(data, size, pos, count)) {
        error = "Truncated trait count";
        return false;
    }
    traits.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        AbcTrait tr;
        if (!read_u30(data, size, pos, tr.name)) {
            error = "Truncated trait name";
            return false;
        }
        uint8_t kind_byte = 0;
        if (!read_u8(data, size, pos, kind_byte)) {
            error = "Truncated trait kind";
            return false;
        }
        tr.kind = kind_byte & 0x0F;
        tr.attr = kind_byte >> 4;
        switch (tr.kind) {
            case TRAIT_Slot:
            case TRAIT_Const:
                if (!read_u30(data, size, pos, tr.slot_id) ||
                    !read_u30(data, size, pos, tr.type_name) ||
                    !read_u30(data, size, pos, tr.vindex)) {
                    error = "Truncated slot/const trait";
                    return false;
                }
                if (tr.vindex != 0) {
                    if (!read_u8(data, size, pos, tr.vkind)) {
                        error = "Truncated slot/const vkind";
                        return false;
                    }
                }
                break;
            case TRAIT_Method:
            case TRAIT_Getter:
            case TRAIT_Setter:
                if (!read_u30(data, size, pos, tr.disp_id) ||
                    !read_u30(data, size, pos, tr.method_or_class)) {
                    error = "Truncated method trait";
                    return false;
                }
                break;
            case TRAIT_Class:
                if (!read_u30(data, size, pos, tr.slot_id) ||
                    !read_u30(data, size, pos, tr.method_or_class)) {
                    error = "Truncated class trait";
                    return false;
                }
                break;
            case TRAIT_Function:
                if (!read_u30(data, size, pos, tr.slot_id) ||
                    !read_u30(data, size, pos, tr.method_or_class)) {
                    error = "Truncated function trait";
                    return false;
                }
                break;
            default:
                error = "Unknown trait kind: " + std::to_string(tr.kind);
                return false;
        }
        if (tr.attr & TRAIT_ATTR_Metadata) {
            uint32_t mcount = 0;
            if (!read_u30(data, size, pos, mcount)) {
                error = "Truncated trait metadata count";
                return false;
            }
            for (uint32_t m = 0; m < mcount; ++m) {
                uint32_t midx = 0;
                if (!read_u30(data, size, pos, midx)) {
                    error = "Truncated trait metadata index";
                    return false;
                }
            }
        }
        traits.push_back(tr);
    }
    return true;
}

} // namespace

bool read_u30(const uint8_t *buf, size_t len, size_t &pos, uint32_t &out) {
    uint32_t result = 0;
    int shift = 0;
    for (int i = 0; i < 5; ++i) {
        if (pos >= len) return false;
        uint8_t b = buf[pos++];
        result |= static_cast<uint32_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
            out = result;
            return true;
        }
        shift += 7;
    }
    out = result;
    return true;
}

bool read_s32(const uint8_t *buf, size_t len, size_t &pos, int32_t &out) {
    uint32_t u = 0;
    if (!read_u30(buf, len, pos, u)) return false;
    out = static_cast<int32_t>(u);
    return true;
}

bool read_s24(const uint8_t *buf, size_t len, size_t &pos, int32_t &out) {
    if (pos + 3 > len) return false;
    int32_t v = static_cast<int32_t>(buf[pos]) |
                (static_cast<int32_t>(buf[pos + 1]) << 8) |
                (static_cast<int32_t>(buf[pos + 2]) << 16);
    if (v & 0x800000) v -= 0x1000000;
    pos += 3;
    out = v;
    return true;
}

const std::string &AbcFile::get_string(uint32_t idx) const {
    static const std::string kEmpty;
    if (idx >= strings.size()) return kEmpty;
    return strings[idx];
}

std::string AbcFile::namespace_name(uint32_t idx) const {
    if (idx == 0 || idx >= namespaces.size()) return "";
    return get_string(namespaces[idx].name);
}

const std::string &AbcFile::multiname_name_ref(uint32_t idx) const {
    static const std::string kStar("*");
    static const std::string kEmpty;
    if (idx == 0 || idx >= multinames.size()) return kStar;
    const AbcMultiname &mn = multinames[idx];
    switch (mn.kind) {
        case MN_QName:
        case MN_QNameA:
        case MN_Multiname:
        case MN_MultinameA:
        case MN_RTQName:
        case MN_RTQNameA:
            return get_string(mn.name);
        case MN_TypeName:
            return multiname_name_ref(mn.type_base);
        default:
            return kEmpty;
    }
}

std::string AbcFile::multiname_name(uint32_t idx) const {
    return multiname_name_ref(idx);
}

std::string AbcFile::multiname_qname(uint32_t idx) const {
    if (idx == 0 || idx >= multinames.size()) return "*";
    const AbcMultiname &mn = multinames[idx];
    if (mn.kind == MN_QName || mn.kind == MN_QNameA) {
        std::string ns = namespace_name(mn.ns);
        std::string nm = get_string(mn.name);
        if (!ns.empty()) return ns + ":" + nm;
        return nm;
    }
    return multiname_name(idx);
}

bool parse_abc(const uint8_t *data, size_t size, AbcFile &out, std::string &error) {
    size_t pos = 0;
    if (!read_u16_le(data, size, pos, out.minor_version) ||
        !read_u16_le(data, size, pos, out.major_version)) {
        error = "Truncated ABC header";
        return false;
    }

    // Constant pool: ints
    uint32_t count = 0;
    if (!read_u30(data, size, pos, count)) { error = "Truncated int count"; return false; }
    out.ints.push_back(0);
    for (uint32_t i = 1; i < count; ++i) {
        int32_t v = 0;
        if (!read_s32(data, size, pos, v)) { error = "Truncated int"; return false; }
        out.ints.push_back(v);
    }

    // uints
    if (!read_u30(data, size, pos, count)) { error = "Truncated uint count"; return false; }
    out.uints.push_back(0);
    for (uint32_t i = 1; i < count; ++i) {
        uint32_t v = 0;
        if (!read_u30(data, size, pos, v)) { error = "Truncated uint"; return false; }
        out.uints.push_back(v);
    }

    // doubles
    if (!read_u30(data, size, pos, count)) { error = "Truncated double count"; return false; }
    out.doubles.push_back(0.0);
    for (uint32_t i = 1; i < count; ++i) {
        double v = 0.0;
        if (!read_f64_le(data, size, pos, v)) { error = "Truncated double"; return false; }
        out.doubles.push_back(v);
    }

    // strings
    if (!read_u30(data, size, pos, count)) { error = "Truncated string count"; return false; }
    out.strings.push_back("");
    out.strings.reserve(count > 0 ? count : 1);
    for (uint32_t i = 1; i < count; ++i) {
        uint32_t slen = 0;
        if (!read_u30(data, size, pos, slen) || pos + slen > size) {
            error = "Truncated string";
            return false;
        }
        out.strings.emplace_back(reinterpret_cast<const char *>(data + pos), slen);
        pos += slen;
    }

    // namespaces
    if (!read_u30(data, size, pos, count)) { error = "Truncated namespace count"; return false; }
    out.namespaces.emplace_back();
    out.namespaces.reserve(count > 0 ? count : 1);
    for (uint32_t i = 1; i < count; ++i) {
        AbcNamespace ns;
        if (!read_u8(data, size, pos, ns.kind) || !read_u30(data, size, pos, ns.name)) {
            error = "Truncated namespace";
            return false;
        }
        out.namespaces.push_back(ns);
    }

    // ns_sets
    if (!read_u30(data, size, pos, count)) { error = "Truncated ns_set count"; return false; }
    out.ns_sets.emplace_back();
    for (uint32_t i = 1; i < count; ++i) {
        AbcNsSet nss;
        uint32_t sc = 0;
        if (!read_u30(data, size, pos, sc)) { error = "Truncated ns_set size"; return false; }
        nss.ns.reserve(sc);
        for (uint32_t j = 0; j < sc; ++j) {
            uint32_t ni = 0;
            if (!read_u30(data, size, pos, ni)) { error = "Truncated ns_set entry"; return false; }
            nss.ns.push_back(ni);
        }
        out.ns_sets.push_back(std::move(nss));
    }

    // multinames
    if (!read_u30(data, size, pos, count)) { error = "Truncated multiname count"; return false; }
    out.multinames.emplace_back();
    out.multinames.reserve(count > 0 ? count : 1);
    for (uint32_t i = 1; i < count; ++i) {
        AbcMultiname mn;
        if (!read_u8(data, size, pos, mn.kind)) { error = "Truncated multiname kind"; return false; }
        switch (mn.kind) {
            case MN_QName:
            case MN_QNameA:
                if (!read_u30(data, size, pos, mn.ns) || !read_u30(data, size, pos, mn.name)) {
                    error = "Truncated QName";
                    return false;
                }
                break;
            case MN_RTQName:
            case MN_RTQNameA:
                if (!read_u30(data, size, pos, mn.name)) {
                    error = "Truncated RTQName";
                    return false;
                }
                break;
            case MN_RTQNameL:
            case MN_RTQNameLA:
                break;
            case MN_Multiname:
            case MN_MultinameA:
                if (!read_u30(data, size, pos, mn.name) || !read_u30(data, size, pos, mn.ns_set)) {
                    error = "Truncated Multiname";
                    return false;
                }
                break;
            case MN_MultinameL:
            case MN_MultinameLA:
                if (!read_u30(data, size, pos, mn.ns_set)) {
                    error = "Truncated MultinameL";
                    return false;
                }
                break;
            case MN_TypeName: {
                uint32_t pc = 0;
                if (!read_u30(data, size, pos, mn.type_base) || !read_u30(data, size, pos, pc)) {
                    error = "Truncated TypeName";
                    return false;
                }
                mn.type_params.reserve(pc);
                for (uint32_t j = 0; j < pc; ++j) {
                    uint32_t tp = 0;
                    if (!read_u30(data, size, pos, tp)) {
                        error = "Truncated TypeName param";
                        return false;
                    }
                    mn.type_params.push_back(tp);
                }
                break;
            }
            default:
                error = "Unknown multiname kind: " + std::to_string(mn.kind);
                return false;
        }
        out.multinames.push_back(std::move(mn));
    }

    // methods
    if (!read_u30(data, size, pos, count)) { error = "Truncated method count"; return false; }
    out.methods.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        AbcMethodInfo mi;
        uint32_t pcount = 0;
        if (!read_u30(data, size, pos, pcount) || !read_u30(data, size, pos, mi.return_type)) {
            error = "Truncated method info";
            return false;
        }
        mi.param_types.reserve(pcount);
        for (uint32_t j = 0; j < pcount; ++j) {
            uint32_t pt = 0;
            if (!read_u30(data, size, pos, pt)) { error = "Truncated param type"; return false; }
            mi.param_types.push_back(pt);
        }
        if (!read_u30(data, size, pos, mi.name) || !read_u8(data, size, pos, mi.flags)) {
            error = "Truncated method name/flags";
            return false;
        }
        if (mi.flags & METHOD_HAS_OPTIONAL) {
            uint32_t oc = 0;
            if (!read_u30(data, size, pos, oc)) { error = "Truncated optional count"; return false; }
            mi.options.reserve(oc);
            for (uint32_t j = 0; j < oc; ++j) {
                AbcOptionalParam op;
                if (!read_u30(data, size, pos, op.val) || !read_u8(data, size, pos, op.kind)) {
                    error = "Truncated optional param";
                    return false;
                }
                mi.options.push_back(op);
            }
        }
        if (mi.flags & METHOD_HAS_PARAM_NAMES) {
            mi.param_names.reserve(pcount);
            for (uint32_t j = 0; j < pcount; ++j) {
                uint32_t pn = 0;
                if (!read_u30(data, size, pos, pn)) { error = "Truncated param name"; return false; }
                mi.param_names.push_back(pn);
            }
        }
        out.methods.push_back(std::move(mi));
    }

    // metadata (skip)
    if (!read_u30(data, size, pos, count)) { error = "Truncated metadata count"; return false; }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t mname = 0, ic = 0;
        if (!read_u30(data, size, pos, mname) || !read_u30(data, size, pos, ic)) {
            error = "Truncated metadata";
            return false;
        }
        for (uint32_t j = 0; j < ic; ++j) {
            uint32_t k = 0, v = 0;
            if (!read_u30(data, size, pos, k) || !read_u30(data, size, pos, v)) {
                error = "Truncated metadata item";
                return false;
            }
        }
    }

    // instances & classes
    uint32_t class_count = 0;
    if (!read_u30(data, size, pos, class_count)) { error = "Truncated class count"; return false; }
    out.instances.reserve(class_count);
    for (uint32_t i = 0; i < class_count; ++i) {
        AbcInstanceInfo inst;
        if (!read_u30(data, size, pos, inst.name) ||
            !read_u30(data, size, pos, inst.super_name) ||
            !read_u8(data, size, pos, inst.flags)) {
            error = "Truncated instance info";
            return false;
        }
        if (inst.flags & CLASS_ProtectedNs) {
            if (!read_u30(data, size, pos, inst.protected_ns)) {
                error = "Truncated protected ns";
                return false;
            }
        }
        uint32_t ifc = 0;
        if (!read_u30(data, size, pos, ifc)) { error = "Truncated interface count"; return false; }
        inst.interfaces.reserve(ifc);
        for (uint32_t j = 0; j < ifc; ++j) {
            uint32_t iface = 0;
            if (!read_u30(data, size, pos, iface)) { error = "Truncated interface"; return false; }
            inst.interfaces.push_back(iface);
        }
        if (!read_u30(data, size, pos, inst.iinit)) { error = "Truncated iinit"; return false; }
        if (!parse_traits(data, size, pos, inst.traits, error)) return false;
        out.instances.push_back(std::move(inst));
    }

    out.classes.reserve(class_count);
    for (uint32_t i = 0; i < class_count; ++i) {
        AbcClassInfo cls;
        if (!read_u30(data, size, pos, cls.cinit)) { error = "Truncated cinit"; return false; }
        if (!parse_traits(data, size, pos, cls.traits, error)) return false;
        out.classes.push_back(std::move(cls));
    }

    // scripts
    if (!read_u30(data, size, pos, count)) { error = "Truncated script count"; return false; }
    out.scripts.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        AbcScriptInfo sc;
        if (!read_u30(data, size, pos, sc.init)) { error = "Truncated script init"; return false; }
        if (!parse_traits(data, size, pos, sc.traits, error)) return false;
        out.scripts.push_back(std::move(sc));
    }

    // method bodies
    if (!read_u30(data, size, pos, count)) { error = "Truncated body count"; return false; }
    out.bodies.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        AbcMethodBody body;
        uint32_t code_len = 0;
        if (!read_u30(data, size, pos, body.method) ||
            !read_u30(data, size, pos, body.max_stack) ||
            !read_u30(data, size, pos, body.local_count) ||
            !read_u30(data, size, pos, body.init_scope_depth) ||
            !read_u30(data, size, pos, body.max_scope_depth) ||
            !read_u30(data, size, pos, code_len)) {
            error = "Truncated method body header";
            return false;
        }
        if (pos + code_len > size) {
            error = "Truncated method body code";
            return false;
        }
        body.code.assign(data + pos, data + pos + code_len);
        pos += code_len;

        uint32_t ecount = 0;
        if (!read_u30(data, size, pos, ecount)) { error = "Truncated exception count"; return false; }
        body.exceptions.reserve(ecount);
        for (uint32_t j = 0; j < ecount; ++j) {
            AbcExceptionInfo ex;
            if (!read_u30(data, size, pos, ex.from) ||
                !read_u30(data, size, pos, ex.to) ||
                !read_u30(data, size, pos, ex.target) ||
                !read_u30(data, size, pos, ex.exc_type) ||
                !read_u30(data, size, pos, ex.var_name)) {
                error = "Truncated exception info";
                return false;
            }
            body.exceptions.push_back(ex);
        }
        if (!parse_traits(data, size, pos, body.traits, error)) return false;

        if (body.method < out.methods.size()) {
            out.methods[body.method].body_index = static_cast<int32_t>(i);
        }
        out.bodies.push_back(std::move(body));
    }

    return true;
}

bool load_f3d2_memory(const uint8_t *data, size_t size, F3d2Package &out, std::string &error) {
    if (size < 36 || std::memcmp(data, "F3D2", 4) != 0) {
        error = "Invalid F3D2 magic or truncated header";
        return false;
    }
    size_t pos = 4;
    uint32_t abc_count = 0, sym_count = 0, bin_count = 0;
    if (!read_u16_le(data, size, pos, out.version) ||
        !read_u16_le(data, size, pos, out.swf_version) ||
        !read_u32_le(data, size, pos, out.width) ||
        !read_u32_le(data, size, pos, out.height) ||
        !read_f32_le(data, size, pos, out.frame_rate) ||
        !read_u32_le(data, size, pos, out.frame_count) ||
        !read_u32_le(data, size, pos, abc_count) ||
        !read_u32_le(data, size, pos, sym_count) ||
        !read_u32_le(data, size, pos, bin_count)) {
        error = "Truncated F3D2 header";
        return false;
    }
    if (out.version != 1) {
        error = "Unsupported F3D2 version: " + std::to_string(out.version);
        return false;
    }

    out.abc_files.reserve(abc_count);
    for (uint32_t i = 0; i < abc_count; ++i) {
        uint32_t flags = 0, data_len = 0;
        uint16_t name_len = 0;
        if (!read_u32_le(data, size, pos, flags) ||
            !read_u16_le(data, size, pos, name_len) ||
            !read_u32_le(data, size, pos, data_len)) {
            error = "Truncated F3D2 ABC header";
            return false;
        }
        if (pos + name_len + data_len > size) {
            error = "Truncated F3D2 ABC payload";
            return false;
        }
        AbcFile abc;
        abc.flags = flags;
        abc.name.assign(reinterpret_cast<const char *>(data + pos), name_len);
        pos += name_len;
        if (!parse_abc(data + pos, data_len, abc, error)) {
            error = "ABC block #" + std::to_string(i) + " ('" + abc.name + "'): " + error;
            return false;
        }
        pos += data_len;
        out.abc_files.push_back(std::move(abc));
    }

    out.symbol_classes.reserve(sym_count);
    for (uint32_t i = 0; i < sym_count; ++i) {
        F3d2SymbolClass sc;
        uint16_t name_len = 0;
        if (!read_u16_le(data, size, pos, sc.character_id) ||
            !read_u16_le(data, size, pos, name_len) ||
            pos + name_len > size) {
            error = "Truncated F3D2 SymbolClass";
            return false;
        }
        sc.name.assign(reinterpret_cast<const char *>(data + pos), name_len);
        pos += name_len;
        out.symbol_classes.push_back(std::move(sc));
    }

    out.binary_data.reserve(bin_count);
    for (uint32_t i = 0; i < bin_count; ++i) {
        F3d2BinaryData bd;
        uint32_t dlen = 0;
        if (!read_u16_le(data, size, pos, bd.character_id) ||
            !read_u32_le(data, size, pos, dlen) ||
            pos + dlen > size) {
            error = "Truncated F3D2 BinaryData";
            return false;
        }
        bd.data.assign(data + pos, data + pos + dlen);
        pos += dlen;
        out.binary_data.push_back(std::move(bd));
    }

    return true;
}

bool load_f3d2_file(const std::string &path, F3d2Package &out, std::string &error) {
    FILE *fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        error = "Failed to open F3D2 file: " + path;
        return false;
    }
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    if (sz < 0) {
        std::fclose(fp);
        error = "Failed to stat F3D2 file: " + path;
        return false;
    }
    std::fseek(fp, 0, SEEK_SET);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    size_t read_n = sz > 0 ? std::fread(buf.data(), 1, buf.size(), fp) : 0;
    std::fclose(fp);
    if (read_n != buf.size()) {
        error = "Failed to read F3D2 file: " + path;
        return false;
    }
    return load_f3d2_memory(buf.data(), buf.size(), out, error);
}

} // namespace f3d_avm2

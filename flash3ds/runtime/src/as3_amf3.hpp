#ifndef FLASH3DS_AS3_AMF3_HPP
#define FLASH3DS_AS3_AMF3_HPP

#include "avm2_vm.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace f3d_avm2 {

// Self-contained AMF3 encoder / decoder for flash.utils.ByteArray.writeObject / readObject
// (inspired by flashporter/as3/bytes.c).
namespace amf3 {

constexpr uint8_t kUndefined = 0x00;
constexpr uint8_t kNull      = 0x01;
constexpr uint8_t kFalse     = 0x02;
constexpr uint8_t kTrue      = 0x03;
constexpr uint8_t kInteger   = 0x04;
constexpr uint8_t kDouble    = 0x05;
constexpr uint8_t kString    = 0x06;
constexpr uint8_t kArray     = 0x09;
constexpr uint8_t kObject    = 0x0A;
constexpr uint8_t kByteArray = 0x0C;

constexpr int kMaxDepth = 64;

inline void write_byte(std::vector<uint8_t> &buf, size_t &pos, uint8_t b) {
    if (pos + 1 > buf.size()) buf.resize(pos + 1, 0);
    buf[pos++] = b;
}

inline void write_u29(std::vector<uint8_t> &buf, size_t &pos, uint32_t v) {
    v &= 0x1FFFFFFFu;
    if (v < 0x80u) {
        write_byte(buf, pos, static_cast<uint8_t>(v));
    } else if (v < 0x4000u) {
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 7) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(v & 0x7Fu));
    } else if (v < 0x200000u) {
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 14) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 7) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(v & 0x7Fu));
    } else {
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 22) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 15) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(((v >> 8) & 0x7Fu) | 0x80u));
        write_byte(buf, pos, static_cast<uint8_t>(v & 0xFFu));
    }
}

inline void write_double_be(std::vector<uint8_t> &buf, size_t &pos, double d) {
    uint64_t u = 0;
    std::memcpy(&u, &d, sizeof(u));
    for (int i = 7; i >= 0; --i) {
        write_byte(buf, pos, static_cast<uint8_t>((u >> (i * 8)) & 0xFFu));
    }
}

struct Encoder {
    std::vector<uint8_t> &buf;
    size_t &pos;
    std::unordered_map<std::string, uint32_t> str_refs;
    uint32_t next_str_ref = 0;
    std::unordered_map<const Avm2Object *, uint32_t> obj_refs;
    uint32_t next_obj_ref = 0;

    void write_string_body(const std::string &s) {
        if (s.empty()) {
            write_u29(buf, pos, 1u); // empty string is never added to reference table
            return;
        }
        auto it = str_refs.find(s);
        if (it != str_refs.end()) {
            write_u29(buf, pos, (it->second << 1));
            return;
        }
        str_refs[s] = next_str_ref++;
        uint32_t len = static_cast<uint32_t>(s.size());
        write_u29(buf, pos, (len << 1) | 1u);
        for (char c : s) write_byte(buf, pos, static_cast<uint8_t>(c));
    }

    void write_value(const Avm2Value &val, int depth = 0) {
        if (depth > kMaxDepth) {
            write_byte(buf, pos, kUndefined);
            return;
        }
        switch (val.type) {
            case Avm2ValueType::Undefined:
                write_byte(buf, pos, kUndefined);
                return;
            case Avm2ValueType::Null:
                write_byte(buf, pos, kNull);
                return;
            case Avm2ValueType::Bool:
                write_byte(buf, pos, val.num.b ? kTrue : kFalse);
                return;
            case Avm2ValueType::Int: {
                int32_t i = val.num.i;
                if (i >= -268435456 && i <= 268435455) {
                    write_byte(buf, pos, kInteger);
                    write_u29(buf, pos, static_cast<uint32_t>(i));
                } else {
                    write_byte(buf, pos, kDouble);
                    write_double_be(buf, pos, static_cast<double>(i));
                }
                return;
            }
            case Avm2ValueType::UInt: {
                uint32_t u = val.num.u;
                if (u <= 268435455u) {
                    write_byte(buf, pos, kInteger);
                    write_u29(buf, pos, u);
                } else {
                    write_byte(buf, pos, kDouble);
                    write_double_be(buf, pos, static_cast<double>(u));
                }
                return;
            }
            case Avm2ValueType::Number:
                write_byte(buf, pos, kDouble);
                write_double_be(buf, pos, val.num.d);
                return;
            case Avm2ValueType::String:
                write_byte(buf, pos, kString);
                write_string_body(val.str);
                return;
            case Avm2ValueType::Object: {
                if (!val.obj) {
                    write_byte(buf, pos, kNull);
                    return;
                }
                const Avm2Object *p = val.obj.get();
                if (p->is_byte_array) {
                    write_byte(buf, pos, kByteArray);
                    auto oit = obj_refs.find(p);
                    if (oit != obj_refs.end()) {
                        write_u29(buf, pos, (oit->second << 1));
                        return;
                    }
                    obj_refs[p] = next_obj_ref++;
                    uint32_t len = static_cast<uint32_t>(p->bytes.size());
                    write_u29(buf, pos, (len << 1) | 1u);
                    for (uint8_t b : p->bytes) write_byte(buf, pos, b);
                    return;
                }
                if (p->is_array) {
                    write_byte(buf, pos, kArray);
                    auto oit = obj_refs.find(p);
                    if (oit != obj_refs.end()) {
                        write_u29(buf, pos, (oit->second << 1));
                        return;
                    }
                    obj_refs[p] = next_obj_ref++;
                    uint32_t dense = static_cast<uint32_t>(p->array_items.size());
                    write_u29(buf, pos, (dense << 1) | 1u);
                    // Associative portion
                    for (const auto &kv : p->props) {
                        if (kv.first.empty()) continue;
                        write_string_body(kv.first);
                        write_value(kv.second, depth + 1);
                    }
                    write_string_body(""); // end of associative section
                    for (uint32_t i = 0; i < dense; ++i) {
                        write_value(p->array_items[i], depth + 1);
                    }
                    return;
                }
                // Generic dynamic object
                write_byte(buf, pos, kObject);
                auto oit = obj_refs.find(p);
                if (oit != obj_refs.end()) {
                    write_u29(buf, pos, (oit->second << 1));
                    return;
                }
                obj_refs[p] = next_obj_ref++;
                write_u29(buf, pos, 0x0Bu); // inline traits, dynamic, 0 sealed properties
                write_string_body("");      // anonymous class name
                for (const auto &kv : p->props) {
                    if (kv.first.empty()) continue;
                    write_string_body(kv.first);
                    write_value(kv.second, depth + 1);
                }
                write_string_body(""); // end of dynamic properties
                return;
            }
            default:
                write_byte(buf, pos, kUndefined);
                return;
        }
    }
};

struct Decoder {
    const std::vector<uint8_t> &buf;
    size_t &pos;
    Avm2VM &vm;
    std::vector<std::string> str_refs;
    std::vector<std::shared_ptr<Avm2Object>> obj_refs;
    bool eof = false;

    bool read_byte(uint8_t &out) {
        if (pos >= buf.size()) { eof = true; return false; }
        out = buf[pos++];
        return true;
    }

    bool read_u29(uint32_t &out) {
        uint32_t r = 0;
        uint8_t b = 0;
        for (int i = 0; i < 3; ++i) {
            if (!read_byte(b)) return false;
            r = (r << 7) | (b & 0x7Fu);
            if ((b & 0x80u) == 0) { out = r; return true; }
        }
        if (!read_byte(b)) return false;
        out = (r << 8) | b;
        return true;
    }

    bool read_double_be(double &out) {
        if (pos + 8 > buf.size()) { eof = true; return false; }
        uint64_t u = 0;
        for (int i = 0; i < 8; ++i) u = (u << 8) | buf[pos++];
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool read_string_body(std::string &out) {
        uint32_t header = 0;
        if (!read_u29(header)) return false;
        if ((header & 1u) == 0) {
            uint32_t idx = header >> 1;
            if (idx >= str_refs.size()) { eof = true; return false; }
            out = str_refs[idx];
            return true;
        }
        uint32_t len = header >> 1;
        if (len == 0) { out.clear(); return true; }
        if (pos + len > buf.size()) { eof = true; return false; }
        out.assign(reinterpret_cast<const char *>(buf.data() + pos), len);
        pos += len;
        str_refs.push_back(out);
        return true;
    }

    Avm2Value read_value(int depth = 0) {
        if (depth > kMaxDepth || eof) return Avm2Value::make_undefined();
        uint8_t marker = 0;
        if (!read_byte(marker)) return Avm2Value::make_undefined();
        switch (marker) {
            case kUndefined: return Avm2Value::make_undefined();
            case kNull:      return Avm2Value::make_null();
            case kFalse:     return Avm2Value::make_bool(false);
            case kTrue:      return Avm2Value::make_bool(true);
            case kInteger: {
                uint32_t u = 0;
                if (!read_u29(u)) return Avm2Value::make_undefined();
                int32_t s = (u & 0x10000000u) ? static_cast<int32_t>(u | 0xE0000000u) : static_cast<int32_t>(u);
                return Avm2Value::make_int(s);
            }
            case kDouble: {
                double d = 0.0;
                if (!read_double_be(d)) return Avm2Value::make_undefined();
                return Avm2Value::make_number(d);
            }
            case kString: {
                std::string s;
                if (!read_string_body(s)) return Avm2Value::make_undefined();
                return Avm2Value::make_string(std::move(s));
            }
            case kArray: {
                uint32_t header = 0;
                if (!read_u29(header)) return Avm2Value::make_undefined();
                if ((header & 1u) == 0) {
                    uint32_t idx = header >> 1;
                    if (idx >= obj_refs.size()) { eof = true; return Avm2Value::make_undefined(); }
                    return Avm2Value::make_object(obj_refs[idx]);
                }
                uint32_t dense = header >> 1;
                auto arr = vm.create_array();
                obj_refs.push_back(arr);
                for (;;) {
                    std::string key;
                    if (!read_string_body(key)) break;
                    if (key.empty()) break;
                    arr->props[key] = read_value(depth + 1);
                }
                arr->array_items.reserve(dense);
                for (uint32_t i = 0; i < dense && !eof; ++i) {
                    arr->array_items.push_back(read_value(depth + 1));
                }
                return Avm2Value::make_object(arr);
            }
            case kObject: {
                uint32_t header = 0;
                if (!read_u29(header)) return Avm2Value::make_undefined();
                if ((header & 1u) == 0) {
                    uint32_t idx = header >> 1;
                    if (idx >= obj_refs.size()) { eof = true; return Avm2Value::make_undefined(); }
                    return Avm2Value::make_object(obj_refs[idx]);
                }
                auto obj = vm.create_object(vm.find_class("Object"));
                obj_refs.push_back(obj);
                if ((header & 2u) != 0) {
                    // Inline traits
                    std::string class_name;
                    if (!read_string_body(class_name)) return Avm2Value::make_object(obj);
                    bool is_ext = (header & 4u) != 0;
                    bool is_dyn = (header & 8u) != 0;
                    uint32_t sealed = header >> 4;
                    std::vector<std::string> prop_names(sealed);
                    for (uint32_t i = 0; i < sealed; ++i) {
                        if (!read_string_body(prop_names[i])) return Avm2Value::make_object(obj);
                    }
                    if (!is_ext) {
                        for (uint32_t i = 0; i < sealed && !eof; ++i) {
                            obj->props[prop_names[i]] = read_value(depth + 1);
                        }
                        if (is_dyn) {
                            for (;;) {
                                std::string key;
                                if (!read_string_body(key)) break;
                                if (key.empty()) break;
                                obj->props[key] = read_value(depth + 1);
                            }
                        }
                    }
                }
                return Avm2Value::make_object(obj);
            }
            case kByteArray: {
                uint32_t header = 0;
                if (!read_u29(header)) return Avm2Value::make_undefined();
                if ((header & 1u) == 0) {
                    uint32_t idx = header >> 1;
                    if (idx >= obj_refs.size()) { eof = true; return Avm2Value::make_undefined(); }
                    return Avm2Value::make_object(obj_refs[idx]);
                }
                uint32_t len = header >> 1;
                auto ba = vm.create_object(vm.find_class("flash.utils.ByteArray"));
                ba->is_byte_array = true;
                obj_refs.push_back(ba);
                if (pos + len > buf.size()) { eof = true; return Avm2Value::make_object(ba); }
                ba->bytes.assign(buf.begin() + static_cast<ptrdiff_t>(pos),
                                 buf.begin() + static_cast<ptrdiff_t>(pos + len));
                pos += len;
                return Avm2Value::make_object(ba);
            }
            default:
                return Avm2Value::make_undefined();
        }
    }
};

} // namespace amf3

} // namespace f3d_avm2

#endif

#ifndef FLASH3DS_AVM2_ABC_HPP
#define FLASH3DS_AVM2_ABC_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace f3d_avm2 {

// Constant pool kinds
enum : uint8_t {
    CONSTANT_Int = 0x03,
    CONSTANT_UInt = 0x04,
    CONSTANT_Double = 0x06,
    CONSTANT_Utf8 = 0x01,
    CONSTANT_True = 0x0B,
    CONSTANT_False = 0x0A,
    CONSTANT_Null = 0x0C,
    CONSTANT_Undefined = 0x00,
    CONSTANT_Namespace = 0x08,
    CONSTANT_PackageNamespace = 0x16,
    CONSTANT_PackageInternalNs = 0x17,
    CONSTANT_ProtectedNamespace = 0x18,
    CONSTANT_ExplicitNamespace = 0x19,
    CONSTANT_StaticProtectedNs = 0x1A,
    CONSTANT_PrivateNs = 0x05,
};

// Multiname kinds
enum : uint8_t {
    MN_QName = 0x07,
    MN_QNameA = 0x0D,
    MN_RTQName = 0x0F,
    MN_RTQNameA = 0x10,
    MN_RTQNameL = 0x11,
    MN_RTQNameLA = 0x12,
    MN_Multiname = 0x09,
    MN_MultinameA = 0x0E,
    MN_MultinameL = 0x1B,
    MN_MultinameLA = 0x1C,
    MN_TypeName = 0x1D,
};

// Trait kinds
enum : uint8_t {
    TRAIT_Slot = 0,
    TRAIT_Method = 1,
    TRAIT_Getter = 2,
    TRAIT_Setter = 3,
    TRAIT_Class = 4,
    TRAIT_Function = 5,
    TRAIT_Const = 6,
};

enum : uint8_t {
    TRAIT_ATTR_Final = 0x01,
    TRAIT_ATTR_Override = 0x02,
    TRAIT_ATTR_Metadata = 0x04,
};

// Method flags
enum : uint8_t {
    METHOD_NEED_ARGUMENTS = 0x01,
    METHOD_NEED_ACTIVATION = 0x02,
    METHOD_NEED_REST = 0x04,
    METHOD_HAS_OPTIONAL = 0x08,
    METHOD_SET_DXNS = 0x40,
    METHOD_HAS_PARAM_NAMES = 0x80,
};

// Class flags
enum : uint8_t {
    CLASS_Sealed = 0x01,
    CLASS_Final = 0x02,
    CLASS_Interface = 0x04,
    CLASS_ProtectedNs = 0x08,
};

struct AbcNamespace {
    uint8_t kind = 0;
    uint32_t name = 0; // index into strings
};

struct AbcNsSet {
    std::vector<uint32_t> ns;
};

struct AbcMultiname {
    uint8_t kind = 0;
    uint32_t ns = 0;
    uint32_t name = 0;
    uint32_t ns_set = 0;
    uint32_t type_base = 0;
    std::vector<uint32_t> type_params;
};

struct AbcOptionalParam {
    uint32_t val = 0;
    uint8_t kind = 0;
};

struct AbcMethodInfo {
    uint32_t return_type = 0;
    std::vector<uint32_t> param_types;
    uint32_t name = 0;
    uint8_t flags = 0;
    std::vector<AbcOptionalParam> options;
    std::vector<uint32_t> param_names;
    int32_t body_index = -1;
};

struct AbcTrait {
    uint32_t name = 0;
    uint8_t kind = 0;
    uint8_t attr = 0;
    uint32_t slot_id = 0;
    uint32_t type_name = 0;
    uint32_t vindex = 0;
    uint8_t vkind = 0;
    uint32_t disp_id = 0;
    uint32_t method_or_class = 0;
};

struct AbcInstanceInfo {
    uint32_t name = 0;
    uint32_t super_name = 0;
    uint8_t flags = 0;
    uint32_t protected_ns = 0;
    std::vector<uint32_t> interfaces;
    uint32_t iinit = 0;
    std::vector<AbcTrait> traits;
};

struct AbcClassInfo {
    uint32_t cinit = 0;
    std::vector<AbcTrait> traits;
};

struct AbcScriptInfo {
    uint32_t init = 0;
    std::vector<AbcTrait> traits;
};

struct AbcExceptionInfo {
    uint32_t from = 0;
    uint32_t to = 0;
    uint32_t target = 0;
    uint32_t exc_type = 0;
    uint32_t var_name = 0;
};

struct AbcMethodBody {
    uint32_t method = 0;
    uint32_t max_stack = 0;
    uint32_t local_count = 0;
    uint32_t init_scope_depth = 0;
    uint32_t max_scope_depth = 0;
    std::vector<uint8_t> code;
    std::vector<AbcExceptionInfo> exceptions;
    std::vector<AbcTrait> traits;
};

struct AbcFile {
    std::string name;
    uint32_t flags = 0;
    uint16_t minor_version = 0;
    uint16_t major_version = 0;

    std::vector<int32_t> ints;
    std::vector<uint32_t> uints;
    std::vector<double> doubles;
    std::vector<std::string> strings;
    std::vector<AbcNamespace> namespaces;
    std::vector<AbcNsSet> ns_sets;
    std::vector<AbcMultiname> multinames;

    std::vector<AbcMethodInfo> methods;
    std::vector<AbcInstanceInfo> instances;
    std::vector<AbcClassInfo> classes;
    std::vector<AbcScriptInfo> scripts;
    std::vector<AbcMethodBody> bodies;

    const std::string &get_string(uint32_t idx) const;
    const std::string &multiname_name_ref(uint32_t idx) const;
    std::string multiname_name(uint32_t idx) const;
    std::string multiname_qname(uint32_t idx) const;
    std::string namespace_name(uint32_t idx) const;
};

struct F3d2SymbolClass {
    uint16_t character_id = 0;
    std::string name;
};

struct F3d2BinaryData {
    uint16_t character_id = 0;
    std::vector<uint8_t> data;
};

struct F3d2Package {
    uint16_t version = 0;
    uint16_t swf_version = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    float frame_rate = 30.0f;
    uint32_t frame_count = 0;
    std::vector<AbcFile> abc_files;
    std::vector<F3d2SymbolClass> symbol_classes;
    std::vector<F3d2BinaryData> binary_data;
};

// Low-level readers (shared by parser & VM)
bool read_u30(const uint8_t *buf, size_t len, size_t &pos, uint32_t &out);
bool read_s32(const uint8_t *buf, size_t len, size_t &pos, int32_t &out);
bool read_s24(const uint8_t *buf, size_t len, size_t &pos, int32_t &out);

bool parse_abc(const uint8_t *data, size_t size, AbcFile &out, std::string &error);
bool load_f3d2_memory(const uint8_t *data, size_t size, F3d2Package &out, std::string &error);
bool load_f3d2_file(const std::string &path, F3d2Package &out, std::string &error);

} // namespace f3d_avm2

#endif // FLASH3DS_AVM2_ABC_HPP

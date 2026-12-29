#ifndef FLASH3DS_AS3_XML_HPP
#define FLASH3DS_AS3_XML_HPP

#include <cctype>
#include <cstdint>
#include <string>

namespace f3d_as3 {

// XML / E4X entity and attribute helpers inspired by flashporter/as3/as3xml.c.

inline void xml_append_utf8(std::string &out, uint32_t c) {
    if (c < 0x80u) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (c >> 6)));
        out.push_back(static_cast<char>(0x80u | (c & 0x3Fu)));
    } else if (c < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (c >> 12)));
        out.push_back(static_cast<char>(0x80u | ((c >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (c & 0x3Fu)));
    } else if (c <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (c >> 18)));
        out.push_back(static_cast<char>(0x80u | ((c >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((c >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (c & 0x3Fu)));
    }
}

// Parse numeric character reference "&#65;" or "&#x41;" at s[pos..].
// Matches flashporter/as3/as3xml.c xml_char_ref range and surrogate guards.
inline uint32_t xml_parse_char_ref(const std::string &s, size_t pos, size_t &consumed) {
    consumed = 0;
    const size_t n = s.size() - pos;
    if (n < 4 || s[pos] != '&' || s[pos + 1] != '#') return 0u;
    const bool hex = (s[pos + 2] == 'x' || s[pos + 2] == 'X');
    size_t i = hex ? 3u : 2u;
    size_t digits = 0;
    uint32_t c = 0;
    const uint32_t base = hex ? 16u : 10u;
    while (i < n && s[pos + i] != ';') {
        const char ch = s[pos + i];
        int d = -1;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (hex && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (hex && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        if (d < 0 || c > 0x10FFFFu / base) return 0u;
        c = c * base + static_cast<uint32_t>(d);
        ++i;
        ++digits;
    }
    if (i >= n || digits == 0 || c == 0u || c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu)) {
        return 0u;
    }
    consumed = i + 1;
    return c;
}

inline std::string xml_decode_entities(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            if (s.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 4; continue; }
            if (s.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 4; continue; }
            if (s.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 5; continue; }
            if (s.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 6; continue; }
            if (s.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 6; continue; }
            size_t consumed = 0;
            uint32_t cp = xml_parse_char_ref(s, i, consumed);
            if (cp != 0u && consumed > 0) {
                xml_append_utf8(out, cp);
                i += consumed;
                continue;
            }
        }
        out.push_back(s[i++]);
    }
    return out;
}

inline std::string xml_encode_entities(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        switch (ch) {
        case '<': out.append("&lt;"); break;
        case '>': out.append("&gt;"); break;
        case '&': out.append("&amp;"); break;
        case '"': out.append("&quot;"); break;
        case '\'': out.append("&apos;"); break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

// Extract the decoded value of attribute `attr_name` from an opening XML tag fragment.
inline bool xml_extract_attr(const std::string &open_tag, const std::string &attr_name,
                             std::string &out_value) {
    out_value.clear();
    if (attr_name.empty()) return false;
    size_t pos = 0;
    while (pos < open_tag.size()) {
        size_t found = open_tag.find(attr_name, pos);
        if (found == std::string::npos) return false;
        const bool left_ok = (found > 0 && std::isspace(static_cast<unsigned char>(open_tag[found - 1])));
        size_t after = found + attr_name.size();
        while (after < open_tag.size() && std::isspace(static_cast<unsigned char>(open_tag[after]))) ++after;
        if (!left_ok || after >= open_tag.size() || open_tag[after] != '=') {
            pos = found + 1;
            continue;
        }
        ++after;
        while (after < open_tag.size() && std::isspace(static_cast<unsigned char>(open_tag[after]))) ++after;
        if (after >= open_tag.size() || (open_tag[after] != '"' && open_tag[after] != '\'')) {
            return false;
        }
        const char quote = open_tag[after++];
        const size_t end = open_tag.find(quote, after);
        if (end == std::string::npos) return false;
        out_value = xml_decode_entities(open_tag.substr(after, end - after));
        return true;
    }
    return false;
}

// Concatenate text content (including CDATA sections) of an XML fragment.
inline std::string xml_text_content(const std::string &xml) {
    std::string out;
    size_t i = 0;
    while (i < xml.size()) {
        if (xml[i] == '<') {
            if (xml.compare(i, 9, "<![CDATA[") == 0) {
                size_t end = xml.find("]]>", i + 9);
                if (end == std::string::npos) break;
                out.append(xml, i + 9, end - (i + 9));
                i = end + 3;
                continue;
            }
            size_t close = xml.find('>', i + 1);
            if (close == std::string::npos) break;
            i = close + 1;
        } else {
            size_t next = xml.find('<', i);
            if (next == std::string::npos) next = xml.size();
            out.append(xml_decode_entities(xml.substr(i, next - i)));
            i = next;
        }
    }
    return out;
}

} // namespace f3d_as3

#endif

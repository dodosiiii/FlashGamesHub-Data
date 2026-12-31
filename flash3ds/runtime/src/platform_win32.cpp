#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <mmsystem.h>
#include <gdiplus.h>

#include "runtime_internal.hpp"

#include <algorithm>
#include <math.h>
#include <map>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <memory>
#include <set>
#include <vector>
#include <fstream>
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>

namespace {
const char *kWindowClass = "Flash3DSHostWindow";
const char *kTextInputClass = "Flash3DSHostTextInput";
const int kAudioChannelCount = 24;
const size_t kMaxSoundDataBytes = 8 * 1024 * 1024;
const int kTextInputEdit = 1001;
const int kTextInputAccept = 1002;
const int kTextInputCancel = 1003;
struct CachedSound {
    WAVEFORMATEX format;
    std::vector<uint8_t> pcm;
};
const size_t kMaxCachedSoundBytes = 64 * 1024 * 1024;
std::map<std::string, CachedSound> g_sound_cache;
size_t g_sound_cache_bytes = 0;

struct AudioVoice {
    HWAVEOUT output;
    WAVEHDR header;
    WAVEFORMATEX format;
    std::vector<uint8_t> pcm;
    uint16_t sound_id;
    uint8_t volume;
    uint32_t instance_id;
};
AudioVoice g_audio_voices[kAudioChannelCount] = {};
uint8_t g_master_volume = 100;
HWND g_window = NULL;
F3DConfig g_config = {};
F3DPlatformInput *g_current_input = NULL;
int g_cursor_x = 0;
int g_cursor_y = 0;
int g_stage_width = 400;
int g_stage_height = 240;
bool g_clip_enabled = false;
int32_t g_clip_x = 0, g_clip_y = 0, g_clip_w = 0, g_clip_h = 0;
bool g_hand_cursor = false;
bool g_mouse_visible = true;
bool g_host_physical_down[256] = {};
uint8_t g_host_physical_codes[256] = {};
ULONG_PTR g_gdiplus_token = 0;
std::map<uint16_t, Gdiplus::Bitmap *> g_bitmap_images;
std::unique_ptr<Gdiplus::PrivateFontCollection> g_private_fonts;
std::map<std::string, bool> g_private_font_results;
std::map<std::string, std::wstring> g_private_font_names;
std::set<std::string> g_missing_font_warnings;
std::string g_private_font_directory;
bool g_private_font_directory_loaded = false;
std::string g_font_pack_root;
std::string g_font_pack_metadata_root;
std::map<std::string, std::string> g_font_pack_aliases;
std::map<std::string, std::string> g_font_pack_files;
bool g_font_pack_metadata_loaded = false;
FILE *g_log_file = NULL;
DWORD g_last_timing_log_ms = 0;

void win32_log_write(const char *format, ...)
{
    if (!g_log_file) return;
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    fprintf(g_log_file, "[%04u-%02u-%02u %02u:%02u:%02u.%03u] ",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list args;
    va_start(args, format);
    vfprintf(g_log_file, format, args);
    va_end(args);
    fputc('\n', g_log_file);
    fflush(g_log_file);
}

std::string executable_directory();

void win32_log_open()
{
    if (g_log_file) return;
    const std::string exe_dir = executable_directory();
    const std::string log_path = exe_dir.empty()
        ? std::string("flash3ds.log")
        : (exe_dir + "\\flash3ds.log");
    g_log_file = fopen(log_path.c_str(), "w");
    g_last_timing_log_ms = 0;
}

void win32_log_close()
{
    if (!g_log_file) return;
    win32_log_write("SHUTDOWN");
    fclose(g_log_file);
    g_log_file = NULL;
}

uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

uint32_t read_u32_le(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

void apply_audio_voice_volume(AudioVoice &voice)
{
    if (!voice.output) return;
    const uint32_t volume = (uint32_t)voice.volume * g_master_volume * 65535u / 10000u;
    const DWORD packed = (DWORD)(volume | (volume << 16));
    waveOutSetVolume(voice.output, packed);
}

void stop_audio_voice(AudioVoice &voice)
{
    if (voice.output) {
        waveOutReset(voice.output);
        waveOutUnprepareHeader(voice.output, &voice.header, sizeof(voice.header));
        waveOutClose(voice.output);
    }
    voice = AudioVoice{};
}

void reclaim_audio_voices(void)
{
    for (AudioVoice &voice : g_audio_voices) {
        if (voice.output && (voice.header.dwFlags & WHDR_DONE)) {
            stop_audio_voice(voice);
        }
    }
}

// Double tampon : on dessine hors ecran puis on affiche d'un seul BitBlt (plus de clignotement).
HDC g_back_dc = NULL;
HBITMAP g_back_bitmap = NULL;
HGDIOBJ g_back_previous = NULL;
Gdiplus::Graphics *g_frame_graphics = NULL;
bool g_window_shown = false;
int g_back_width = 0;
int g_back_height = 0;

void destroy_back_buffer()
{
    if (g_frame_graphics) {
        delete g_frame_graphics;
        g_frame_graphics = NULL;
    }
    if (g_back_dc) {
        if (g_back_previous) SelectObject(g_back_dc, g_back_previous);
        DeleteDC(g_back_dc);
    }
    if (g_back_bitmap) DeleteObject(g_back_bitmap);
    g_back_dc = NULL;
    g_back_bitmap = NULL;
    g_back_previous = NULL;
    g_back_width = g_back_height = 0;
}

HDC frame_dc()
{
    if (!g_window) return NULL;
    RECT client;
    GetClientRect(g_window, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) return NULL;
    if (g_back_dc && width == g_back_width && height == g_back_height) return g_back_dc;
    destroy_back_buffer();
    HDC window_dc = GetDC(g_window);
    if (!window_dc) return NULL;
    g_back_dc = CreateCompatibleDC(window_dc);
    g_back_bitmap = g_back_dc ? CreateCompatibleBitmap(window_dc, width, height) : NULL;
    ReleaseDC(g_window, window_dc);
    if (!g_back_dc || !g_back_bitmap) {
        destroy_back_buffer();
        return NULL;
    }
    g_back_previous = SelectObject(g_back_dc, g_back_bitmap);
    g_back_width = width;
    g_back_height = height;
    return g_back_dc;
}

void release_frame_dc(HDC)
{
}

void apply_stage_clip(HDC device)
{
    if (!device) return;
    SelectClipRgn(device, NULL);
    if (g_frame_graphics) g_frame_graphics->ResetClip();
    if (!g_clip_enabled) {
        return;
    }
    int client_width = g_back_width;
    int client_height = g_back_height;
    float scale = std::min((float)client_width / g_stage_width,
                           (float)client_height / g_stage_height);
    int view_width = (int)(g_stage_width * scale);
    int view_height = (int)(g_stage_height * scale);
    int offset_x = (client_width - view_width) / 2;
    int offset_y = (client_height - view_height) / 2;
    const int cx = offset_x + (int)floor(g_clip_x * scale);
    const int cy = offset_y + (int)floor(g_clip_y * scale);
    const int cr = offset_x + (int)ceil((g_clip_x + g_clip_w) * scale);
    const int cb = offset_y + (int)ceil((g_clip_y + g_clip_h) * scale);
    IntersectClipRect(device, cx, cy, cr, cb);
    if (g_frame_graphics) {
        g_frame_graphics->SetClip(Gdiplus::Rect(cx, cy, std::max(0, cr - cx), std::max(0, cb - cy)));
    }
}

void present_back_buffer()
{
    if (!g_window || !g_back_dc) return;
    HDC window_dc = GetDC(g_window);
    if (!window_dc) return;
    BitBlt(window_dc, 0, 0, g_back_width, g_back_height, g_back_dc, 0, 0, SRCCOPY);
    ReleaseDC(g_window, window_dc);
}

std::string env_or(const char *name, const char *fallback)
{
    const char *value = getenv(name);
    return value && *value ? value : fallback;
}

std::string executable_directory()
{
    char buffer[MAX_PATH] = {};
    DWORD length = GetModuleFileNameA(NULL, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return "";
    }
    std::string path(buffer, (size_t)length);
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? "" : path.substr(0, slash);
}

bool file_exists_win32(const std::string &path)
{
    DWORD attrs = GetFileAttributesA(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::string resolve_romfs_root()
{
    const char *env = getenv("F3D_ROMFS_ROOT");
    if (env && *env) return env;
    const std::string exe_dir = executable_directory();
    if (!exe_dir.empty()) {
        if (file_exists_win32(exe_dir + "\\romfs\\timeline.bin")) {
            return exe_dir + "\\romfs";
        }
        if (file_exists_win32(exe_dir + "\\timeline.bin")) {
            return exe_dir;
        }
    }
    return ".";
}

std::string resolve_save_root()
{
    const char *env = getenv("F3D_SAVE_ROOT");
    if (env && *env) return env;
    const std::string exe_dir = executable_directory();
    if (!exe_dir.empty() &&
        (file_exists_win32(exe_dir + "\\romfs\\timeline.bin") ||
         file_exists_win32(exe_dir + "\\timeline.bin"))) {
        return exe_dir + "\\saves";
    }
    return "saves";
}

std::string resolve_font_pack_root()
{
    const char *env = getenv("F3D_FONT_PACK_ROOT");
    if (env && *env) return env;
    const std::string exe_dir = executable_directory();
    if (!exe_dir.empty() &&
        file_exists_win32(exe_dir + "\\assets\\fonts\\font_families.tsv")) {
        return exe_dir + "\\assets\\fonts";
    }
    return "";
}

std::string fold_font_name(const std::string &name)
{
    std::string folded = name;
    for (char &character : folded) {
        character = (char)tolower((unsigned char)character);
    }
    return folded;
}

bool read_font_manifest(const std::string &path,
                        std::map<std::string, std::string> *entries)
{
    std::ifstream input(path.c_str());
    if (!input) return false;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const size_t separator = line.find('\t');
        if (separator == std::string::npos || separator == 0 ||
            separator + 1 >= line.size()) {
            fprintf(stderr, "Flash3DS: entree de manifeste de polices invalide: %s\n",
                    path.c_str());
            continue;
        }
        (*entries)[fold_font_name(line.substr(0, separator))] =
            line.substr(separator + 1);
    }
    return true;
}

void load_font_pack_metadata()
{
    const std::string root = resolve_font_pack_root();
    if (g_font_pack_metadata_loaded && g_font_pack_metadata_root == root) return;
    g_font_pack_metadata_root = root;
    g_font_pack_root = root;
    g_font_pack_aliases.clear();
    g_font_pack_files.clear();
    g_font_pack_metadata_loaded = true;
    if (root.empty()) return;

    if (!read_font_manifest(root + "\\font_aliases.tsv", &g_font_pack_aliases)) {
        fprintf(stderr, "Flash3DS: manifeste d'alias de polices introuvable dans %s\n",
                root.c_str());
    }
    if (!read_font_manifest(root + "\\font_families.tsv", &g_font_pack_files)) {
        fprintf(stderr, "Flash3DS: manifeste des familles de polices introuvable dans %s\n",
                root.c_str());
    }
}

bool font_name_to_wide(const std::string &name, std::wstring *wide_name)
{
    const int chars = MultiByteToWideChar(
        CP_UTF8, 0, name.c_str(), -1, NULL, 0);
    if (chars <= 1 || chars > 256) return false;
    wide_name->resize((size_t)chars);
    if (!MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, &(*wide_name)[0], chars)) {
        wide_name->clear();
        return false;
    }
    wide_name->pop_back();
    return true;
}

void load_private_font_collection()
{
    const std::string root = resolve_romfs_root();
    const std::string directory = root + "\\fonts";
    if (g_private_font_directory_loaded &&
        g_private_font_directory == directory) return;
    g_private_fonts.reset(new Gdiplus::PrivateFontCollection());
    g_private_font_results.clear();
    g_private_font_names.clear();
    g_private_font_directory = directory;
    g_private_font_directory_loaded = true;

    const char *const extensions[] = {"ttf", "otf"};
    for (const char *extension : extensions) {
        const std::string pattern = directory + "\\*." + extension;
        WIN32_FIND_DATAA entry = {};
        HANDLE search = FindFirstFileA(pattern.c_str(), &entry);
        if (search == INVALID_HANDLE_VALUE) continue;
        do {
            if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::string path = directory + "\\" + entry.cFileName;
            const int chars = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, NULL, 0);
            if (chars <= 1) continue;
            std::wstring wide_path((size_t)chars, L'\0');
            MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, &wide_path[0], chars);
            if (g_private_fonts->AddFontFile(wide_path.c_str()) != Gdiplus::Ok) {
                fprintf(stderr, "Flash3DS: impossible de charger la police personnalisee %s\n",
                        path.c_str());
            }
        } while (FindNextFileA(search, &entry));
        FindClose(search);
    }
}

bool load_private_font(const char *font_face, const wchar_t *font_name,
                       std::wstring *resolved_name)
{
    const std::string family = font_face ? font_face : "";
    if (family.empty() || !font_name || !*font_name) return false;
    std::map<std::string, bool>::const_iterator cached =
        g_private_font_results.find(family);
    if (cached != g_private_font_results.end()) {
        if (cached->second && resolved_name) {
            *resolved_name = g_private_font_names[family];
        }
        return cached->second;
    }
    load_private_font_collection();
    if (!g_private_fonts) {
        g_private_font_results[family] = false;
        return false;
    }

    Gdiplus::FontFamily private_family(font_name, g_private_fonts.get());
    if (private_family.GetLastStatus() == Gdiplus::Ok) {
        g_private_font_results[family] = true;
        g_private_font_names[family] = font_name;
        if (resolved_name) *resolved_name = font_name;
        return true;
    }

    Gdiplus::FontFamily system_family(font_name);
    if (system_family.GetLastStatus() == Gdiplus::Ok) {
        g_private_font_results[family] = false;
        return false;
    }

    load_font_pack_metadata();
    const std::string key = fold_font_name(family);
    std::map<std::string, std::string>::const_iterator alias =
        g_font_pack_aliases.find(key);
    const std::string source_family = alias != g_font_pack_aliases.end()
        ? alias->second : family;
    const std::string source_key = fold_font_name(source_family);
    std::map<std::string, std::string>::const_iterator source_file =
        g_font_pack_files.find(source_key);
    if (source_file == g_font_pack_files.end() || g_font_pack_root.empty()) {
        g_private_font_results[family] = false;
        return false;
    }

    const std::string relative_path = source_file->second;
    if (relative_path.find("..") != std::string::npos ||
        (!relative_path.empty() && (relative_path[0] == '/' || relative_path[0] == '\\'))) {
        fprintf(stderr, "Flash3DS: chemin de police hors du pack: %s\n",
                relative_path.c_str());
        g_private_font_results[family] = false;
        return false;
    }
    std::string path = g_font_pack_root + "\\source\\" + relative_path;
    std::replace(path.begin(), path.end(), '/', '\\');
    const int path_chars = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, NULL, 0);
    if (path_chars <= 1) {
        g_private_font_results[family] = false;
        return false;
    }
    std::wstring wide_path((size_t)path_chars, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wide_path[0], path_chars);
    if (g_private_fonts->AddFontFile(wide_path.c_str()) != Gdiplus::Ok) {
        fprintf(stderr, "Flash3DS: impossible de charger la police du pack %s\n",
                path.c_str());
        g_private_font_results[family] = false;
        return false;
    }
    std::wstring source_name;
    if (!font_name_to_wide(source_family, &source_name)) {
        g_private_font_results[family] = false;
        return false;
    }
    Gdiplus::FontFamily pack_family(source_name.c_str(), g_private_fonts.get());
    const bool loaded = pack_family.GetLastStatus() == Gdiplus::Ok;
    g_private_font_results[family] = loaded;
    if (loaded) {
        g_private_font_names[family] = source_name;
        if (resolved_name) *resolved_name = source_name;
    }
    return loaded;
}

void map_pointer(int client_x, int client_y, F3DPlatformInput *input)
{
    RECT client;
    GetClientRect(g_window, &client);
    int client_width = client.right - client.left;
    int client_height = client.bottom - client.top;
    if (client_width <= 0 || client_height <= 0) {
        return;
    }
    float scale = std::min(
        (float)client_width / g_stage_width,
        (float)client_height / g_stage_height);
    int view_width = (int)(g_stage_width * scale);
    int view_height = (int)(g_stage_height * scale);
    int offset_x = (client_width - view_width) / 2;
    int offset_y = (client_height - view_height) / 2;
    input->pointer_x = std::max(
        0, std::min(g_stage_width - 1,
                    (client_x - offset_x) * g_stage_width / std::max(1, view_width)));
    input->pointer_y = std::max(
        0, std::min(g_stage_height - 1,
                    (client_y - offset_y) * g_stage_height / std::max(1, view_height)));
    g_cursor_x = input->pointer_x;
    g_cursor_y = input->pointer_y;
}

void set_button(F3DButton button, bool pressed)
{
    if (g_current_input && button >= 0 && button < F3D_BUTTON_COUNT) {
        g_current_input->buttons[button] = pressed;
    }
}

uint8_t flash_key_code(WPARAM key)
{
    if (key >= 'A' && key <= 'Z') return (uint8_t)key;
    if (key >= '0' && key <= '9') return (uint8_t)key;
    switch (key) {
    case VK_BACK: return 8;
    case VK_TAB: return 9;
    case VK_RETURN: return 13;
    case VK_SHIFT: return 16;
    case VK_CONTROL: return 17;
    case VK_MENU: return 18;
    case VK_ESCAPE: return 27;
    case VK_SPACE: return 32;
    case VK_PRIOR: return 33;
    case VK_NEXT: return 34;
    case VK_END: return 35;
    case VK_HOME: return 36;
    case VK_LEFT: return 37;
    case VK_UP: return 38;
    case VK_RIGHT: return 39;
    case VK_DOWN: return 40;
    case VK_INSERT: return 45;
    case VK_DELETE: return 46;
    case VK_NUMPAD0: case VK_NUMPAD1: case VK_NUMPAD2: case VK_NUMPAD3:
    case VK_NUMPAD4: case VK_NUMPAD5: case VK_NUMPAD6: case VK_NUMPAD7:
    case VK_NUMPAD8: case VK_NUMPAD9: return (uint8_t)key;
    case VK_MULTIPLY: return 106;
    case VK_ADD: return 107;
    case VK_SUBTRACT: return 109;
    case VK_DECIMAL: return 110;
    case VK_DIVIDE: return 111;
    case VK_F1: case VK_F2: case VK_F3: case VK_F4:
    case VK_F5: case VK_F6: case VK_F7: case VK_F8:
    case VK_F9: case VK_F10: case VK_F11: case VK_F12: return (uint8_t)key;
    case VK_OEM_1: return 186;
    case VK_OEM_PLUS: return 187;
    case VK_OEM_COMMA: return 188;
    case VK_OEM_MINUS: return 189;
    case VK_OEM_PERIOD: return 190;
    case VK_OEM_2: return 191;
    case VK_OEM_3: return 192;
    case VK_OEM_4: return 219;
    case VK_OEM_5: return 220;
    case VK_OEM_6: return 221;
    case VK_OEM_7: return 222;
    default: return 0;
    }
}

int keymap_slot_for_host_key(WPARAM key)
{
    switch (key) {
    case 'Z': return F3D_KEYMAP_A;
    case 'X': return F3D_KEYMAP_B;
    case 'C': return F3D_KEYMAP_X;
    case 'V': return F3D_KEYMAP_Y;
    case 'Q': return F3D_KEYMAP_L;
    case 'E': return F3D_KEYMAP_R;
    case VK_RETURN: return F3D_KEYMAP_START;
    case VK_SHIFT: return F3D_KEYMAP_SELECT;
    case VK_UP: return F3D_KEYMAP_DPAD_UP;
    case VK_DOWN: return F3D_KEYMAP_DPAD_DOWN;
    case VK_LEFT: return F3D_KEYMAP_DPAD_LEFT;
    case VK_RIGHT: return F3D_KEYMAP_DPAD_RIGHT;
    case '1': return F3D_KEYMAP_ZL;
    case '3': return F3D_KEYMAP_ZR;
    case 'I': return F3D_KEYMAP_CSTICK_UP;
    case 'K': return F3D_KEYMAP_CSTICK_DOWN;
    case 'J': return F3D_KEYMAP_CSTICK_LEFT;
    case 'L': return F3D_KEYMAP_CSTICK_RIGHT;
    default: return -1;
    }
}

uint8_t mapped_flash_key_code(WPARAM key)
{
    const int mapping = keymap_slot_for_host_key(key);
    return mapping >= 0 ? g_config.key_codes[mapping] : flash_key_code(key);
}

void update_host_key(WPARAM key, bool pressed)
{
    if (!g_current_input || key >= 256) return;
    const unsigned physical = (unsigned)key;
    if (pressed) {
        if (g_host_physical_down[physical]) return;
        const uint8_t code = mapped_flash_key_code(key);
        bool already_down = false;
        if (code) {
            for (unsigned i = 0; i < 256; ++i) {
                if (g_host_physical_down[i] && g_host_physical_codes[i] == code) {
                    already_down = true;
                    break;
                }
            }
        }
        g_host_physical_down[physical] = true;
        g_host_physical_codes[physical] = code;
        if (code && !already_down) g_current_input->key_pressed[code] = 1;
    } else {
        if (!g_host_physical_down[physical]) return;
        const uint8_t code = g_host_physical_codes[physical];
        g_host_physical_down[physical] = false;
        g_host_physical_codes[physical] = 0;
        bool still_down = false;
        if (code) {
            for (unsigned i = 0; i < 256; ++i) {
                if (g_host_physical_down[i] && g_host_physical_codes[i] == code) {
                    still_down = true;
                    break;
                }
            }
        }
        if (code && !still_down) g_current_input->key_released[code] = 1;
    }
}

void clear_host_keys()
{
    if (!g_current_input) return;
    for (unsigned physical = 0; physical < 256; ++physical) {
        if (g_host_physical_down[physical]) update_host_key((WPARAM)physical, false);
    }
    memset(g_host_physical_down, 0, sizeof(g_host_physical_down));
    memset(g_host_physical_codes, 0, sizeof(g_host_physical_codes));
    memset(g_current_input->key_down, 0, sizeof(g_current_input->key_down));
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_PAINT && g_back_dc) {
        PAINTSTRUCT paint;
        HDC window_dc = BeginPaint(window, &paint);
        BitBlt(window_dc, 0, 0, g_back_width, g_back_height, g_back_dc, 0, 0, SRCCOPY);
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT) {
        SetCursor(g_mouse_visible
            ? LoadCursor(NULL, g_hand_cursor ? IDC_HAND : IDC_ARROW)
            : NULL);
        return TRUE;
    }
    if (g_current_input) {
        switch (message) {
        case WM_MOUSEMOVE:
            map_pointer(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), g_current_input);
            break;
        case WM_LBUTTONDOWN:
            SetCapture(window);
            g_current_input->pointer_pressed = true;
            g_current_input->pointer_down = true;
            map_pointer(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), g_current_input);
            break;
        case WM_LBUTTONUP:
            ReleaseCapture();
            map_pointer(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam), g_current_input);
            g_current_input->pointer_down = false;
            break;
        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
            if (delta != 0) {
                g_current_input->wheel_delta += (int16_t)(delta / 40);
            }
            break;
        }
        case WM_KEYDOWN:
        case WM_KEYUP: {
            bool pressed = message == WM_KEYDOWN;
            update_host_key(wparam, pressed);
            bool was_a_pressed = g_current_input->buttons[F3D_BUTTON_A];
            switch (wparam) {
            case 'Z': set_button(F3D_BUTTON_A, pressed); break;
            case 'X': set_button(F3D_BUTTON_B, pressed); break;
            case 'C': set_button(F3D_BUTTON_X, pressed); break;
            case 'V': set_button(F3D_BUTTON_Y, pressed); break;
            case VK_RETURN: set_button(F3D_BUTTON_START, pressed); break;
            case VK_SHIFT: set_button(F3D_BUTTON_SELECT, pressed); break;
            case 'Q': set_button(F3D_BUTTON_L, pressed); break;
            case 'E': set_button(F3D_BUTTON_R, pressed); break;
            case '1': set_button(F3D_BUTTON_ZL, pressed); break;
            case '3': set_button(F3D_BUTTON_ZR, pressed); break;
            case 'I': set_button(F3D_BUTTON_CSTICK_UP, pressed); break;
            case 'K': set_button(F3D_BUTTON_CSTICK_DOWN, pressed); break;
            case 'J': set_button(F3D_BUTTON_CSTICK_LEFT, pressed); break;
            case 'L': set_button(F3D_BUTTON_CSTICK_RIGHT, pressed); break;
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
                if (pressed && g_config.cursor_mode != F3D_CURSOR_TOUCH) {
                    if (wparam == VK_LEFT) g_cursor_x -= 4;
                    if (wparam == VK_RIGHT) g_cursor_x += 4;
                    if (wparam == VK_UP) g_cursor_y -= 4;
                    if (wparam == VK_DOWN) g_cursor_y += 4;
                    g_cursor_x = std::max(0, std::min(g_cursor_x, g_stage_width - 1));
                    g_cursor_y = std::max(0, std::min(g_cursor_y, g_stage_height - 1));
                    g_current_input->pointer_x = g_cursor_x;
                    g_current_input->pointer_y = g_cursor_y;
                }
                break;
            }
            if (wparam == 'Z' && g_config.cursor_mode != F3D_CURSOR_TOUCH) {
                if (pressed && !was_a_pressed) {
                    g_current_input->pointer_pressed = true;
                }
                g_current_input->pointer_down = pressed;
            }
            break;
        }
        case WM_KILLFOCUS:
            clear_host_keys();
            for (int button = 0; button < F3D_BUTTON_COUNT; ++button)
                set_button((F3DButton)button, false);
            g_current_input->pointer_down = false;
            break;
        case WM_CLOSE:
            g_current_input->quit = true;
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            g_window = NULL;
            return 0;
        }
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

struct TextInputState {
    HWND window;
    HWND edit;
    char *value;
    size_t capacity;
    bool multiline;
    bool password;
    bool accepted;
    bool done;
    bool failed;
};

void finish_text_input(HWND window, bool accept)
{
    TextInputState *state = reinterpret_cast<TextInputState *>(
        GetWindowLongPtrA(window, GWLP_USERDATA));
    if (!state || state->done) return;
    if (accept) {
        const int length = GetWindowTextLengthA(state->edit);
        if (length < 0 || (size_t)length >= state->capacity ||
            GetWindowTextA(state->edit, state->value, (int)state->capacity) != length) {
            state->failed = true;
        } else {
            state->accepted = true;
        }
    }
    state->done = true;
    DestroyWindow(window);
}

LRESULT CALLBACK text_input_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        const CREATESTRUCTA *create = reinterpret_cast<const CREATESTRUCTA *>(lparam);
        SetWindowLongPtrA(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    TextInputState *state = reinterpret_cast<TextInputState *>(
        GetWindowLongPtrA(window, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        if (!state) return -1;
        const int dialog_height = state->multiline ? 240 : 160;
        const int edit_height = state->multiline ? 130 : 42;
        HWND label = CreateWindowExA(
            0, "STATIC", "Saisissez le texte :", WS_CHILD | WS_VISIBLE,
            16, 14, 370, 22, window, NULL, GetModuleHandleA(NULL), NULL);
        DWORD edit_style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | ES_LEFT;
        edit_style |= state->multiline
            ? ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL
            : ES_AUTOHSCROLL;
        if (state->password) edit_style |= ES_PASSWORD;
        state->edit = CreateWindowExA(
            WS_EX_CLIENTEDGE, "EDIT", state->value, edit_style,
            16, 42, 370, edit_height, window,
            (HMENU)(INT_PTR)kTextInputEdit, GetModuleHandleA(NULL), NULL);
        HWND accept = CreateWindowExA(
            0, "BUTTON", "OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            222, dialog_height - 48, 78, 26, window,
            (HMENU)(INT_PTR)kTextInputAccept, GetModuleHandleA(NULL), NULL);
        HWND cancel = CreateWindowExA(
            0, "BUTTON", "Annuler", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            308, dialog_height - 48, 78, 26, window,
            (HMENU)(INT_PTR)kTextInputCancel, GetModuleHandleA(NULL), NULL);
        if (!label || !state->edit || !accept || !cancel) {
            state->failed = true;
            return -1;
        }
        HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        SendMessageA(label, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageA(state->edit, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageA(accept, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageA(cancel, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageA(state->edit, EM_SETLIMITTEXT, (WPARAM)(state->capacity - 1), 0);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wparam) == kTextInputAccept) {
            finish_text_input(window, true);
            return 0;
        }
        if (LOWORD(wparam) == kTextInputCancel) {
            finish_text_input(window, false);
            return 0;
        }
        break;
    case WM_CLOSE:
        finish_text_input(window, false);
        return 0;
    case WM_NCDESTROY:
        if (state) state->done = true;
        SetWindowLongPtrA(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcA(window, message, wparam, lparam);
}

bool register_text_input_class()
{
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXA window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = text_input_proc;
    window_class.hInstance = GetModuleHandleA(NULL);
    window_class.hCursor = LoadCursor(NULL, IDC_ARROW);
    window_class.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    window_class.lpszClassName = kTextInputClass;
    if (!RegisterClassExA(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    registered = true;
    return true;
}

bool register_window_class()
{
    static bool registered = false;
    if (registered) {
        return true;
    }
    WNDCLASSEXA window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = GetModuleHandleA(NULL);
    window_class.hCursor = LoadCursor(NULL, IDC_ARROW);
    window_class.lpszClassName = kWindowClass;
    if (!RegisterClassExA(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    registered = true;
    return true;
}
}

void f3d_platform_debug_log(const char *category, const char *message)
{
    if (!category) category = "RUNTIME";
    if (!message) message = "";
    win32_log_write("[%s] %s", category, message);
    fprintf(stderr, "[%s] %s\n", category, message);
}

FILE *f3d_platform_open(const char *path, const char *mode)
{
    if (!path || !mode) {
        return NULL;
    }
    std::string resolved(path);
    const char prefix[] = "romfs:/";
    if (resolved.compare(0, sizeof(prefix) - 1, prefix) == 0) {
        std::string root = resolve_romfs_root();
        resolved = root + "\\" + resolved.substr(sizeof(prefix) - 1);
        std::replace(resolved.begin(), resolved.end(), '/', '\\');
    }
    return fopen(resolved.c_str(), mode);
}

int f3d_platform_save_path(
    const F3DConfig *config, const char *key, char *out, size_t capacity)
{
    if (!config || !key || !out || capacity == 0) {
        return -1;
    }
    std::string root = resolve_save_root();
    CreateDirectoryA(root.c_str(), NULL);
    std::string game_dir = root + "\\" + config->game_id;
    CreateDirectoryA(game_dir.c_str(), NULL);
    int written = snprintf(out, capacity, "%s\\%s.sav", game_dir.c_str(), key);
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

int f3d_platform_replace_file(const char *source, const char *destination)
{
    if (!source || !destination) return -1;
    return MoveFileExA(source, destination,
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}

int f3d_platform_user_ini_path(const F3DConfig *config, char *out, size_t capacity)
{
    if (!config || !out || capacity == 0) return -1;
    std::string root = resolve_save_root();
    CreateDirectoryA(root.c_str(), NULL);
    std::string game_dir = root + "\\" + config->game_id;
    CreateDirectoryA(game_dir.c_str(), NULL);
    int written = snprintf(out, capacity, "%s\\game.ini", game_dir.c_str());
    return written > 0 && (size_t)written < capacity ? 0 : -1;
}

void f3d_platform_learn_key(uint8_t)
{
}

int f3d_platform_init(const F3DConfig *config)
{
    if (!config || !register_window_class()) {
        return -1;
    }
    g_config = *config;
    memset(g_host_physical_down, 0, sizeof(g_host_physical_down));
    memset(g_host_physical_codes, 0, sizeof(g_host_physical_codes));
    g_hand_cursor = false;
    Gdiplus::GdiplusStartupInput gdiplus_input;
    if (Gdiplus::GdiplusStartup(&g_gdiplus_token, &gdiplus_input, NULL) != Gdiplus::Ok) {
        g_gdiplus_token = 0;
        return -1;
    }
    g_stage_width = config->screen_width;
    g_stage_height = config->screen_height;
    g_cursor_x = g_stage_width / 2;
    g_cursor_y = g_stage_height / 2;
    win32_log_open();
    win32_log_write("INIT game_id=%s screen=%dx%d fps=%.2f cursor_mode=%d romfs=%s",
                    config->game_id, config->screen_width, config->screen_height,
                    config->frame_rate, (int)config->cursor_mode,
                    resolve_romfs_root().c_str());
    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT bounds = {0, 0, config->screen_width, config->screen_height};
    AdjustWindowRect(&bounds, style, FALSE);
    g_window = CreateWindowExA(
        0, kWindowClass, "Flash3DS - runtime de test", style,
        CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left,
        bounds.bottom - bounds.top, NULL, NULL, GetModuleHandleA(NULL), NULL);
    return g_window ? 0 : -1;
}

void f3d_platform_shutdown(void)
{
    f3d_platform_stop_sounds();
    for (std::map<uint16_t, Gdiplus::Bitmap *>::iterator it = g_bitmap_images.begin();
         it != g_bitmap_images.end(); ++it) {
        delete it->second;
    }
    g_bitmap_images.clear();
    g_private_fonts.reset();
    g_private_font_results.clear();
    g_missing_font_warnings.clear();
    g_private_font_directory.clear();
    g_private_font_directory_loaded = false;
    g_sound_cache.clear();
    g_sound_cache_bytes = 0;
    if (g_gdiplus_token) {
        Gdiplus::GdiplusShutdown(g_gdiplus_token);
        g_gdiplus_token = 0;
    }
    destroy_back_buffer();
    if (g_window) {
        DestroyWindow(g_window);
        g_window = NULL;
    }
    g_current_input = NULL;
    win32_log_close();
}

void f3d_platform_set_stage_size(int width, int height)
{
    g_stage_width = width;
    g_stage_height = height;
    g_cursor_x = width / 2;
    g_cursor_y = height / 2;
    win32_log_write("STAGE size=%dx%d", width, height);
}

uint32_t f3d_platform_milliseconds(void)
{
    return GetTickCount();
}

void f3d_platform_sleep(uint32_t milliseconds)
{
    Sleep(milliseconds);
}

bool f3d_platform_is_paused(void)
{
    return false;
}

void f3d_platform_set_runtime_timings(
    uint32_t action_ms, uint32_t render_ms, uint32_t instruction_count,
    uint32_t script_call_count, uint32_t max_script_instructions,
    uint32_t max_script_context, uint32_t max_script_frame,
    uint32_t vm_time_ms, uint32_t input_time_ms, uint32_t update_time_ms,
    uint32_t movieclip_count, uint32_t active_clip_count)
{
    if (!g_log_file) return;
    const DWORD now = GetTickCount();
    const bool spike = action_ms > 50 || render_ms > 50 || instruction_count > 50000;
    if (!spike && g_last_timing_log_ms != 0 && (now - g_last_timing_log_ms) < 1000) {
        return;
    }
    g_last_timing_log_ms = now;
    win32_log_write(
        "%s action_ms=%u render_ms=%u instr=%u calls=%u max_instr=%u(ctx=%u,frame=%u) vm_ms=%u input_ms=%u update_ms=%u clips=%u active=%u",
        spike ? "SPIKE" : "FRAME",
        action_ms, render_ms, instruction_count, script_call_count,
        max_script_instructions, max_script_context, max_script_frame,
        vm_time_ms, input_time_ms, update_time_ms,
        movieclip_count, active_clip_count);
}

void f3d_platform_poll(F3DPlatformInput *input)
{
    reclaim_audio_voices();
    g_current_input = input;
    input->pointer_pressed = false;
    input->wheel_delta = 0;
    memset(input->key_pressed, 0, sizeof(input->key_pressed));
    memset(input->key_released, 0, sizeof(input->key_released));
    MSG message;
    while (PeekMessageA(&message, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageA(&message);
    }
    memset(input->key_down, 0, sizeof(input->key_down));
    for (unsigned physical = 0; physical < 256; ++physical) {
        if (g_host_physical_down[physical] && g_host_physical_codes[physical])
            input->key_down[g_host_physical_codes[physical]] = 1;
    }
    g_current_input = NULL;
}

int f3d_platform_text_input(const char *initial, char *output, size_t capacity,
                            bool multiline, bool password)
{
    if (!g_window || !output || capacity < 2 || capacity > (size_t)INT_MAX ||
        !register_text_input_class()) return -1;

    std::vector<char> value(capacity, '\0');
    snprintf(value.data(), value.size(), "%s", initial ? initial : "");
    TextInputState state = {};
    state.value = value.data();
    state.capacity = capacity;
    state.multiline = multiline;
    state.password = password;

    RECT owner_bounds = {};
    if (!GetWindowRect(g_window, &owner_bounds)) return -1;
    const int width = 420;
    const int height = multiline ? 240 : 160;
    const int owner_width = (int)(owner_bounds.right - owner_bounds.left);
    const int owner_height = (int)(owner_bounds.bottom - owner_bounds.top);
    const int x = (int)owner_bounds.left + std::max(0, (owner_width - width) / 2);
    const int y = (int)owner_bounds.top + std::max(0, (owner_height - height) / 2);

    EnableWindow(g_window, FALSE);
    state.window = CreateWindowExA(
        WS_EX_DLGMODALFRAME, kTextInputClass, "Flash3DS - saisie de texte",
        WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, width, height,
        g_window, NULL, GetModuleHandleA(NULL), &state);
    if (!state.window) {
        EnableWindow(g_window, TRUE);
        SetActiveWindow(g_window);
        return -1;
    }

    ShowWindow(state.window, SW_SHOW);
    UpdateWindow(state.window);
    SetFocus(state.edit);
    MSG message;
    while (!state.done) {
        const BOOL result = GetMessageA(&message, NULL, 0, 0);
        if (result == -1) {
            state.failed = true;
            break;
        }
        if (result == 0) {
            PostQuitMessage((int)message.wParam);
            state.failed = true;
            break;
        }
        if (!IsDialogMessageA(state.window, &message)) {
            TranslateMessage(&message);
            DispatchMessageA(&message);
        }
    }

    if (IsWindow(state.window)) DestroyWindow(state.window);
    if (g_window && IsWindow(g_window)) {
        EnableWindow(g_window, TRUE);
        SetActiveWindow(g_window);
        SetFocus(g_window);
    }
    if (state.failed) return -1;
    if (!state.accepted) return 0;
    memcpy(output, value.data(), capacity);
    return 1;
}

void f3d_platform_set_hand_cursor(bool enabled)
{
    g_hand_cursor = enabled;
    SetCursor(g_mouse_visible ? LoadCursor(NULL, enabled ? IDC_HAND : IDC_ARROW) : NULL);
}

void f3d_platform_set_mouse_visible(bool visible)
{
    g_mouse_visible = visible;
    if (g_window) {
        POINT pt;
        if (GetCursorPos(&pt) && ScreenToClient(g_window, &pt)) {
            RECT rc;
            GetClientRect(g_window, &rc);
            if (PtInRect(&rc, pt)) {
                SetCursor(visible
                    ? LoadCursor(NULL, g_hand_cursor ? IDC_HAND : IDC_ARROW)
                    : NULL);
            }
        }
    }
}

void f3d_platform_begin_frame(uint32_t background_color)
{
    g_clip_enabled = false;
    if (!g_window) {
        return;
    }
    if (!g_window_shown) {
        ShowWindow(g_window, SW_SHOW);
        UpdateWindow(g_window);
        g_window_shown = true;
    }
    HDC device = frame_dc();
    if (device) {
        SelectClipRgn(device, NULL);
        RECT client = {0, 0, g_back_width, g_back_height};
        HBRUSH background = CreateSolidBrush(RGB(
            (background_color >> 24) & 0xFF,
            (background_color >> 16) & 0xFF,
            (background_color >> 8) & 0xFF));
        if (background) {
            FillRect(device, &client, background);
            DeleteObject(background);
        }
        if (g_frame_graphics) {
            delete g_frame_graphics;
            g_frame_graphics = NULL;
        }
        if (g_gdiplus_token) {
            g_frame_graphics = new Gdiplus::Graphics(device);
            g_frame_graphics->SetCompositingQuality(Gdiplus::CompositingQualityHighSpeed);
            g_frame_graphics->SetInterpolationMode(Gdiplus::InterpolationModeBilinear);
            g_frame_graphics->SetSmoothingMode(Gdiplus::SmoothingModeHighSpeed);
            g_frame_graphics->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g_frame_graphics->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighSpeed);
        }
        release_frame_dc(device);
    }
}

bool f3d_platform_begin_zoom_pass(uint32_t)
{
    return false;
}

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height)
{
    g_clip_enabled = enabled;
    g_clip_x = x; g_clip_y = y; g_clip_w = width; g_clip_h = height;
}

void f3d_platform_set_blend_mode(uint8_t mode)
{
    (void)mode;
}

bool f3d_platform_supports_stencil(void) { return false; }
void f3d_platform_stencil_begin_mask(void) {}
void f3d_platform_stencil_apply_mask(void) {}
void f3d_platform_stencil_end_mask(void) {}
void f3d_platform_stencil_close_mask(void) {}

void f3d_platform_draw_argb_bitmap(uintptr_t cache_id, uint32_t version,
                                   uint32_t width, uint32_t height,
                                   const uint32_t *pixels, const F3DRect *rect)
{
    (void)cache_id;
    (void)version;
    HDC device = frame_dc();
    if (!device || !rect || !pixels || width == 0 || height == 0) return;
    const uint8_t node_alpha = static_cast<uint8_t>(rect->color & 0xFFu);
    if (node_alpha == 0u) return;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height); // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *dib_bits = nullptr;
    HBITMAP dib = CreateDIBSection(device, &bmi, DIB_RGB_COLORS, &dib_bits, NULL, 0);
    if (!dib || !dib_bits) {
        if (dib) DeleteObject(dib);
        return;
    }
    // Premultiply ARGB32 pixels for GDI AlphaBlend.
    uint32_t *dst = static_cast<uint32_t *>(dib_bits);
    const size_t total = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < total; ++i) {
        const uint32_t px = pixels[i];
        const uint32_t a = (px >> 24) & 0xFFu;
        const uint32_t r = (((px >> 16) & 0xFFu) * a) / 255u;
        const uint32_t g = (((px >> 8) & 0xFFu) * a) / 255u;
        const uint32_t b = ((px & 0xFFu) * a) / 255u;
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }

    HDC mem_dc = CreateCompatibleDC(device);
    if (mem_dc) {
        HGDIOBJ old_obj = SelectObject(mem_dc, dib);
        const int dx = rect->x;
        const int dy = rect->y;
        const int dw = rect->width > 0 ? rect->width : static_cast<int>(width);
        const int dh = rect->height > 0 ? rect->height : static_cast<int>(height);
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = node_alpha;
        bf.AlphaFormat = AC_SRC_ALPHA;
        AlphaBlend(device, dx, dy, dw, dh, mem_dc, 0, 0,
                   static_cast<int>(width), static_cast<int>(height), bf);
        SelectObject(mem_dc, old_obj);
        DeleteDC(mem_dc);
    }
    DeleteObject(dib);
}

int f3d_platform_play_sound(uint16_t sound_id, uint16_t loops, uint8_t flags,
                            uint8_t volume, uint32_t instance_id,
                            const char *asset_directory, uint16_t asset_file_id)
{
    reclaim_audio_voices();
    if (loops == 0) loops = 1;
    if (flags & F3D_SOUND_EVENT_NO_MULTIPLE) {
        for (const AudioVoice &voice : g_audio_voices) {
            if (voice.output && voice.sound_id == sound_id) return 0;
        }
    }
    char filename[512];
    std::string root = asset_directory ? asset_directory : "";
    if (asset_directory) {
        const char prefix[] = "romfs:/";
        if (root.compare(0, sizeof(prefix) - 1, prefix) == 0) {
            root = resolve_romfs_root() + "\\" +
                   root.substr(sizeof(prefix) - 1);
        }
        std::replace(root.begin(), root.end(), '/', '\\');
    } else {
        root = resolve_romfs_root();
    }
    int written = snprintf(filename, sizeof(filename), "%s\\sounds\\%u.wav",
                           root.c_str(), (unsigned)asset_file_id);
    if (written <= 0 || (size_t)written >= sizeof(filename)) {
        return -1;
    }
    const std::string cache_key(filename);
    auto cached_it = g_sound_cache.find(cache_key);
    const WAVEFORMATEX *cached_fmt = NULL;
    const uint8_t *pcm = NULL;
    size_t pcm_length = 0;
    std::vector<uint8_t> temp_pcm;
    WAVEFORMATEX temp_fmt = {};
    if (cached_it != g_sound_cache.end()) {
        cached_fmt = &cached_it->second.format;
        pcm = cached_it->second.pcm.data();
        pcm_length = cached_it->second.pcm.size();
    } else {
        FILE *file = fopen(filename, "rb");
        if (!file) return -1;
        if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return -1; }
        const long file_length = ftell(file);
        if (file_length < 44 || (size_t)file_length > kMaxSoundDataBytes + 4096 ||
            fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            return -1;
        }
        std::vector<uint8_t> wav((size_t)file_length);
        const bool read_ok = fread(wav.data(), 1, wav.size(), file) == wav.size();
        fclose(file);
        if (!read_ok || memcmp(wav.data(), "RIFF", 4) != 0 ||
            memcmp(wav.data() + 8, "WAVE", 4) != 0) return -1;

        uint16_t format = 0, channels = 0, bits_per_sample = 0, block_align = 0;
        uint32_t sample_rate = 0, byte_rate = 0;
        const uint8_t *wav_pcm = NULL;
        size_t wav_pcm_length = 0;
        for (size_t offset = 12; offset + 8 <= wav.size();) {
            const uint8_t *chunk = wav.data() + offset;
            const uint32_t chunk_length = read_u32_le(chunk + 4);
            const size_t data_offset = offset + 8;
            if ((size_t)chunk_length > wav.size() - data_offset) return -1;
            if (memcmp(chunk, "fmt ", 4) == 0 && chunk_length >= 16) {
                format = read_u16_le(wav.data() + data_offset);
                channels = read_u16_le(wav.data() + data_offset + 2);
                sample_rate = read_u32_le(wav.data() + data_offset + 4);
                byte_rate = read_u32_le(wav.data() + data_offset + 8);
                block_align = read_u16_le(wav.data() + data_offset + 12);
                bits_per_sample = read_u16_le(wav.data() + data_offset + 14);
            } else if (memcmp(chunk, "data", 4) == 0) {
                wav_pcm = wav.data() + data_offset;
                wav_pcm_length = chunk_length;
            }
            offset = data_offset + chunk_length + (chunk_length & 1);
        }
        if (format != WAVE_FORMAT_PCM || (channels != 1 && channels != 2) ||
            bits_per_sample != 16 || sample_rate == 0 || block_align != channels * 2 ||
            byte_rate != sample_rate * block_align || !wav_pcm || wav_pcm_length == 0 ||
            wav_pcm_length > kMaxSoundDataBytes || wav_pcm_length % block_align != 0) return -1;

        temp_fmt = {};
        temp_fmt.wFormatTag = WAVE_FORMAT_PCM;
        temp_fmt.nChannels = channels;
        temp_fmt.nSamplesPerSec = sample_rate;
        temp_fmt.wBitsPerSample = bits_per_sample;
        temp_fmt.nBlockAlign = block_align;
        temp_fmt.nAvgBytesPerSec = byte_rate;
        if (g_sound_cache_bytes + wav_pcm_length <= kMaxCachedSoundBytes) {
            CachedSound entry;
            entry.format = temp_fmt;
            entry.pcm.assign(wav_pcm, wav_pcm + wav_pcm_length);
            g_sound_cache_bytes += wav_pcm_length;
            auto inserted = g_sound_cache.emplace(cache_key, std::move(entry)).first;
            cached_fmt = &inserted->second.format;
            pcm = inserted->second.pcm.data();
            pcm_length = inserted->second.pcm.size();
        } else {
            temp_pcm.assign(wav_pcm, wav_pcm + wav_pcm_length);
            cached_fmt = &temp_fmt;
            pcm = temp_pcm.data();
            pcm_length = temp_pcm.size();
        }
    }

    int channel = -1;
    for (int candidate = 0; candidate < kAudioChannelCount; ++candidate) {
        if (!g_audio_voices[candidate].output) { channel = candidate; break; }
    }
    if (channel < 0) return -1;
    AudioVoice &voice = g_audio_voices[channel];
    voice.pcm.assign(pcm, pcm + pcm_length);
    voice.sound_id = sound_id;
    voice.volume = volume > 100 ? 100 : volume;
    voice.instance_id = instance_id;
    voice.format = *cached_fmt;
    if (waveOutOpen(&voice.output, WAVE_MAPPER, &voice.format, 0, 0, CALLBACK_NULL) !=
        MMSYSERR_NOERROR) {
        stop_audio_voice(voice);
        return -1;
    }
    voice.header = {};
    voice.header.lpData = (LPSTR)voice.pcm.data();
    voice.header.dwBufferLength = (DWORD)voice.pcm.size();
    DWORD loop_flags = 0;
    if (loops > 1) {
        loop_flags = WHDR_BEGINLOOP | WHDR_ENDLOOP;
        voice.header.dwLoops = loops == F3D_SOUND_LOOP_FOREVER ? 0 : loops;
    }
    if (waveOutPrepareHeader(voice.output, &voice.header, sizeof(voice.header)) !=
        MMSYSERR_NOERROR) {
        stop_audio_voice(voice);
        return -1;
    }
    voice.header.dwFlags |= loop_flags;
    apply_audio_voice_volume(voice);
    if (waveOutWrite(voice.output, &voice.header, sizeof(voice.header)) != MMSYSERR_NOERROR) {
        stop_audio_voice(voice);
        return -1;
    }
    return 0;
}

void f3d_platform_stop_sound(uint16_t sound_id)
{
    for (AudioVoice &voice : g_audio_voices) {
        if (voice.output && voice.sound_id == sound_id) stop_audio_voice(voice);
    }
}

void f3d_platform_stop_sounds(void)
{
    for (AudioVoice &voice : g_audio_voices) stop_audio_voice(voice);
}

void f3d_platform_set_master_volume(uint8_t volume)
{
    g_master_volume = volume > 100 ? 100 : volume;
    for (AudioVoice &voice : g_audio_voices) apply_audio_voice_volume(voice);
}

void f3d_platform_set_sound_volume(uint32_t instance_id, uint8_t volume)
{
    for (AudioVoice &voice : g_audio_voices) {
        if (voice.output && voice.instance_id == instance_id) {
            voice.volume = volume > 100 ? 100 : volume;
            apply_audio_voice_volume(voice);
        }
    }
}

void f3d_platform_stop_sound_instance(uint32_t instance_id)
{
    for (AudioVoice &voice : g_audio_voices) {
        if (voice.output && voice.instance_id == instance_id) stop_audio_voice(voice);
    }
}

void f3d_platform_draw_rect(const F3DRect *rect)
{
    if (!g_window || !rect || (rect->color & 0xFF) == 0) {
        return;
    }
    HDC device = frame_dc();
    if (!device) {
        return;
    }
    apply_stage_clip(device);
    RECT client;
    GetClientRect(g_window, &client);
    int client_width = client.right - client.left;
    int client_height = client.bottom - client.top;
    float scale = std::min(
        (float)client_width / g_stage_width,
        (float)client_height / g_stage_height);
    int view_width = (int)(g_stage_width * scale);
    int view_height = (int)(g_stage_height * scale);
    int offset_x = (client_width - view_width) / 2;
    int offset_y = (client_height - view_height) / 2;
    RECT bounds = {
        offset_x + (int)(rect->x * scale),
        offset_y + (int)(rect->y * scale),
        offset_x + (int)((rect->x + rect->width) * scale),
        offset_y + (int)((rect->y + rect->height) * scale),
    };
    COLORREF color = RGB(
        (rect->color >> 24) & 0xFF,
        (rect->color >> 16) & 0xFF,
        (rect->color >> 8) & 0xFF);
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        release_frame_dc(device);
        return;
    }
    const uint8_t alpha = (uint8_t)(rect->color & 0xFF);
    const uint8_t r = (uint8_t)((rect->color >> 24) & 0xFF);
    const uint8_t g = (uint8_t)((rect->color >> 16) & 0xFF);
    const uint8_t b = (uint8_t)((rect->color >> 8) & 0xFF);
    if (!rect->is_polygon && alpha == 255) {
        HBRUSH brush = CreateSolidBrush(color);
        if (brush) {
            FillRect(device, &bounds, brush);
            DeleteObject(brush);
        }
        release_frame_dc(device);
        return;
    }
    std::unique_ptr<Gdiplus::Graphics> fallback_graphics;
    Gdiplus::Graphics *graphics = g_frame_graphics;
    if (!graphics) {
        fallback_graphics.reset(new Gdiplus::Graphics(device));
        graphics = fallback_graphics.get();
        graphics->SetSmoothingMode(Gdiplus::SmoothingModeHighSpeed);
        graphics->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighSpeed);
    }
    Gdiplus::SolidBrush brush(Gdiplus::Color(alpha, r, g, b));
    if (!rect->is_polygon) {
        graphics->FillRectangle(&brush, bounds.left, bounds.top, width, height);
    } else {
        Gdiplus::PointF points[4];
        const int order[4] = {0, 1, 3, 2};
        for (int i = 0; i < 4; ++i) {
            points[i].X = (Gdiplus::REAL)offset_x + rect->points[order[i] * 2] * scale;
            points[i].Y = (Gdiplus::REAL)offset_y + rect->points[order[i] * 2 + 1] * scale;
        }
        graphics->FillPolygon(&brush, points, 4);
    }
    release_frame_dc(device);
}

void f3d_platform_preload_bitmap(uint16_t, const char *, uint16_t)
{
}

void f3d_platform_draw_bitmap(uint16_t bitmap_id, uint8_t bitmap_format,
                              const F3DRect *rect, const char *asset_directory,
                              uint16_t asset_file_id)
{
    if (!g_window || !rect || !g_gdiplus_token || (rect->color & 0xFF) == 0) return;
    Gdiplus::Bitmap *bitmap = NULL;
    std::map<uint16_t, Gdiplus::Bitmap *>::iterator cached = g_bitmap_images.find(bitmap_id);
    if (cached == g_bitmap_images.end()) {
        char filename[512];
        std::string root = asset_directory ? asset_directory : "";
        if (asset_directory) {
            const char prefix[] = "romfs:/";
            if (root.compare(0, sizeof(prefix) - 1, prefix) == 0) {
                root = resolve_romfs_root() + "\\" +
                       root.substr(sizeof(prefix) - 1);
            }
            std::replace(root.begin(), root.end(), '/', '\\');
        } else {
            root = resolve_romfs_root();
        }
        const char *primary_ext = bitmap_format == 1 ? "png" : "jpg";
        const char *fallback_ext = bitmap_format == 1 ? "jpg" : "png";
        const char *exts[2] = {primary_ext, fallback_ext};
        for (int attempt = 0; attempt < 2 && !bitmap; ++attempt) {
            int count = snprintf(filename, sizeof(filename), "%s\\images\\%u.%s",
                                 root.c_str(), (unsigned)asset_file_id, exts[attempt]);
            if (count <= 0 || (size_t)count >= sizeof(filename)) continue;
            int wide_count = MultiByteToWideChar(CP_ACP, 0, filename, -1, NULL, 0);
            if (wide_count <= 0) continue;
            std::wstring wide_filename((size_t)wide_count, L'\0');
            MultiByteToWideChar(CP_ACP, 0, filename, -1, &wide_filename[0], wide_count);
            Gdiplus::Bitmap *candidate = new Gdiplus::Bitmap(wide_filename.c_str(), FALSE);
            if (candidate && candidate->GetLastStatus() == Gdiplus::Ok) {
                bitmap = candidate;
            } else {
                delete candidate;
            }
        }
        if (!bitmap) return;
        g_bitmap_images[bitmap_id] = bitmap;
    } else {
        bitmap = cached->second;
    }
    HDC device = frame_dc();
    if (!device) return;
    apply_stage_clip(device);
    const int client_width = g_back_width;
    const int client_height = g_back_height;
    const float scale = std::min((float)client_width / g_stage_width,
                                 (float)client_height / g_stage_height);
    const int offset_x = (client_width - (int)(g_stage_width * scale)) / 2;
    const int offset_y = (client_height - (int)(g_stage_height * scale)) / 2;
    std::unique_ptr<Gdiplus::Graphics> fallback_graphics;
    Gdiplus::Graphics *graphics = g_frame_graphics;
    if (!graphics) {
        fallback_graphics.reset(new Gdiplus::Graphics(device));
        graphics = fallback_graphics.get();
    }
    const BYTE alpha_byte = (BYTE)(rect->color & 0xFF);
    std::unique_ptr<Gdiplus::ImageAttributes> attributes;
    if (alpha_byte != 255) {
        attributes.reset(new Gdiplus::ImageAttributes());
        Gdiplus::ColorMatrix matrix = {{
            {1,0,0,0,0}, {0,1,0,0,0}, {0,0,1,0,0},
            {0,0,0,(float)alpha_byte / 255.0f,0}, {0,0,0,0,1}
        }};
        attributes->SetColorMatrix(&matrix, Gdiplus::ColorMatrixFlagsDefault,
                                   Gdiplus::ColorAdjustTypeBitmap);
    }
    Gdiplus::Status status;
    if (rect->is_polygon) {
        Gdiplus::PointF points[3];
        for (int i = 0; i < 3; ++i) {
            points[i].X = (float)(offset_x + rect->points[i * 2] * scale);
            points[i].Y = (float)(offset_y + rect->points[i * 2 + 1] * scale);
        }
        status = graphics->DrawImage(bitmap, points, 3, 0, 0,
            (Gdiplus::REAL)bitmap->GetWidth(), (Gdiplus::REAL)bitmap->GetHeight(),
            Gdiplus::UnitPixel, attributes.get());
    } else {
        const Gdiplus::Rect destination(
            offset_x + (int)(rect->x * scale), offset_y + (int)(rect->y * scale),
            (int)(rect->width * scale), (int)(rect->height * scale));
        if (attributes) {
            status = graphics->DrawImage(bitmap, destination, 0, 0,
                (int)bitmap->GetWidth(), (int)bitmap->GetHeight(),
                Gdiplus::UnitPixel, attributes.get());
        } else {
            status = graphics->DrawImage(bitmap, destination);
        }
    }
    (void)status;
    release_frame_dc(device);
}

void f3d_platform_draw_text(const F3DTextDraw *text)
{
    if (!g_window || !text || !text->text || !g_gdiplus_token || (text->color & 0xFF) == 0) return;
    HDC device = frame_dc();
    if (!device) return;
    apply_stage_clip(device);
    const int client_width = g_back_width;
    const int client_height = g_back_height;
    if (client_width <= 0 || client_height <= 0) {
        release_frame_dc(device);
        return;
    }
    const float scale = std::min((float)client_width / g_stage_width,
                                 (float)client_height / g_stage_height);
    const int offset_x = (client_width - (int)(g_stage_width * scale)) / 2;
    const int offset_y = (client_height - (int)(g_stage_height * scale)) / 2;
    const float rx = offset_x + text->x * scale;
    const float ry = offset_y + text->y * scale;
    const float rw = std::max(1.0f, text->width * scale);
    const float rh = std::max(1.0f, text->height * scale);

    std::unique_ptr<Gdiplus::Graphics> fallback_graphics;
    Gdiplus::Graphics *graphics = g_frame_graphics;
    if (!graphics) {
        fallback_graphics.reset(new Gdiplus::Graphics(device));
        graphics = fallback_graphics.get();
    }
    graphics->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    if ((text->flags & 1) || text->focused) {
        Gdiplus::Pen border_pen(text->focused
            ? Gdiplus::Color(255, 40, 150, 255)
            : Gdiplus::Color(255, 0, 0, 0), 1.0f);
        graphics->DrawRectangle(&border_pen, rx, ry, rw, rh);
    }
    if (!*text->text) {
        release_frame_dc(device);
        return;
    }
    int wide_count = MultiByteToWideChar(CP_UTF8, 0, text->text, -1, NULL, 0);
    if (wide_count <= 1) {
        release_frame_dc(device);
        return;
    }
    std::wstring wide_text((size_t)wide_count, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text->text, -1, &wide_text[0], wide_count);
    wide_text.pop_back();
    if (!(text->flags & 2)) {
        for (wchar_t &character : wide_text) {
            if (character == L'\r' || character == L'\n') character = L' ';
        }
    }

    float font_px = std::max(4.0f * scale, text->font_height * scale);
    INT font_style = Gdiplus::FontStyleRegular;
    if (text->bold) font_style |= Gdiplus::FontStyleBold;
    if (text->italic) font_style |= Gdiplus::FontStyleItalic;
    if (text->underline) font_style |= Gdiplus::FontStyleUnderline;
    std::wstring font_name = L"Arial";
    if (text->font_face && *text->font_face) {
        const int chars = MultiByteToWideChar(CP_UTF8, 0, text->font_face, -1, NULL, 0);
        if (chars > 1 && chars <= 256) {
            font_name.resize((size_t)chars);
            MultiByteToWideChar(CP_UTF8, 0, text->font_face, -1, &font_name[0], chars);
            font_name.pop_back();
        }
    }
    const char *font_face = text->font_face ? text->font_face : "Arial";
    std::wstring resolved_font_name = font_name;
    const bool private_font_loaded =
        load_private_font(font_face, font_name.c_str(), &resolved_font_name);
    auto font_supports_wide_text = [&](Gdiplus::Font *f) -> bool {
        if (!f || f->GetLastStatus() != Gdiplus::Ok || wide_text.empty()) return true;
        LOGFONTW lf = {};
        if (f->GetLogFontW(graphics, &lf) != Gdiplus::Ok) return true;
        HFONT hf = CreateFontIndirectW(&lf);
        if (!hf) return true;
        HGDIOBJ old = SelectObject(device, hf);
        std::vector<WORD> glyphs(wide_text.size(), 0);
        const DWORD res = GetGlyphIndicesW(
            device, wide_text.c_str(), (int)wide_text.size(),
            glyphs.data(), GGI_MARK_NONEXISTING_GLYPHS);
        SelectObject(device, old);
        DeleteObject(hf);
        if (res == GDI_ERROR) return true;
        for (size_t i = 0; i < wide_text.size(); ++i) {
            if (wide_text[i] > 0x20 && glyphs[i] == 0xFFFF) return false;
        }
        return true;
    };
    auto make_font = [&](float px) -> std::unique_ptr<Gdiplus::Font> {
        std::unique_ptr<Gdiplus::Font> created;
        if (private_font_loaded && g_private_fonts) {
            created.reset(new Gdiplus::Font(
                resolved_font_name.c_str(), px, font_style, Gdiplus::UnitPixel,
                g_private_fonts.get()));
            if (created->GetLastStatus() != Gdiplus::Ok &&
                font_style != Gdiplus::FontStyleRegular) {
                created.reset(new Gdiplus::Font(
                    resolved_font_name.c_str(), px, Gdiplus::FontStyleRegular,
                    Gdiplus::UnitPixel, g_private_fonts.get()));
            }
            if (created && !font_supports_wide_text(created.get())) {
                created.reset();
            }
        }
        if (!created) {
            created.reset(new Gdiplus::Font(
                font_name.c_str(), px, font_style, Gdiplus::UnitPixel));
        }
        if (created->GetLastStatus() != Gdiplus::Ok) {
            if (g_missing_font_warnings.insert(font_face).second) {
                fprintf(stderr, "Flash3DS: police '%s' indisponible; Arial utilisee en repli\n",
                        font_face);
            }
            created.reset(new Gdiplus::Font(L"Arial", px, font_style, Gdiplus::UnitPixel));
        }
        return created;
    };
    std::unique_ptr<Gdiplus::Font> font = make_font(font_px);
    Gdiplus::SolidBrush brush(Gdiplus::Color(
        (BYTE)(text->color & 0xFF),
        (BYTE)((text->color >> 24) & 0xFF),
        (BYTE)((text->color >> 16) & 0xFF),
        (BYTE)((text->color >> 8) & 0xFF)));
    Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
    if (text->align == 1) format.SetAlignment(Gdiplus::StringAlignmentFar);
    else if (text->align == 2) format.SetAlignment(Gdiplus::StringAlignmentCenter);
    else format.SetAlignment(Gdiplus::StringAlignmentNear);
    format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap |
                          Gdiplus::StringFormatFlagsNoClip |
                          Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
    if (!(text->flags & 4) && !wide_text.empty()) {
        Gdiplus::RectF measured;
        graphics->MeasureString(
            wide_text.c_str(), (INT)wide_text.size(), font.get(),
            Gdiplus::PointF(0.0f, 0.0f), &format, &measured);
        if (measured.Width > rw && measured.Width > 0.0f) {
            const float shrunk_px = std::max(4.0f * scale, font_px * (rw / measured.Width));
            if (shrunk_px < font_px) {
                font_px = shrunk_px;
                font = make_font(font_px);
            }
        }
    }
    Gdiplus::GraphicsState text_state = graphics->Save();
    graphics->SetClip(Gdiplus::RectF(rx, ry, rw, rh));
    const float line_height = std::max(
        1.0f, font->GetHeight(graphics) + text->leading * scale);
    const float line_offset = (std::max(1, text->scroll_v) - 1) * line_height;
    std::vector<std::wstring> lines;
    size_t paragraph_start = 0;
    while (paragraph_start <= wide_text.size()) {
        size_t paragraph_end = wide_text.find_first_of(L"\r\n", paragraph_start);
        if (paragraph_end == std::wstring::npos) paragraph_end = wide_text.size();
        std::wstring remainder = wide_text.substr(
            paragraph_start, paragraph_end - paragraph_start);
        if (!(text->flags & 4)) {
            lines.push_back(remainder);
        } else if (remainder.empty()) {
            lines.emplace_back();
        } else {
            while (!remainder.empty()) {
                size_t low = 1;
                size_t high = remainder.size();
                while (low < high) {
                    const size_t middle = (low + high + 1) / 2;
                    Gdiplus::RectF measured;
                    graphics->MeasureString(
                        remainder.c_str(), (INT)middle, font.get(),
                        Gdiplus::PointF(0.0f, 0.0f), &format, &measured);
                    if (measured.Width <= rw) low = middle;
                    else high = middle - 1;
                }
                size_t line_length = low;
                if (line_length < remainder.size()) {
                    const size_t space = remainder.find_last_of(L" \t", line_length - 1);
                    if (space != std::wstring::npos && space > 0) line_length = space;
                }
                if (line_length == 0) line_length = 1;
                lines.push_back(remainder.substr(0, line_length));
                remainder.erase(0, line_length);
                while (!remainder.empty() &&
                       (remainder[0] == L' ' || remainder[0] == L'\t')) {
                    remainder.erase(0, 1);
                }
            }
        }
        if (paragraph_end == wide_text.size()) break;
        paragraph_start = paragraph_end + 1;
        if (wide_text[paragraph_end] == L'\r' &&
            paragraph_start < wide_text.size() && wide_text[paragraph_start] == L'\n') {
            ++paragraph_start;
        }
    }
    for (size_t line_index = 0; line_index < lines.size(); ++line_index) {
        const float line_y = ry - line_offset + (float)line_index * line_height;
        if (line_y >= ry + rh) break;
        if (!lines[line_index].empty()) {
            const Gdiplus::RectF layout(rx, line_y, rw, line_height);
            graphics->DrawString(
                lines[line_index].c_str(), (INT)lines[line_index].size(),
                font.get(), layout, &format, &brush);
        }
    }
    graphics->Restore(text_state);
    release_frame_dc(device);
}

void f3d_platform_end_frame(void)
{
    if (!g_window) {
        return;
    }
    if (g_frame_graphics) {
        delete g_frame_graphics;
        g_frame_graphics = NULL;
    }
    if (g_config.cursor_mode != F3D_CURSOR_TOUCH && g_mouse_visible) {
        RECT client;
        GetClientRect(g_window, &client);
        const int client_width = client.right - client.left;
        const int client_height = client.bottom - client.top;
        HDC device = frame_dc();
        if (client_width > 0 && client_height > 0 && device) {
            const float scale = std::min(
                (float)client_width / g_stage_width,
                (float)client_height / g_stage_height);
            const int view_width = (int)(g_stage_width * scale);
            const int view_height = (int)(g_stage_height * scale);
            const int x = (client_width - view_width) / 2 + (int)(g_cursor_x * scale);
            const int y = (client_height - view_height) / 2 + (int)(g_cursor_y * scale);
            HPEN outline = CreatePen(PS_SOLID, 3, RGB(0, 0, 0));
            if (outline) {
                HGDIOBJ previous = SelectObject(device, outline);
                MoveToEx(device, x - 7, y, NULL);
                LineTo(device, x + 8, y);
                MoveToEx(device, x, y - 7, NULL);
                LineTo(device, x, y + 8);
                SelectObject(device, previous);
                DeleteObject(outline);
            }
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
            if (pen) {
                HGDIOBJ previous = SelectObject(device, pen);
                MoveToEx(device, x - 6, y, NULL);
                LineTo(device, x + 7, y);
                MoveToEx(device, x, y - 6, NULL);
                LineTo(device, x, y + 7);
                SelectObject(device, previous);
                DeleteObject(pen);
            }
        }
        release_frame_dc(device);
    }
    present_back_buffer();
}

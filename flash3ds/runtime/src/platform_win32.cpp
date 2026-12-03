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
#include <vector>
#include <limits.h>

namespace {
const char *kWindowClass = "Flash3DSHostWindow";
const char *kTextInputClass = "Flash3DSHostTextInput";
const int kAudioChannelCount = 24;
const size_t kMaxSoundDataBytes = 8 * 1024 * 1024;
const int kTextInputEdit = 1001;
const int kTextInputAccept = 1002;
const int kTextInputCancel = 1003;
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
bool g_host_physical_down[256] = {};
uint8_t g_host_physical_codes[256] = {};
ULONG_PTR g_gdiplus_token = 0;
std::map<uint16_t, Gdiplus::Bitmap *> g_bitmap_images;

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
int g_back_width = 0;
int g_back_height = 0;

void destroy_back_buffer()
{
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
    if (!g_clip_enabled) {
        return;
    }
    RECT client;
    GetClientRect(g_window, &client);
    int client_width = client.right - client.left;
    int client_height = client.bottom - client.top;
    float scale = std::min((float)client_width / g_stage_width,
                           (float)client_height / g_stage_height);
    int view_width = (int)(g_stage_width * scale);
    int view_height = (int)(g_stage_height * scale);
    int offset_x = (client_width - view_width) / 2;
    int offset_y = (client_height - view_height) / 2;
    IntersectClipRect(device,
        offset_x + (int)floor(g_clip_x * scale),
        offset_y + (int)floor(g_clip_y * scale),
        offset_x + (int)ceil((g_clip_x + g_clip_w) * scale),
        offset_y + (int)ceil((g_clip_y + g_clip_h) * scale));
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
        SetCursor(LoadCursor(NULL, g_hand_cursor ? IDC_HAND : IDC_ARROW));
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
            g_current_input->pointer_down = false;
            break;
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

FILE *f3d_platform_open(const char *path, const char *mode)
{
    if (!path || !mode) {
        return NULL;
    }
    std::string resolved(path);
    const char prefix[] = "romfs:/";
    if (resolved.compare(0, sizeof(prefix) - 1, prefix) == 0) {
        std::string root = env_or("F3D_ROMFS_ROOT", ".");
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
    std::string root = env_or("F3D_SAVE_ROOT", "saves");
    CreateDirectoryA(root.c_str(), NULL);
    std::string game_dir = root + "\\" + config->game_id;
    CreateDirectoryA(game_dir.c_str(), NULL);
    int written = snprintf(out, capacity, "%s\\%s.sav", game_dir.c_str(), key);
    return written > 0 && (size_t)written < capacity ? 0 : -1;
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
}

void f3d_platform_set_stage_size(int width, int height)
{
    g_stage_width = width;
    g_stage_height = height;
    g_cursor_x = width / 2;
    g_cursor_y = height / 2;
}

uint32_t f3d_platform_milliseconds(void)
{
    return GetTickCount();
}

void f3d_platform_sleep(uint32_t milliseconds)
{
    Sleep(milliseconds);
}

void f3d_platform_poll(F3DPlatformInput *input)
{
    reclaim_audio_voices();
    g_current_input = input;
    input->pointer_pressed = false;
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
    SetCursor(LoadCursor(NULL, enabled ? IDC_HAND : IDC_ARROW));
}

void f3d_platform_begin_frame(uint32_t background_color)
{
    g_clip_enabled = false;
    if (!g_window) {
        return;
    }
    ShowWindow(g_window, SW_SHOW);
    UpdateWindow(g_window);
    HDC device = frame_dc();
    if (device) {
        SelectClipRgn(device, NULL);
        RECT client;
        GetClientRect(g_window, &client);
        HBRUSH background = CreateSolidBrush(RGB(
            (background_color >> 24) & 0xFF,
            (background_color >> 16) & 0xFF,
            (background_color >> 8) & 0xFF));
        if (background) {
            FillRect(device, &client, background);
            DeleteObject(background);
        }
        release_frame_dc(device);
    }
}

void f3d_platform_set_clip_rect(bool enabled, int32_t x, int32_t y,
                                int32_t width, int32_t height)
{
    g_clip_enabled = enabled;
    g_clip_x = x; g_clip_y = y; g_clip_w = width; g_clip_h = height;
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
            root = env_or("F3D_ROMFS_ROOT", ".") + "\\" +
                   root.substr(sizeof(prefix) - 1);
        }
        std::replace(root.begin(), root.end(), '/', '\\');
    } else {
        root = env_or("F3D_ROMFS_ROOT", ".");
    }
    int written = snprintf(filename, sizeof(filename), "%s\\sounds\\%u.wav",
                           root.c_str(), (unsigned)asset_file_id);
    if (written <= 0 || (size_t)written >= sizeof(filename)) {
        return -1;
    }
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
    const uint8_t *pcm = NULL;
    size_t pcm_length = 0;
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
            pcm = wav.data() + data_offset;
            pcm_length = chunk_length;
        }
        offset = data_offset + chunk_length + (chunk_length & 1);
    }
    if (format != WAVE_FORMAT_PCM || (channels != 1 && channels != 2) ||
        bits_per_sample != 16 || sample_rate == 0 || block_align != channels * 2 ||
        byte_rate != sample_rate * block_align || !pcm || pcm_length == 0 ||
        pcm_length > kMaxSoundDataBytes || pcm_length % block_align != 0) return -1;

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
    voice.format = {};
    voice.format.wFormatTag = WAVE_FORMAT_PCM;
    voice.format.nChannels = channels;
    voice.format.nSamplesPerSec = sample_rate;
    voice.format.wBitsPerSample = bits_per_sample;
    voice.format.nBlockAlign = block_align;
    voice.format.nAvgBytesPerSec = byte_rate;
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
    if (!rect->is_polygon) {
        BITMAPINFO pixel_info = {};
        pixel_info.bmiHeader.biSize = sizeof(pixel_info.bmiHeader);
        pixel_info.bmiHeader.biWidth = 1;
        pixel_info.bmiHeader.biHeight = -1;
        pixel_info.bmiHeader.biPlanes = 1;
        pixel_info.bmiHeader.biBitCount = 32;
        pixel_info.bmiHeader.biCompression = BI_RGB;
        void *pixel_data = NULL;
        HBITMAP pixel_bitmap = CreateDIBSection(
            device, &pixel_info, DIB_RGB_COLORS, &pixel_data, NULL, 0);
        HDC pixel_layer = pixel_bitmap ? CreateCompatibleDC(device) : NULL;
        if (pixel_bitmap && pixel_layer && pixel_data) {
            uint32_t *pixel = (uint32_t *)pixel_data;
            const uint32_t alpha = rect->color & 0xFF;
            const uint32_t red = (GetRValue(color) * alpha + 127) / 255;
            const uint32_t green = (GetGValue(color) * alpha + 127) / 255;
            const uint32_t blue = (GetBValue(color) * alpha + 127) / 255;
            *pixel = (alpha << 24) | (red << 16) | (green << 8) | blue;
            HGDIOBJ old_bitmap = SelectObject(pixel_layer, pixel_bitmap);
            BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            AlphaBlend(device, bounds.left, bounds.top, width, height,
                       pixel_layer, 0, 0, 1, 1, blend);
            SelectObject(pixel_layer, old_bitmap);
        }
        if (pixel_layer) DeleteDC(pixel_layer);
        if (pixel_bitmap) DeleteObject(pixel_bitmap);
        release_frame_dc(device);
        return;
    }
    BITMAPINFO bitmap_info = {};
    bitmap_info.bmiHeader.biSize = sizeof(bitmap_info.bmiHeader);
    bitmap_info.bmiHeader.biWidth = width;
    bitmap_info.bmiHeader.biHeight = -height;
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    bitmap_info.bmiHeader.biCompression = BI_RGB;
    void *pixels = NULL;
    HBITMAP bitmap = CreateDIBSection(device, &bitmap_info, DIB_RGB_COLORS, &pixels, NULL, 0);
    HDC layer = bitmap ? CreateCompatibleDC(device) : NULL;
    if (bitmap && layer && pixels) {
        const uint32_t target = ((uint32_t)GetRValue(color) << 16) |
            ((uint32_t)GetGValue(color) << 8) | GetBValue(color);
        const uint32_t clear_color = target == 0x00010101 ? 0x00020202 : 0x00010101;
        uint32_t *pixel_words = (uint32_t *)pixels;
        for (int i = 0; i < width * height; ++i) pixel_words[i] = clear_color;
        HGDIOBJ previous_bitmap = SelectObject(layer, bitmap);
        HBRUSH brush = CreateSolidBrush(color);
        if (brush) {
            if (rect->is_polygon) {
                POINT points[4];
                const int order[4] = {0, 1, 3, 2};
                for (int i = 0; i < 4; ++i) {
                    points[i].x = offset_x + (int)(rect->points[order[i] * 2] * scale) - bounds.left;
                    points[i].y = offset_y + (int)(rect->points[order[i] * 2 + 1] * scale) - bounds.top;
                }
                Polygon(layer, points, 4);
            } else {
                RECT local_bounds = {0, 0, width, height};
                FillRect(layer, &local_bounds, brush);
            }
            DeleteObject(brush);
            const uint32_t alpha = rect->color & 0xFF;
            const uint32_t red = (((target >> 16) & 0xFF) * alpha + 127) / 255;
            const uint32_t green = (((target >> 8) & 0xFF) * alpha + 127) / 255;
            const uint32_t blue = ((target & 0xFF) * alpha + 127) / 255;
            const uint32_t opaque_target = (alpha << 24) |
                (red << 16) | (green << 8) | blue;
            for (int i = 0; i < width * height; ++i) {
                if ((pixel_words[i] & 0x00FFFFFF) == target) pixel_words[i] = opaque_target;
            }
            BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            AlphaBlend(device, bounds.left, bounds.top, width, height,
                       layer, 0, 0, width, height, blend);
        }
        SelectObject(layer, previous_bitmap);
        DeleteDC(layer);
    }
    if (bitmap) DeleteObject(bitmap);
    release_frame_dc(device);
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
                root = env_or("F3D_ROMFS_ROOT", ".") + "\\" +
                       root.substr(sizeof(prefix) - 1);
            }
            std::replace(root.begin(), root.end(), '/', '\\');
        } else {
            root = env_or("F3D_ROMFS_ROOT", ".");
        }
        const char *extension = bitmap_format == 1 ? "png" : "jpg";
        int count = snprintf(filename, sizeof(filename), "%s\\images\\%u.%s",
                             root.c_str(), (unsigned)asset_file_id, extension);
        if (count <= 0 || (size_t)count >= sizeof(filename)) return;
        int wide_count = MultiByteToWideChar(CP_ACP, 0, filename, -1, NULL, 0);
        if (wide_count <= 0) return;
        std::wstring wide_filename((size_t)wide_count, L'\0');
        MultiByteToWideChar(CP_ACP, 0, filename, -1, &wide_filename[0], wide_count);
        bitmap = new Gdiplus::Bitmap(wide_filename.c_str(), FALSE);
        if (!bitmap || bitmap->GetLastStatus() != Gdiplus::Ok) {
            delete bitmap;
            return;
        }
        g_bitmap_images[bitmap_id] = bitmap;
    } else {
        bitmap = cached->second;
    }
    HDC device = frame_dc();
    if (!device) return;
    apply_stage_clip(device);
    RECT client;
    GetClientRect(g_window, &client);
    const int client_width = client.right - client.left;
    const int client_height = client.bottom - client.top;
    const float scale = std::min((float)client_width / g_stage_width,
                                 (float)client_height / g_stage_height);
    const int offset_x = (client_width - (int)(g_stage_width * scale)) / 2;
    const int offset_y = (client_height - (int)(g_stage_height * scale)) / 2;
    Gdiplus::Graphics graphics(device);
    graphics.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    Gdiplus::ImageAttributes attributes;
    Gdiplus::ColorMatrix matrix = {{
        {1,0,0,0,0}, {0,1,0,0,0}, {0,0,1,0,0},
        {0,0,0,(float)(rect->color & 0xFF) / 255.0f,0}, {0,0,0,0,1}
    }};
    attributes.SetColorMatrix(&matrix, Gdiplus::ColorMatrixFlagsDefault,
                              Gdiplus::ColorAdjustTypeBitmap);
    Gdiplus::Status status;
    if (rect->is_polygon) {
        Gdiplus::PointF points[3];
        for (int i = 0; i < 3; ++i) {
            points[i].X = (float)(offset_x + rect->points[i * 2] * scale);
            points[i].Y = (float)(offset_y + rect->points[i * 2 + 1] * scale);
        }
        status = graphics.DrawImage(bitmap, points, 3, 0, 0,
            (Gdiplus::REAL)bitmap->GetWidth(), (Gdiplus::REAL)bitmap->GetHeight(),
            Gdiplus::UnitPixel, &attributes);
    } else {
        const Gdiplus::Rect destination(
            offset_x + (int)(rect->x * scale), offset_y + (int)(rect->y * scale),
            (int)(rect->width * scale), (int)(rect->height * scale));
        status = graphics.DrawImage(bitmap, destination, 0, 0,
            (int)bitmap->GetWidth(), (int)bitmap->GetHeight(),
            Gdiplus::UnitPixel, &attributes);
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
    RECT client;
    GetClientRect(g_window, &client);
    const int client_width = client.right - client.left;
    const int client_height = client.bottom - client.top;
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

    Gdiplus::Graphics graphics(device);
    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    if ((text->flags & 1) || text->focused) {
        Gdiplus::Pen border_pen(text->focused
            ? Gdiplus::Color(255, 40, 150, 255)
            : Gdiplus::Color(255, 0, 0, 0), 1.0f);
        graphics.DrawRectangle(&border_pen, rx, ry, rw, rh);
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

    const float font_px = std::max(6.0f, text->font_height * scale);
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
    std::unique_ptr<Gdiplus::Font> font(new Gdiplus::Font(
        font_name.c_str(), font_px, font_style, Gdiplus::UnitPixel));
    if (font->GetLastStatus() != Gdiplus::Ok) {
        font.reset(new Gdiplus::Font(L"Arial", font_px, font_style, Gdiplus::UnitPixel));
    }
    Gdiplus::SolidBrush brush(Gdiplus::Color(
        (BYTE)(text->color & 0xFF),
        (BYTE)((text->color >> 24) & 0xFF),
        (BYTE)((text->color >> 16) & 0xFF),
        (BYTE)((text->color >> 8) & 0xFF)));
    Gdiplus::StringFormat format;
    if (text->align == 1) format.SetAlignment(Gdiplus::StringAlignmentFar);
    else if (text->align == 2) format.SetAlignment(Gdiplus::StringAlignmentCenter);
    else format.SetAlignment(Gdiplus::StringAlignmentNear);
    if (!(text->flags & 4)) {
        format.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    }
    Gdiplus::GraphicsState text_state = graphics.Save();
    graphics.SetClip(Gdiplus::RectF(rx, ry, rw, rh));
    const float line_height = std::max(1.0f, font->GetHeight(&graphics));
    const float line_offset = (std::max(1, text->scroll_v) - 1) * line_height;
    Gdiplus::RectF layout(rx, ry - line_offset, rw, rh + line_offset);
    graphics.DrawString(wide_text.c_str(), (INT)wide_text.size(), font.get(), layout, &format, &brush);
    graphics.Restore(text_state);
    release_frame_dc(device);
}

void f3d_platform_end_frame(void)
{
    if (!g_window) {
        return;
    }
    if (g_config.cursor_mode != F3D_CURSOR_TOUCH) {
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

#include "runtime_internal.hpp"

#include <windows.h>

#include <stdio.h>
#include <string.h>
#include <thread>

namespace {
const char *kTextInputClass = "Flash3DSHostTextInput";
const int kTextInputEdit = 1001;
const int kTextInputAccept = 1002;
const int kTextInputCancel = 1003;

int fail(const char *message)
{
    fprintf(stderr, "Win32 input test: %s\n", message);
    return 1;
}

bool poll_message(HWND window, UINT message, WPARAM key, F3DPlatformInput *input)
{
    if (!PostMessageA(window, message, key, 0)) return false;
    f3d_platform_poll(input);
    return true;
}

int test_cursor_mode(F3DCursorMode mode)
{
    F3DConfig config = {};
    config.screen_width = 100;
    config.screen_height = 80;
    config.frame_rate = 30.0f;
    config.cursor_mode = mode;
    config.key_codes[F3D_KEYMAP_A] = 32;
    config.key_codes[F3D_KEYMAP_DPAD_RIGHT] = 39;
    if (f3d_platform_init(&config) != 0) return fail("platform initialization failed");

    HWND window = FindWindowA("Flash3DSHostWindow", "Flash3DS - runtime de test");
    if (!window) {
        f3d_platform_shutdown();
        return fail("host window not found");
    }

    F3DPlatformInput input = {};
    input.pointer_x = 50;
    input.pointer_y = 40;
    f3d_platform_set_stage_size(100, 80);

    if (!poll_message(window, WM_KEYDOWN, VK_RIGHT, &input) ||
        input.key_down[39] != 1 || input.key_pressed[39] != 1 ||
        input.pointer_x != (mode == F3D_CURSOR_TOUCH ? 50 : 54)) {
        f3d_platform_shutdown();
        return fail("arrow key mapping or cursor movement failed");
    }
    if (!poll_message(window, WM_KEYUP, VK_RIGHT, &input) ||
        input.key_released[39] != 1) {
        f3d_platform_shutdown();
        return fail("arrow key release was not reported");
    }

    if (!poll_message(window, WM_KEYDOWN, 'Z', &input) ||
        input.buttons[F3D_BUTTON_A] != 1 || input.key_down[32] != 1 ||
        input.pointer_down != (mode != F3D_CURSOR_TOUCH) ||
        input.pointer_pressed != (mode != F3D_CURSOR_TOUCH)) {
        f3d_platform_shutdown();
        return fail("action button mapping failed");
    }
    if (!poll_message(window, WM_KEYDOWN, 'Z', &input) || input.pointer_pressed) {
        f3d_platform_shutdown();
        return fail("repeated keydown generated another pointer press");
    }
    if (!poll_message(window, WM_KEYUP, 'Z', &input) ||
        input.buttons[F3D_BUTTON_A] || !input.key_released[32] ||
        input.pointer_down) {
        fprintf(stderr, "mode=%d button=%d key-released=%u pointer-down=%d\n",
                (int)mode, (int)input.buttons[F3D_BUTTON_A],
                (unsigned)input.key_released[32], (int)input.pointer_down);
        f3d_platform_shutdown();
        return fail("action button release failed");
    }

    if (!PostMessageA(window, WM_MOUSEMOVE, 0, MAKELPARAM(20, 20)) ||
        !PostMessageA(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20))) {
        f3d_platform_shutdown();
        return fail("could not queue mouse input");
    }
    f3d_platform_poll(&input);
    if (!input.pointer_pressed || !input.pointer_down ||
        input.pointer_x < 0 || input.pointer_x >= config.screen_width ||
        input.pointer_y < 0 || input.pointer_y >= config.screen_height) {
        f3d_platform_shutdown();
        return fail("mouse pointer input failed");
    }

    f3d_platform_shutdown();
    return 0;
}

std::thread start_text_input_action(
    HWND owner, bool accept, const char *replacement, bool *action_sent)
{
    return std::thread([=]() {
        HWND dialog = NULL;
        HWND edit = NULL;
        HWND button = NULL;
        const int command = accept ? kTextInputAccept : kTextInputCancel;
        for (int attempt = 0; attempt < 500 && (!dialog || !button || (accept && !edit));
             ++attempt) {
            dialog = FindWindowA(kTextInputClass, "Flash3DS - saisie de texte");
            if (dialog) {
                edit = GetDlgItem(dialog, kTextInputEdit);
                button = GetDlgItem(dialog, command);
            }
            if (!dialog || !button || (accept && !edit)) Sleep(10);
        }
        if (!dialog || !button || (accept && !edit)) {
            PostThreadMessageA(GetWindowThreadProcessId(owner, NULL), WM_QUIT, 0, 0);
            return;
        }
        if (accept) {
            if (!edit || !SendMessageA(edit, WM_SETTEXT, 0, (LPARAM)replacement)) {
                PostMessageA(dialog, WM_CLOSE, 0, 0);
                return;
            }
        }
        *action_sent = PostMessageA(
            dialog, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), (LPARAM)button) != 0;
    });
}

int test_text_input()
{
    F3DConfig config = {};
    config.screen_width = 100;
    config.screen_height = 80;
    config.frame_rate = 30.0f;
    if (f3d_platform_init(&config) != 0) return fail("text input initialization failed");
    HWND owner = FindWindowA("Flash3DSHostWindow", "Flash3DS - runtime de test");
    if (!owner) {
        f3d_platform_shutdown();
        return fail("text input owner window not found");
    }

    bool accept_action_sent = false;
    std::thread accept_action = start_text_input_action(
        owner, true, "Nouveau joueur", &accept_action_sent);
    char accepted_value[32] = "unchanged";
    const int accepted = f3d_platform_text_input(
        "Previous", accepted_value, sizeof(accepted_value), false, false);
    accept_action.join();
    if (!accept_action_sent || accepted != 1 ||
        strcmp(accepted_value, "Nouveau joueur") != 0) {
        f3d_platform_shutdown();
        return fail("accepted text was not returned");
    }

    bool cancel_action_sent = false;
    std::thread cancel_action = start_text_input_action(
        owner, false, "", &cancel_action_sent);
    char cancelled_value[32] = "keep";
    const int cancelled = f3d_platform_text_input(
        "Previous", cancelled_value, sizeof(cancelled_value), false, false);
    cancel_action.join();
    if (!cancel_action_sent || cancelled != 0 || strcmp(cancelled_value, "keep") != 0) {
        f3d_platform_shutdown();
        return fail("cancelled text changed the caller's buffer");
    }
    f3d_platform_shutdown();
    return 0;
}
}

int main()
{
    for (int mode = F3D_CURSOR_TOUCH; mode <= F3D_CURSOR_DPAD; ++mode) {
        if (test_cursor_mode((F3DCursorMode)mode) != 0) return mode + 1;
    }
    if (test_text_input() != 0) return 4;
    puts("Win32 cursor modes, keyboard transitions, and text input passed.");
    return 0;
}

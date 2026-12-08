#ifndef FLASH3DS_H
#define FLASH3DS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum F3DCursorMode {
    F3D_CURSOR_TOUCH = 0,
    F3D_CURSOR_STICK = 1,
    F3D_CURSOR_DPAD = 2
} F3DCursorMode;

typedef enum F3DButton {
    F3D_BUTTON_A = 0,
    F3D_BUTTON_B,
    F3D_BUTTON_X,
    F3D_BUTTON_Y,
    F3D_BUTTON_START,
    F3D_BUTTON_SELECT,
    F3D_BUTTON_L,
    F3D_BUTTON_R,
    F3D_BUTTON_ZL,
    F3D_BUTTON_ZR,
    F3D_BUTTON_CSTICK_UP,
    F3D_BUTTON_CSTICK_DOWN,
    F3D_BUTTON_CSTICK_LEFT,
    F3D_BUTTON_CSTICK_RIGHT,
    F3D_BUTTON_COUNT
} F3DButton;

typedef enum F3DKeyMap {
    F3D_KEYMAP_A = 0,
    F3D_KEYMAP_B,
    F3D_KEYMAP_X,
    F3D_KEYMAP_Y,
    F3D_KEYMAP_L,
    F3D_KEYMAP_R,
    F3D_KEYMAP_START,
    F3D_KEYMAP_SELECT,
    F3D_KEYMAP_DPAD_UP,
    F3D_KEYMAP_DPAD_DOWN,
    F3D_KEYMAP_DPAD_LEFT,
    F3D_KEYMAP_DPAD_RIGHT,
    F3D_KEYMAP_CIRCLE_UP,
    F3D_KEYMAP_CIRCLE_DOWN,
    F3D_KEYMAP_CIRCLE_LEFT,
    F3D_KEYMAP_CIRCLE_RIGHT,
    F3D_KEYMAP_ZL,
    F3D_KEYMAP_ZR,
    F3D_KEYMAP_CSTICK_UP,
    F3D_KEYMAP_CSTICK_DOWN,
    F3D_KEYMAP_CSTICK_LEFT,
    F3D_KEYMAP_CSTICK_RIGHT,
    F3D_KEYMAP_COUNT
} F3DKeyMap;

typedef struct F3DConfig {
    int screen_width;
    int screen_height;
    float frame_rate;
    int use_bottom_screen;
    F3DCursorMode cursor_mode;
    uint8_t key_codes[F3D_KEYMAP_COUNT];
    char game_id[64];
} F3DConfig;

typedef struct F3DGameHooks {
    void (*on_init)(void);
    void (*on_frame)(void);
    void (*on_click)(int x, int y);
} F3DGameHooks;

int f3d_load_ini(const char *path, F3DConfig *config);
int f3d_init(const F3DConfig *config);
int f3d_load_movie(const char *path);
void f3d_set_hooks(const F3DGameHooks *hooks);
int f3d_run(void);
void f3d_play(void);
void f3d_stop(void);
int f3d_goto_and_play(uint32_t frame_number);
int f3d_goto_and_hold(uint32_t frame_number);
int f3d_button_pressed(F3DButton button);
int f3d_pointer_x(void);
int f3d_pointer_y(void);
int f3d_pointer_down(void);
int f3d_save_read(const char *key, void *buffer, size_t capacity, size_t *bytes_read);
int f3d_save_write(const char *key, const void *data, size_t size);
const char *f3d_last_error(void);
/* Rapport de compatibilité : une ligne "compteur<TAB>API" par fonctionnalité AVM1 appelée
 * par le jeu mais non prise en charge. Chaîne vide si rien n'a été consigné. Valide
 * jusqu'au prochain appel de f3d_load_movie/f3d_run. */
const char *f3d_compat_report(void);

#ifdef __cplusplus
}
#endif

#endif

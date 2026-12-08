#include "flash3ds.h"

#include <stdio.h>

extern const F3DGameHooks game_hooks;

int main(void)
{
    F3DConfig config = {};

    if (f3d_load_ini("romfs:/game.ini", &config) != 0) {
        fprintf(stderr, "Flash3DS: %s\n", f3d_last_error());
        return 1;
    }
    if (f3d_init(&config) != 0) {
        fprintf(stderr, "Flash3DS: %s\n", f3d_last_error());
        return 1;
    }
    if (f3d_load_movie("romfs:/timeline.bin") != 0) {
        fprintf(stderr, "Flash3DS: %s\n", f3d_last_error());
        return 1;
    }

    f3d_set_hooks(&game_hooks);
    return f3d_run();
}

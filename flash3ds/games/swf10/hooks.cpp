#include "flash3ds.h"

namespace {
void on_init()
{
}

void on_frame()
{
}

void on_click(int x, int y)
{
    (void)x;
    (void)y;
}
}

extern const F3DGameHooks game_hooks = {
    on_init,
    on_frame,
    on_click,
};

#include "flash3ds.h"

namespace {
void on_init()
{
    // The SWF's actual menu label, "menuframe", is frame 8. Frame 7 is
    // still the loading/transition artwork and looks like a broken black menu.
    f3d_goto_and_hold(8);
}

void on_click(int x, int y)
{
    (void)x;
    (void)y;
}
}

extern const F3DGameHooks game_hooks = {
    on_init,
    nullptr,
    on_click,
};

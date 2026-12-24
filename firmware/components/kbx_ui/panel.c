/*
 * kombify box - the panel of this image, from the board's Kconfig profile.
 * The size comes from the display driver (ui_scene_build). A new board adds
 * its driver and selects the capabilities below; the layout follows from them
 * (display_profile.c).
 */
#include "display_profile.h"
#include "sdkconfig.h"

kbx_panel_t kbx_panel(void)
{
    return (kbx_panel_t){
#if CONFIG_KBX_DISPLAY_SHAPE_ROUND
        .round = true,
#endif
#if CONFIG_KBX_DISPLAY_MONO
        .mono = true,
#endif
#if CONFIG_KBX_INPUT_TOUCH
        .touch = true,
#endif
#if CONFIG_KBX_HOME_SCREEN
        .home = true,
#endif
    };
}

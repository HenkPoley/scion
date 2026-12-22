/* headless.cpp: the host without a window system or an HTTP stack, for Android's first step (scion run from a shell:
 * command-line programs). Windows, menus, images and URL loading answer that they are not there. */
#include "scion.h"
#include "uibridge.h"
#include "pixelcopy.h"
#include "metal/mtlbridge.h"

HCABI A hc_ui(A op, A a, A b, A c, A d, A e) {
    if (op == MW_PIXEL_FILL && a) { mw_fill_pixels((const mw_pixel_fill *)a); return 1; }
    if (op == MW_PIXEL_COPY && a) { mw_copy_opaque_pixels((const mw_pixel_copy *)a); return 1; }
    return -1;
}
A http_op(A op, A a, A b, A c) { return -D_ENOSYS; }
bool ui_native_window(uint64_t sdl_window, uint32_t w, uint32_t h, const char *title, MwNativeWindow *out) { return false; }

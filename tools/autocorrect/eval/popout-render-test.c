// popout-render-test: draws sample popouts (popout.c's drawing code, no
// Wayland) into one PNG at 1.5x, to check layout and theme by eye.
//   popout-render-test OUT.png [--hover N]
#include "../popout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s OUT.png [--hover N]\n", argv[0]);
        return 2;
    }
    int hover = argc >= 4 && strcmp(argv[2], "--hover") == 0 ? atoi(argv[3]) : -1;
    PopoutTheme theme;
    popoutLoadTheme(&theme);

    PopoutContent samples[] = {
        { .guessing = false, .shown = "the", .offerCount = 3,
          .offers = { "then", "ten", "teh" }, .lastIsUndo = true },
        { .guessing = true, .shown = "trabeculotmy", .offerCount = 2,
          .offers = { "trabeculotomy", "trabeculotome" } },
        { .guessing = false, .shown = "don't", .offerCount = 1, .offers = { "dont" }, .lastIsUndo = true },
    };
    const int n = sizeof(samples) / sizeof(samples[0]);
    const double scale = 1.5, margin = 12;

    PopoutChip chips[n][POPOUT_MAX_CHIPS];
    int counts[n];
    double widths[n], heights[n], total = margin, maxW = 0;
    for (int i = 0; i < n; ++i) {
        counts[i] = popoutLayout(&samples[i], &theme, chips[i], &widths[i], &heights[i]);
        total += heights[i] + margin;
        if (widths[i] > maxW) maxW = widths[i];
    }
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
        (int)((maxW + 2 * margin) * scale), (int)(total * scale));
    cairo_t *cr = cairo_create(surface);
    cairo_scale(cr, scale, scale);
    // A window-ish backdrop, to see the edges against something.
    cairo_set_source_rgb(cr, 0.95, 0.95, 0.96);
    cairo_paint(cr);
    double y = margin;
    for (int i = 0; i < n; ++i) {
        cairo_save(cr);
        cairo_translate(cr, margin, y);
        // popoutDraw() clears to transparent as a real surface wants; put
        // the backdrop back underneath to judge it against a window.
        cairo_push_group(cr);
        popoutDraw(cr, &samples[i], &theme, chips[i], counts[i], widths[i], heights[i], i == 0 ? hover : -1);
        cairo_pop_group_to_source(cr);
        cairo_paint(cr);
        cairo_restore(cr);
        y += heights[i] + margin;
    }
    cairo_destroy(cr);
    cairo_surface_write_to_png(surface, argv[1]);
    cairo_surface_destroy(surface);
    return 0;
}

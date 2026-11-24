#pragma once

#include <gio/gio.h>
#include <glib.h>
#include <stdint.h>

typedef void (*VertereScreenshotCallback)(
    GBytes *png,
    bool cancelled,
    const GError *error,
    gpointer user_data
);

typedef void (*VertereTextCaptureCallback)(
    const char *text,
    const GError *error,
    gpointer user_data
);

/**
 * Extracts width and height from a PNG IHDR chunk.
 * Returns false if @data is not a valid PNG with an IHDR header.
 */
[[nodiscard]] [[gnu::nonnull(3, 4)]]
bool vertere_png_dimensions(
    const uint8_t *data,
    size_t len,
    uint32_t *out_width,
    uint32_t *out_height
);

/**
 * Lets the user drag a region via `slurp`, captures it via `grim`, and shrinks
 * oversized images (> 2048px on either side) asynchronously.
 *
 * If the user cancels selection, calls @on_done with cancelled = true and
 * error = nullptr.
 */
[[gnu::nonnull(2)]]
void vertere_capture_screenshot_async(
    GCancellable *cancellable,
    VertereScreenshotCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
);

/**
 * Reads plain text from the Wayland clipboard via `wl-paste` asynchronously.
 */
[[gnu::nonnull(2)]]
void vertere_capture_clipboard_async(
    GCancellable *cancellable,
    VertereTextCaptureCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
);

/**
 * Reads plain text from the Wayland primary selection via `wl-paste --primary`
 * asynchronously.
 */
[[gnu::nonnull(2)]]
void vertere_capture_selection_async(
    GCancellable *cancellable,
    VertereTextCaptureCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
);

#include "capture.h"
#include "vertere.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gio/gio.h>
#include <math.h>
#include <string.h>

static constexpr uint32_t MAX_IMAGE_DIMENSION = 2048;

#define VERTERE_CAPTURE_ERROR (vertere_capture_error_quark())
static GQuark vertere_capture_error_quark(void) {
    return g_quark_from_static_string("vertere-capture-error");
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

bool vertere_png_dimensions(
    const uint8_t *data,
    size_t len,
    uint32_t *out_width,
    uint32_t *out_height
) {
    static constexpr uint8_t PNG_SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (data == nullptr || len < 24) {
        return false;
    }
    if (memcmp(data, PNG_SIG, sizeof(PNG_SIG)) != 0 ||
        memcmp(data + 12, "IHDR", 4) != 0) {
        return false;
    }
    *out_width = read_be32(data + 16);
    *out_height = read_be32(data + 20);
    return true;
}

typedef void (*RunProgramCallback)(
    GBytes *stdout_bytes,
    int exit_code,
    const GError *error,
    gpointer user_data
);

typedef struct {
    GSubprocess *proc;
    char *prog_name;
    bool allow_nonzero;
    RunProgramCallback on_done;
    gpointer user_data;
    GDestroyNotify destroy_data;
} ProgramCtx;

static void program_ctx_free(ProgramCtx *ctx) {
    if (ctx->destroy_data != nullptr && ctx->user_data != nullptr) {
        ctx->destroy_data(ctx->user_data);
    }
    g_clear_object(&ctx->proc);
    g_free(ctx->prog_name);
    g_free(ctx);
}

static void on_communicate_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    ProgramCtx *ctx = user_data;
    GSubprocess *proc = G_SUBPROCESS(source);

    g_autoptr(GError) error = nullptr;
    g_autoptr(GBytes) stdout_bytes = nullptr;
    g_autoptr(GBytes) stderr_bytes = nullptr;
    if (!g_subprocess_communicate_finish(proc, res, &stdout_bytes, &stderr_bytes, &error)) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_subprocess_force_exit(proc);
        }
        ctx->on_done(nullptr, -1, error, ctx->user_data);
        program_ctx_free(ctx);
        return;
    }

    bool exited = g_subprocess_get_if_exited(proc);
    int status = exited ? g_subprocess_get_exit_status(proc) : -1;

    if (exited && status == 0) {
        ctx->on_done(stdout_bytes, status, nullptr, ctx->user_data);
        program_ctx_free(ctx);
        return;
    }

    if (ctx->allow_nonzero) {
        /* Caller inspects non-zero exit code (e.g. slurp cancellation). */
        ctx->on_done(nullptr, status, nullptr, ctx->user_data);
        program_ctx_free(ctx);
        return;
    }

    gsize err_len = 0;
    const char *err_raw = stderr_bytes != nullptr
        ? g_bytes_get_data(stderr_bytes, &err_len)
        : nullptr;
    g_autofree char *err_copy = err_raw != nullptr ? g_strndup(err_raw, err_len) : g_strdup("");
    g_autofree char *err_msg = vertere_trim_dup(err_copy);
    if (*err_msg == '\0') {
        g_set_error(&error, VERTERE_CAPTURE_ERROR, 2,
                    "`%s` failed (status %d)", ctx->prog_name, status);
    } else {
        g_set_error(&error, VERTERE_CAPTURE_ERROR, 2,
                    "`%s` failed (status %d): %s", ctx->prog_name, status, err_msg);
    }
    ctx->on_done(nullptr, status, error, ctx->user_data);
    program_ctx_free(ctx);
}

static void run_program_async(
    const char *const *argv,
    GCancellable *cancellable,
    bool allow_nonzero,
    RunProgramCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
) {
    g_autoptr(GError) local_err = nullptr;
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &local_err);
    if (proc == nullptr) {
        g_autoptr(GError) err = g_error_new(
            VERTERE_CAPTURE_ERROR, 1,
            "cannot run `%s` — is it installed? (%s)",
            argv[0], local_err->message);
        on_done(nullptr, -1, err, user_data);
        if (destroy_data != nullptr && user_data != nullptr) {
            destroy_data(user_data);
        }
        return;
    }

    ProgramCtx *ctx = g_new0(ProgramCtx, 1);
    ctx->proc = proc;
    ctx->prog_name = g_strdup(argv[0]);
    ctx->allow_nonzero = allow_nonzero;
    ctx->on_done = on_done;
    ctx->user_data = user_data;
    ctx->destroy_data = destroy_data;

    g_subprocess_communicate_async(proc, nullptr, cancellable, on_communicate_done, ctx);
}

[[nodiscard]]
static GBytes *limit_png_size(GBytes *png, GError **error) {
    gsize len = 0;
    const uint8_t *data = g_bytes_get_data(png, &len);
    uint32_t width = 0;
    uint32_t height = 0;
    if (!vertere_png_dimensions(data, len, &width, &height)) {
        return g_bytes_ref(png);
    }

    uint32_t longest = MAX(width, height);
    if (longest <= MAX_IMAGE_DIMENSION) {
        return g_bytes_ref(png);
    }

    g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new_with_type("png", error);
    if (loader == nullptr) {
        return nullptr;
    }
    if (!gdk_pixbuf_loader_write(loader, data, len, error)) {
        return nullptr;
    }
    if (!gdk_pixbuf_loader_close(loader, error)) {
        return nullptr;
    }

    GdkPixbuf *orig = gdk_pixbuf_loader_get_pixbuf(loader);
    if (orig == nullptr) {
        g_set_error(error, VERTERE_CAPTURE_ERROR, 3, "cannot decode screenshot");
        return nullptr;
    }

    double scale = (double)MAX_IMAGE_DIMENSION / (double)longest;
    int dst_w = MAX((int)llround((double)width * scale), 1);
    int dst_h = MAX((int)llround((double)height * scale), 1);

    g_autoptr(GdkPixbuf) resized = gdk_pixbuf_scale_simple(
        orig, dst_w, dst_h, GDK_INTERP_BILINEAR);
    if (resized == nullptr) {
        g_set_error(error, VERTERE_CAPTURE_ERROR, 4, "cannot resize screenshot");
        return nullptr;
    }

    g_autofree char *out_buf = nullptr;
    gsize out_len = 0;
    if (!gdk_pixbuf_save_to_buffer(resized, &out_buf, &out_len, "png", error, nullptr)) {
        return nullptr;
    }
    return g_bytes_new_take(g_steal_pointer(&out_buf), out_len);
}

typedef struct {
    GCancellable *cancellable;
    VertereScreenshotCallback on_done;
    gpointer user_data;
    GDestroyNotify destroy_data;
} ShotCtx;

static void shot_ctx_free(ShotCtx *ctx) {
    if (ctx->destroy_data != nullptr && ctx->user_data != nullptr) {
        ctx->destroy_data(ctx->user_data);
    }
    g_clear_object(&ctx->cancellable);
    g_free(ctx);
}

static void on_grim_done(
    GBytes *grim_out,
    int,
    const GError *error,
    gpointer user_data
) {
    ShotCtx *ctx = user_data;
    if (error != nullptr) {
        ctx->on_done(nullptr, false, error, ctx->user_data);
        shot_ctx_free(ctx);
        return;
    }
    if (grim_out == nullptr || g_bytes_get_size(grim_out) == 0) {
        g_autoptr(GError) err = g_error_new_literal(
            VERTERE_CAPTURE_ERROR, 6, "grim produced an empty image");
        ctx->on_done(nullptr, false, err, ctx->user_data);
        shot_ctx_free(ctx);
        return;
    }

    g_autoptr(GError) err = nullptr;
    g_autoptr(GBytes) sized = limit_png_size(grim_out, &err);
    ctx->on_done(sized, false, err, ctx->user_data);
    shot_ctx_free(ctx);
}

static void on_slurp_done(
    GBytes *slurp_out,
    int status,
    const GError *error,
    gpointer user_data
) {
    ShotCtx *ctx = user_data;
    if (error != nullptr) {
        ctx->on_done(nullptr, false, error, ctx->user_data);
        shot_ctx_free(ctx);
        return;
    }
    if (status != 0) {
        ctx->on_done(nullptr, true, nullptr, ctx->user_data);
        shot_ctx_free(ctx);
        return;
    }

    gsize region_len = 0;
    const char *region_raw = g_bytes_get_data(slurp_out, &region_len);
    if (!g_utf8_validate(region_raw, (gssize)region_len, nullptr)) {
        g_autoptr(GError) err = g_error_new_literal(
            VERTERE_CAPTURE_ERROR, 5, "slurp printed invalid UTF-8");
        ctx->on_done(nullptr, false, err, ctx->user_data);
        shot_ctx_free(ctx);
        return;
    }
    g_autofree char *region_copy = g_strndup(region_raw, region_len);
    g_autofree char *region = vertere_trim_dup(region_copy);

    const char *const grim_argv[] = {"grim", "-g", region, "-", nullptr};
    run_program_async(grim_argv, ctx->cancellable, false, on_grim_done, ctx, nullptr);
}

void vertere_capture_screenshot_async(
    GCancellable *cancellable,
    VertereScreenshotCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
) {
    ShotCtx *ctx = g_new0(ShotCtx, 1);
    ctx->cancellable = cancellable != nullptr ? g_object_ref(cancellable) : nullptr;
    ctx->on_done = on_done;
    ctx->user_data = user_data;
    ctx->destroy_data = destroy_data;

    const char *const slurp_argv[] = {"slurp", "-f", "%x,%y %wx%h", nullptr};
    run_program_async(slurp_argv, cancellable, true, on_slurp_done, ctx, nullptr);
}

typedef struct {
    VertereTextCaptureCallback on_done;
    gpointer user_data;
    GDestroyNotify destroy_data;
} PasteCtx;

static void paste_ctx_free(gpointer data) {
    PasteCtx *ctx = data;
    if (ctx->destroy_data != nullptr && ctx->user_data != nullptr) {
        ctx->destroy_data(ctx->user_data);
    }
    g_free(ctx);
}

static void on_paste_done(
    GBytes *out,
    int,
    const GError *error,
    gpointer user_data
) {
    PasteCtx *ctx = user_data;
    if (error != nullptr) {
        ctx->on_done(nullptr, error, ctx->user_data);
        return;
    }
    gsize len = 0;
    const char *raw = out != nullptr ? g_bytes_get_data(out, &len) : nullptr;
    if (len > 0 && !g_utf8_validate(raw, (gssize)len, nullptr)) {
        g_autoptr(GError) err = g_error_new_literal(
            VERTERE_CAPTURE_ERROR, 7, "the text is not valid UTF-8");
        ctx->on_done(nullptr, err, ctx->user_data);
        return;
    }
    g_autofree char *text = g_strndup(raw != nullptr ? raw : "", len);
    ctx->on_done(text, nullptr, ctx->user_data);
}

static void paste_text_async(
    const char *const *argv,
    GCancellable *cancellable,
    VertereTextCaptureCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
) {
    PasteCtx *ctx = g_new0(PasteCtx, 1);
    ctx->on_done = on_done;
    ctx->user_data = user_data;
    ctx->destroy_data = destroy_data;
    run_program_async(argv, cancellable, false, on_paste_done, ctx, paste_ctx_free);
}

void vertere_capture_clipboard_async(
    GCancellable *cancellable,
    VertereTextCaptureCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
) {
    const char *const argv[] = {"wl-paste", "--no-newline", "--type", "text", nullptr};
    paste_text_async(argv, cancellable, on_done, user_data, destroy_data);
}

void vertere_capture_selection_async(
    GCancellable *cancellable,
    VertereTextCaptureCallback on_done,
    gpointer user_data,
    GDestroyNotify destroy_data
) {
    const char *const argv[] = {"wl-paste", "--primary", "--no-newline", "--type", "text", nullptr};
    paste_text_async(argv, cancellable, on_done, user_data, destroy_data);
}

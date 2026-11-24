#include "provider.h"

#include <glib.h>
#include <libsoup/soup.h>
#include <string.h>

static void test_validate_models_json(void) {
    static constexpr char JSON[] =
        "{\"data\":["
        "{\"id\":\"text-only\",\"architecture\":{\"input_modalities\":[\"text\"]}},"
        "{\"id\":\"vision-new\",\"architecture\":{\"input_modalities\":[\"text\",\"IMAGE\"]}},"
        "{\"id\":\"vision-old\",\"architecture\":{\"modality\":\"text+image->text\"}},"
        "{\"id\":\"text-old\",\"architecture\":{\"modality\":\"text->text\"}},"
        "{\"id\":\"proxy-unknown\",\"architecture\":{}}"
        "]}";
    size_t len = strlen(JSON);

    g_autoptr(GError) err = nullptr;
    g_assert_true(vertere_provider_validate_models_json(JSON, len, "vision-new", &err));
    g_assert_no_error(err);

    g_assert_true(vertere_provider_validate_models_json(JSON, len, "vision-old", &err));
    g_assert_no_error(err);

    g_assert_true(vertere_provider_validate_models_json(JSON, len, "proxy-unknown", &err));
    g_assert_no_error(err);

    g_assert_false(vertere_provider_validate_models_json(JSON, len, "text-only", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_assert_false(vertere_provider_validate_models_json(JSON, len, "text-old", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_assert_false(vertere_provider_validate_models_json(JSON, len, "missing", &err));
    g_assert_nonnull(err);
}

static void test_parse_sse_line(void) {
    g_autoptr(GError) err = nullptr;
    g_autofree char *delta = nullptr;
    bool done = false;

    g_assert_true(vertere_provider_parse_sse_line(": OPENROUTER PROCESSING\r\n", &delta, &done, &err));
    g_assert_null(delta);
    g_assert_false(done);

    g_assert_true(vertere_provider_parse_sse_line(
        "data: {\"choices\":[{\"delta\":{\"content\":\"你好\"}}]}\r\n",
        &delta, &done, &err));
    g_assert_no_error(err);
    g_assert_cmpstr(delta, ==, "你好");
    g_assert_false(done);
    g_clear_pointer(&delta, g_free);

    g_assert_true(vertere_provider_parse_sse_line("data: [DONE]\n", &delta, &done, &err));
    g_assert_null(delta);
    g_assert_true(done);

    g_assert_false(vertere_provider_parse_sse_line(
        "data: {\"error\":{\"message\":\"rate limited\"}}\n",
        &delta, &done, &err));
    g_assert_nonnull(err);
}

static void test_extra_json_validation_and_payload(void) {
    g_autoptr(GError) err = nullptr;
    g_assert_true(vertere_provider_validate_extra_json("", &err));
    g_assert_true(vertere_provider_validate_extra_json("   ", &err));
    g_assert_true(vertere_provider_validate_extra_json("{\"thinking\":{\"type\":\"disabled\"}}", &err));
    g_assert_no_error(err);

    g_assert_false(vertere_provider_validate_extra_json("[1,2,3]", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    g_assert_false(vertere_provider_validate_extra_json("{bad json", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    size_t len = 0;
    g_autofree char *with_extra = vertere_provider_build_text_payload(
        "deepseek/deepseek-flash", "sys", "hello",
        "{\"thinking\":{\"type\":\"disabled\"},\"reasoning_effort\":\"none\",\"model\":\"hijack\"}",
        &len);
    g_assert_nonnull(with_extra);
    g_assert_cmpuint(len, >, 0);
    g_assert_nonnull(strstr(with_extra, "\"thinking\":{\"type\":\"disabled\"}"));
    g_assert_nonnull(strstr(with_extra, "\"reasoning_effort\":\"none\""));
    g_assert_nonnull(strstr(with_extra, "\"model\":\"deepseek/deepseek-flash\""));
    g_assert_null(strstr(with_extra, "hijack"));

    g_autofree char *empty_extra = vertere_provider_build_text_payload(
        "deepseek/deepseek-flash", "sys", "hello", "  ", &len);
    g_assert_nonnull(empty_extra);
    g_assert_null(strstr(empty_extra, "\"thinking\""));
    g_assert_null(strstr(empty_extra, "\"reasoning_effort\""));

    g_autofree char *bad_url = g_strdup("https://example.com/v1");
    VertereSettings bad_s = {
        .api_key = "sk-test",
        .model = "deepseek/deepseek-flash",
        .target_lang = "",
        .fallback_lang = "",
        .base_url = bad_url,
        .extra_json = "{bad json",
    };
    g_autoptr(VertereProvider) bad_p = vertere_provider_new(&bad_s, "sk-test", &err);
    g_assert_null(bad_p);
    g_assert_nonnull(err);
}

typedef struct {
    GMainLoop *loop;
    bool called;
    bool ok;
} CheckTestState;

static void on_models_req(
    SoupServer *,
    SoupServerMessage *msg,
    const char *,
    GHashTable *,
    gpointer
) {
    static constexpr char BODY[] =
        "{\"data\":[{\"id\":\"vision-ok\",\"architecture\":{\"input_modalities\":[\"text\",\"image\"]}}]}";
    soup_server_message_set_status(msg, SOUP_STATUS_OK, nullptr);
    soup_server_message_set_response(
        msg, "application/json", SOUP_MEMORY_STATIC, BODY, sizeof(BODY) - 1);
}

static void on_check_done_test(const GError *error, gpointer user_data) {
    CheckTestState *st = user_data;
    st->called = true;
    st->ok = (error == nullptr);
    g_main_loop_quit(st->loop);
}

static void test_check_model_cancel_after_done(void) {
    g_autoptr(GError) err = nullptr;
    g_autoptr(SoupServer) server = soup_server_new(nullptr, nullptr);
    soup_server_add_handler(server, "/v1/models", on_models_req, nullptr, nullptr);
    g_assert_true(soup_server_listen_local(server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &err));
    g_assert_no_error(err);

    GSList *uris = soup_server_get_uris(server);
    g_assert_nonnull(uris);
    g_autofree char *root_uri = g_uri_to_string(uris->data);
    g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);

    size_t rlen = strlen(root_uri);
    if (rlen > 0 && root_uri[rlen - 1] == '/') {
        root_uri[rlen - 1] = '\0';
    }
    g_autofree char *base_url = g_strdup_printf("%s/v1", root_uri);

    VertereSettings s = {
        .api_key = "sk-test",
        .model = "vision-ok",
        .target_lang = "",
        .fallback_lang = "",
        .base_url = base_url,
        .extra_json = "",
    };
    g_autoptr(VertereProvider) provider = vertere_provider_new(&s, "sk-test", &err);
    g_assert_nonnull(provider);
    g_assert_no_error(err);

    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_autoptr(GMainLoop) loop = g_main_loop_new(nullptr, FALSE);
    CheckTestState st = {.loop = loop};

    vertere_provider_check_model(provider, cancel, on_check_done_test, &st, nullptr);
    g_main_loop_run(loop);

    g_assert_true(st.called);
    g_assert_true(st.ok);

    /* Cancelling after CheckCtx was freed must not trigger use-after-free. */
    g_cancellable_cancel(cancel);
    soup_server_disconnect(server);
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/provider/validate_models", test_validate_models_json);
    g_test_add_func("/provider/parse_sse", test_parse_sse_line);
    g_test_add_func("/provider/extra_json", test_extra_json_validation_and_payload);
    g_test_add_func("/provider/check_model_cancel_after_done", test_check_model_cancel_after_done);
    return g_test_run();
}

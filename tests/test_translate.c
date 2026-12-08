#include "translate.h"
#include "vertere.h"

#include <glib.h>
#include <string.h>

[[nodiscard]]
static VertereReply *reply_of(const char *const *deltas, size_t n) {
    VertereReply *r = vertere_reply_new();
    for (size_t i = 0; i < n; i++) {
        vertere_reply_push(r, deltas[i]);
    }
    return r;
}

static void test_collects_source_before_translation(void) {
    const char *d[] = {"<source>\nHel", "lo, ", "world\n"};
    g_autoptr(VertereReply) r = reply_of(d, _Countof(d));
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hello, world");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "");
    g_assert_true(vertere_reply_has_source(r));
}

static void test_splits_source_and_translation(void) {
    const char *d[] = {"<source>\nHello\n</source>\n<translation>\n你好\n</translation>"};
    g_autoptr(VertereReply) r = reply_of(d, _Countof(d));
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hello");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "你好");
    g_assert_true(vertere_reply_has_source(r));
}

static void test_splits_across_chunk_boundaries(void) {
    g_autoptr(VertereReply) r = vertere_reply_new();
    vertere_reply_push(r, "<sou");
    g_assert_false(vertere_reply_has_source(r));
    vertere_reply_push(r, "rce>Hel");
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hel");
    vertere_reply_push(r, "lo</sou");
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hello");
    vertere_reply_push(r, "rce>\n<trans");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "");
    vertere_reply_push(r, "lation>\xe4\xbd\xa0");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "\xe4\xbd\xa0");
    vertere_reply_push(r, "\xe5\xa5\xbd</trans");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "你好");
    vertere_reply_push(r, "lation>");
    vertere_reply_finish(r);
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hello");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "你好");
}

static void test_ignores_preamble_and_trailing_text(void) {
    const char *d[] = {
        "```xml\n<source>Hello</source>\n<translation>你好</translation>\n```\nextra"
    };
    g_autoptr(VertereReply) r = reply_of(d, _Countof(d));
    vertere_reply_finish(r);
    g_assert_cmpstr(vertere_reply_source(r), ==, "Hello");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "你好");
}

static void test_keeps_newlines_and_lt_characters(void) {
    g_autoptr(VertereReply) r = vertere_reply_new();
    vertere_reply_push(r, "<source>\nline one\nline two\n</source>\n<translation>\n第一行\n");
    vertere_reply_push(r, "a <");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "第一行\na");
    vertere_reply_push(r, " b\n</translation>");
    vertere_reply_finish(r);
    g_assert_cmpstr(vertere_reply_source(r), ==, "line one\nline two");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "第一行\na < b");
}

static void test_unstructured_fallback_on_finish(void) {
    const char *d1[] = {"你好"};
    g_autoptr(VertereReply) r1 = reply_of(d1, _Countof(d1));
    g_assert_cmpstr(vertere_reply_translation(r1), ==, "");
    vertere_reply_finish(r1);
    g_assert_cmpstr(vertere_reply_translation(r1), ==, "你好");
    g_assert_cmpstr(vertere_reply_source(r1), ==, "");

    const char *d2[] = {"<source>Hello</source>\n你好"};
    g_autoptr(VertereReply) r2 = reply_of(d2, _Countof(d2));
    vertere_reply_finish(r2);
    g_assert_cmpstr(vertere_reply_source(r2), ==, "Hello");
    g_assert_cmpstr(vertere_reply_translation(r2), ==, "你好");

    g_autoptr(VertereReply) r3 = vertere_reply_new();
    vertere_reply_push(r3, "<source>Hello</source>\n<translation>a <");
    vertere_reply_finish(r3);
    g_assert_cmpstr(vertere_reply_translation(r3), ==, "a <");
}

static void test_empty_and_hyphen_sentinel(void) {
    const char *d1[] = {"<source></source>\n<translation></translation>"};
    g_autoptr(VertereReply) r1 = reply_of(d1, _Countof(d1));
    vertere_reply_finish(r1);
    g_assert_true(vertere_reply_is_empty(r1));
    g_assert_cmpstr(vertere_reply_source(r1), ==, "");
    g_assert_cmpstr(vertere_reply_translation(r1), ==, "");

    const char *d2[] = {"  \n ", "\t"};
    g_autoptr(VertereReply) r2 = reply_of(d2, _Countof(d2));
    vertere_reply_finish(r2);
    g_assert_true(vertere_reply_is_empty(r2));

    g_autoptr(VertereReply) r3 = vertere_reply_new();
    vertere_reply_push(r3, "-");
    vertere_reply_finish(r3);
    g_assert_true(vertere_reply_is_empty(r3));
    g_assert_cmpstr(vertere_reply_translation(r3), ==, "");

    g_autoptr(VertereReply) r4 = vertere_reply_new_with_source("???");
    vertere_reply_push(r4, " - \n");
    vertere_reply_finish(r4);
    g_assert_cmpstr(vertere_reply_source(r4), ==, "???");
    g_assert_cmpstr(vertere_reply_translation(r4), ==, "");
}

static void test_text_mode_preserves_xml_like_content(void) {
    g_autoptr(VertereReply) r = vertere_reply_new_with_source("<source>hello</source>");
    vertere_reply_push(r, "<source>你好</source>");
    vertere_reply_finish(r);
    g_assert_true(vertere_reply_has_source(r));
    g_assert_cmpstr(vertere_reply_source(r), ==, "<source>hello</source>");
    g_assert_cmpstr(vertere_reply_translation(r), ==, "<source>你好</source>");
}

static void test_prompts(void) {
    g_autofree char *img = vertere_image_system_prompt("Simplified Chinese", "");
    g_assert_nonnull(strstr(img, "Simplified Chinese"));
    g_assert_nonnull(strstr(img, "<source>"));
    g_assert_nonnull(strstr(img, "<translation>"));
    g_assert_nonnull(strstr(img, "output it unchanged"));
    g_assert_null(strstr(img, "instead"));
    g_assert_true(strstr(img, "<source>") < strstr(img, "<translation>"));

    g_autofree char *txt = vertere_text_system_prompt("Simplified Chinese", "");
    g_assert_nonnull(strstr(txt, "Simplified Chinese"));
    g_assert_nonnull(strstr(txt, "<source_text>"));
    g_assert_null(strstr(txt, "<translation>"));

    g_autofree char *img_fb = vertere_image_system_prompt("Simplified Chinese", "English");
    g_autofree char *txt_fb = vertere_text_system_prompt("Simplified Chinese", "English");
    g_assert_nonnull(strstr(img_fb, "translate it into English instead"));
    g_assert_null(strstr(img_fb, "output it unchanged"));
    g_assert_nonnull(strstr(txt_fb, "translate it into English instead"));
    g_assert_null(strstr(txt_fb, "output it unchanged"));

    g_autofree char *same_lang = vertere_text_system_prompt("English", "english");
    g_assert_nonnull(strstr(same_lang, "output it unchanged"));
    g_assert_null(strstr(same_lang, "instead"));

    g_autofree char *img_blank = vertere_image_system_prompt("English", "   ");
    g_autofree char *img_empty = vertere_image_system_prompt("English", "");
    g_assert_cmpstr(img_blank, ==, img_empty);

    g_autofree char *user_prompt = vertere_text_user_prompt("How do I exit vim?");
    g_assert_nonnull(strstr(user_prompt, "<source_text>\nHow do I exit vim?\n</source_text>"));
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/translate/collects_source_first", test_collects_source_before_translation);
    g_test_add_func("/translate/splits_source_and_translation", test_splits_source_and_translation);
    g_test_add_func("/translate/splits_across_chunks", test_splits_across_chunk_boundaries);
    g_test_add_func("/translate/ignores_preamble_and_trailing", test_ignores_preamble_and_trailing_text);
    g_test_add_func("/translate/keeps_newlines_and_lt", test_keeps_newlines_and_lt_characters);
    g_test_add_func("/translate/unstructured_fallback", test_unstructured_fallback_on_finish);
    g_test_add_func("/translate/empty_and_hyphen_sentinel", test_empty_and_hyphen_sentinel);
    g_test_add_func("/translate/text_mode_xml_content", test_text_mode_preserves_xml_like_content);
    g_test_add_func("/translate/prompts", test_prompts);
    return g_test_run();
}

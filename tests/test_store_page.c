/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc5_store_page.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define ID "620"
#define HASH "0123456789abcdef0123456789abcdef01234567"
#define BASE "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/"
#define DIR BASE ID "/"
#define FILE1 "ss_" HASH ".600x338.jpg"
#define FILE2 "ss_a123456789abcdef0123456789abcdef01234567.600x338.jpg"
#define SHOT(s) "{\"path_thumbnail\":\"" s "\"}"
#define OPEN "{\"" ID "\":{\"success\":true,\"data\":{\"steam_appid\":" ID ","
#define CLOSE "}}}"

typedef struct Fixture {
    const char *body, *language;
    unsigned calls;
    int status, offline;
} Fixture;

static int get(void *context, const char *url, Pc5Buf *out, size_t max, int *status)
{
    Fixture *f = context;
    char expected[200];
    assert(!pc5_format(expected, sizeof(expected), "https://store.steampowered.com/api/appdetails?appids=" ID
                       "&l=%s&filters=basic,genres,release_date,screenshots,metacritic", f->language));
    assert(!strcmp(url, expected) && max <= 256u * 1024 && max >= 32768);
    assert(++f->calls == 1);
    *status = f->status;
    /* Include a partial response on transport failure to exercise cleanup. */
    assert(!pc5_buf_puts(out, f->body));
    return f->offline ? -1 : 0;
}

static int request(const char *body, const char *locale, const char *language, int status, Pc5StorePage *card)
{
    Fixture f = { .body = body, .language = language, .status = status, .offline = status == 0 };
    Pc5Http http = { .context = &f, .get = get };
    int result = pc5_store_page_fetch(620, locale, &http, card);
    assert(f.calls == 1);
    if (!result) assert(card->appid == 620);
    return result;
}

static void card_data(void)
{
    const char *body = OPEN
        "\"short_description\":\"  \\u041c\\u0438\\u0440\\n&amp; <b>Steam</b>&nbsp;\\ud83d\\ude80  \","
        "\"genres\":[{\"description\":\"Экшен\"},null,{\"description\":\"RPG\"}],"
        "\"supported_languages\":\"английский<strong>*</strong>, русский<br><strong>*</strong>озвучивание\","
        "\"release_date\":{\"date\":\"18 апр. 2011 г.\"},\"metacritic\":{\"score\":95},"
        "\"screenshots\":[" SHOT(DIR FILE1 "?t=1790187113") "," SHOT(DIR FILE1 "?t=1790187113") ","
        SHOT(DIR HASH "/" FILE2) ","
        SHOT("https:\\/\\/cdn.cloudflare.steamstatic.com\\/steam\\/apps\\/620\\/" FILE1) "]" CLOSE;
    Pc5StorePage card;
    assert(!request(body, "ru", "russian", 200, &card));
    assert(!strcmp(card.description, "Мир & Steam 🚀"));
    assert(!strcmp(card.languages, "английский, русский"));
    assert(!strcmp(card.genres, "Экшен, RPG"));
    assert(!strcmp(card.release_date, "18 апр. 2011 г.") && card.metacritic == 95);
    assert(card.shot_count == 3 && !strcmp(card.shots[0], DIR FILE1 "?t=1790187113"));
    assert(!strcmp(card.shots[1], DIR HASH "/" FILE2));
    assert(!strcmp(card.shots[2], "https://cdn.cloudflare.steamstatic.com/steam/apps/620/" FILE1));
    assert(!card.shots[3][0]);
}

static void limits(void)
{
    const char *body = OPEN "\"screenshots\":["
        SHOT("http://shared.akamai.steamstatic.com/store_item_assets/steam/apps/620/" FILE1) ","
        SHOT("https://shared.akamai.steamstatic.com.example.org/store_item_assets/steam/apps/620/" FILE1) ","
        SHOT("https://shared.akamai.steamstatic.com@example.org/store_item_assets/steam/apps/620/" FILE1) ","
        SHOT(BASE "6200/" FILE1) "," SHOT(DIR "abc/" FILE1) "," SHOT(DIR "../" FILE1) ","
        SHOT(DIR FILE1 "?t=32&key=extra") "," SHOT(DIR FILE1 "#extra") ","
        SHOT(DIR FILE1 "\\u0000other") "," SHOT(DIR FILE1 "\\r\\n") ","
        SHOT(DIR "ss_" HASH ".1920x1080.jpg") ",{\"path_full\":\"" DIR FILE1 "\"},"
        SHOT(DIR FILE1) "," SHOT(DIR FILE2) "," SHOT(DIR HASH "/" FILE1) ","
        SHOT(DIR HASH "/" FILE2) "," SHOT(DIR "ss_" HASH ".600x337.jpg") ","
        SHOT("https://cdn.fastly.steamstatic.com/steam/apps/620/" FILE1) "],"
        "\"metacritic\":{\"score\":999},\"short_description\":false" CLOSE;
    Pc5StorePage card;
    assert(!request(body, "en", "english", 200, &card));
    assert(!card.metacritic && !card.description[0] && card.shot_count == PC5_STORE_SHOTS);
    assert(!strcmp(card.shots[0], DIR FILE1) && !strcmp(card.shots[1], DIR FILE2));
    assert(!strcmp(card.shots[4], DIR "ss_" HASH ".600x337.jpg"));

    Pc5Buf long_text = { 0 };
    assert(!pc5_buf_puts(&long_text, OPEN "\"short_description\":\""));
    for (int i = 0; i < 700; ++i) assert(!pc5_buf_puts(&long_text, "🚀"));
    assert(!pc5_buf_puts(&long_text, "\"" CLOSE) && !pc5_buf_terminate(&long_text));
    assert(!request((const char *)long_text.data, "de", "german", 200, &card));
    assert(strlen(card.description) == (sizeof(card.description) - 1) / 4 * 4);
    assert(!strcmp(card.description + strlen(card.description) - 4, "🚀"));
    pc5_buf_free(&long_text);
}

static void missing(void)
{
    static const char *const invalid[] = {
        "", "{}", "{", "{\"620\":{\"success\":false}}", "{\"620\":{\"success\":\"true\"}}",
        "{\"620\":{\"success\":true,\"data\":{\"steam_appid\":621,\"short_description\":\"wrong\"}}}",
        "{\"630\":{\"success\":true,\"data\":{\"steam_appid\":620,\"short_description\":\"wrong\"}}}",
        OPEN "\"short_description\":null,\"genres\":[],\"screenshots\":[]" CLOSE,
        OPEN "\"metacritic\":{\"score\":3.5}" CLOSE,
    };
    const Pc5StorePage blank = { 0 };
    const char *body = OPEN "\"short_description\":\"ok\"" CLOSE;
    Pc5StorePage card;
    const int errors[] = { 0, 404, 429, 503 };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        memset(&card, 0xff, sizeof(card));
        assert(request(invalid[i], "en", "english", 200, &card) == -1);
        assert(!memcmp(&card, &blank, sizeof(card)));
    }
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i)
        assert(request(body, NULL, "english", errors[i], &card) == -1 && !memcmp(&card, &blank, sizeof(card)));
    Pc5Http http = { .get = get };
    assert(pc5_store_page_fetch(0, "en", &http, &card) == -1);
    assert(pc5_store_page_fetch(620, "en", NULL, &card) == -1);
    assert(pc5_store_page_fetch(620, "en", &http, NULL) == -1);
    assert(pc5_store_page_fetch(620, "en", &(Pc5Http){ 0 }, &card) == -1);
    const char *const languages[][2] = {
        { "fr-CA", "french" }, { "zh-Hans", "schinese" }, { "zh-Hant", "tchinese" },
        { "pt-BR", "brazilian" }, { "pt-PT", "portuguese" }, { "es-419", "latam" },
        { "ko", "koreana" }, { "ja", "japanese" }, { "ru&cc=na", "english" }, { "RU", "russian" },
    };
    for (size_t i = 0; i < sizeof(languages) / sizeof(languages[0]); ++i) {
        assert(!request(body, languages[i][0], languages[i][1], 200, &card));
        assert(!strcmp(card.description, "ok") && !card.shot_count && !card.metacritic);
    }
}

int main(void)
{
    card_data();
    limits();
    missing();
    puts("Steam store page metadata, languages, CDN thumbnails, limits and offline handling passed");
    return 0;
}

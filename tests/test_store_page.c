/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc5_store_page.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    const char *second;
    int second_status;
} Fixture;

static int get(void *context, const char *url, Pc5Buf *out, size_t max, int *status)
{
    Fixture *f = context;
    char expected[200];
    assert(!pc5_format(expected, sizeof(expected), "https://store.steampowered.com/api/appdetails?appids=" ID
                       "&l=%s&filters=basic,genres,release_date,screenshots,metacritic%s", f->language,
                       f->calls ? "&cc=US" : ""));
    assert(!strcmp(url, expected) && max <= 256u * 1024 && max >= 32768);
    assert(++f->calls <= 2);
    *status = f->calls == 2 && f->second ? f->second_status : f->status;
    /* Include a partial response on transport failure to exercise cleanup. */
    assert(!pc5_buf_puts(out, f->calls == 2 && f->second ? f->second : f->body));
    return f->offline ? -1 : 0;
}

static int request(const char *body, const char *locale, const char *language, int status, Pc5StorePage *card)
{
    Fixture f = { .body = body, .language = language, .status = status, .offline = status == 0 };
    Pc5Http http = { .context = &f, .get = get };
    int result = pc5_store_page_fetch(620, locale, &http, card);
    assert(f.calls && f.calls <= (status == 200 ? 2u : 1u));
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

static void catalogues(void)
{
    const char *full = OPEN "\"short_description\":\"second\",\"supported_languages\":\"русский\","
        "\"genres\":[{\"description\":\"Экшен\"}],\"release_date\":{\"date\":\"2026\"},"
        "\"screenshots\":[" SHOT(DIR FILE1) "," SHOT(DIR FILE2) "," SHOT(DIR HASH "/" FILE2) "]" CLOSE;
    Fixture f = {.body = full, .language = "russian", .status = 200};
    Pc5Http http = {.context = &f, .get = get};
    Pc5StorePage card;
    assert(!pc5_store_page_fetch(620, "ru", &http, &card) && f.calls == 1);
    f.calls = 0;
    f.body = "{\"620\":{\"success\":false}}";
    f.second = full;
    f.second_status = 200;
    assert(!pc5_store_page_fetch(620, "ru", &http, &card) && f.calls == 2);
    assert(card.shot_count == 3 && !strcmp(card.genres, "Экшен") && !strcmp(card.languages, "русский"));
    f.calls = 0;
    f.body = OPEN "\"short_description\":\"local\",\"screenshots\":[" SHOT(DIR FILE2) "]" CLOSE;
    assert(!pc5_store_page_fetch(620, "ru", &http, &card) && f.calls == 2);
    assert(!strcmp(card.description, "local") && !strcmp(card.languages, "русский"));
    assert(card.shot_count == 3 && !strcmp(card.shots[0], DIR FILE2) && !strcmp(card.shots[1], DIR FILE1));
    f.calls = 0;
    f.second_status = 503;
    assert(!pc5_store_page_fetch(620, "ru", &http, &card) && f.calls == 2);
    assert(!strcmp(card.description, "local") && !card.languages[0] && card.shot_count == 1);
    f.calls = 0;
    f.body = "{\"620\":{\"success\":true,\"data\":{\"steam_appid\":621,\"short_description\":\"wrong\"}}}";
    assert(pc5_store_page_fetch(620, "ru", &http, &card) && f.calls == 1 && !card.appid);
}

static int search(void *context, const char *url, Pc5Buf *out, size_t max, int *status)
{
    Fixture *f = context;
    assert(++f->calls == 1 && max == (256u << 10));
    assert(!strcmp(url, "https://store.steampowered.com/api/storesearch/?term=sample%20of%20war%20e%20day&cc=US&l=russian"));
    *status = f->status;
    return pc5_buf_puts(out, f->body);
}

static void lookup(void)
{
    const char *slug = "sample-of-war-e-day";
    Fixture f = {.status = 200, .body = "{\"items\":["
        "{\"type\":\"app\",\"name\":\"Sample of War: E-Day Bonus Pack\",\"id\":89},"
        "{\"type\":\"sub\",\"name\":\"Sample of War: E-Day\",\"id\":91},"
        "{\"type\":\"app\",\"name\":\"Sample of War®: E-Day\",\"id\":620}]}"};
    const Pc5Http http = {.context = &f, .get = search};
    assert(pc5_store_find_app(NULL, slug, "ru", &http) == 620);
    f.calls = 0;
    assert(pc5_store_find_app("Sample of War: E-Day", "", "ru", &http) == 620);
    f.calls = 0;
    f.body = "{\"items\":[{\"type\":\"app\",\"name\":\"Sample of War: E-Day\",\"id\":620},"
             "{\"type\":\"app\",\"name\":\"Sample of War E Day\",\"id\":622}]}";
    assert(!pc5_store_find_app("", slug, "ru", &http));
    f.calls = 0;
    f.body = "{\"items\":[{\"type\":\"app\",\"name\":\"Sample of War: E-Day DLC\",\"id\":620}]}";
    assert(!pc5_store_find_app("", slug, "ru", &http));
    f.calls = 0;
    assert(!pc5_store_find_app("/path/private", "../slug", "ru", &http));
    assert(!pc5_store_find_app("", "game", "ru", &http));
    assert(!pc5_store_find_app("620", "", "ru", &http) && !f.calls);
}

static void artwork(void)
{
    char root[] = "/tmp/pc5-store-XXXXXX", file[PC5_PATH];
    assert(mkdtemp(root));
    assert(!pc5_format(file, sizeof(file), "%s/prefixes/item/pc5", root) && !pc5_mkdirs(file));
    assert(!pc5_format(file, sizeof(file), "%s/prefixes/item/pc5/background.txt", root));
    static const struct { const char *text; uint32_t expected; } cases[] = {
        {"\n620\n", 620}, {DIR "library_hero.jpg\n0\n", 620},
        {DIR HASH "/library_600x900_2x.jpg?t=1234\r\n620\r\n", 620},
        {DIR "library_hero.jpg\n621\n", 0}, {DIR "../../library_hero.jpg\n", 0},
        {"https://shared.akamai.steamstatic.com.example.com/steam/apps/620/header.jpg", 0},
        {"\n4294967296\n", 0}, {"\n42abc\n", 0}, {"\n-42\n", 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        assert(!pc5_write_file(file, cases[i].text, strlen(cases[i].text)));
        assert(pc5_store_artwork_appid(root, "item") == cases[i].expected);
    }
    assert(!unlink(file));
    for (unsigned i = 0; i < 3; ++i) {
        *strrchr(file, '/') = 0;
        assert(!rmdir(file));
    }
    assert(!rmdir(root));
}

static const unsigned char preview[] = {0xff,0xd8,0x40,0x42,0x44,0x46,0xff,0xd9};

typedef struct CacheFixture {
    unsigned details, images, bad_image, offline;
} CacheFixture;

static int decode_preview(const void *data, size_t len, Pc5Image *out)
{
    if (len != sizeof(preview) || memcmp(data, preview, len)) return -1;
    out->w = 600;
    out->h = 338;
    return 0;
}

static int cache_get(void *context, const char *url, Pc5Buf *out, size_t max, int *status)
{
    CacheFixture *f = context;
    *status = f->offline ? 0 : 200;
    if (!strncmp(url, DIR, strlen(DIR))) {
        assert(max == PC5_STORE_SHOT_BYTES);
        ++f->images;
        if (f->offline) return -1;
        if (f->bad_image == 1) return pc5_buf_puts(out, "truncated");
        if (f->bad_image == 2) {
            assert(!pc5_buf_put(out, preview, sizeof(preview)));
            out->data[3] ^= 1; /* Header and trailer intact but the decoder rejects it. */
            return 0;
        }
        return pc5_buf_put(out, preview, sizeof(preview));
    }
    assert(strstr(url, "/appdetails?appids=620&l=") && max <= 256u * 1024u);
    ++f->details;
    if (f->offline) return -1;
    return pc5_buf_printf(out, OPEN "\"short_description\":\"%s\",\"genres\":[{\"description\":\"RPG\"}],"
                          "\"release_date\":{\"date\":\"2026\"},\"supported_languages\":\"English\","
                          "\"screenshots\":[" SHOT(DIR FILE1 "?t=123") "," SHOT(DIR FILE2) ","
                          SHOT(DIR HASH "/" FILE1) "]" CLOSE,
                          strstr(url, "&l=russian") ? "Описание" : "Description");
}

static void load_shots(const char *root, Pc5StorePage *page, const Pc5Http *http, int expected)
{
    int offline = 0;
    int loaded = 0;
    for (int i = 0; i < page->shot_count; ++i) {
        Pc5Image image = {0};
        if (!pc5_store_shot_cached(root, "item", page, i, http, &offline, decode_preview, &image)) {
            assert(image.w == 600 && image.h == 338);
            ++loaded;
        }
    }
    assert(loaded == expected);
}

static void corrupt(const char *path)
{
    Pc5Buf bytes = {0};
    assert(!pc5_read_file(path, &bytes, PC5_STORE_SHOT_BYTES) && bytes.len > 3);
    bytes.data[bytes.len - 3] ^= 1;
    assert(!pc5_write_file(path, bytes.data, bytes.len));
    pc5_buf_free(&bytes);
}

#undef DIR
static void cache(void)
{
    char root[] = "/tmp/pc5-cache-XXXXXX", prefix[PC5_PATH], reg[PC5_PATH], dir[PC5_PATH], file[PC5_PATH];
    CacheFixture f = {0};
    Pc5Http http = {.context = &f, .get = cache_get};
    Pc5StorePage card;
    assert(mkdtemp(root));
    assert(!pc5_format(prefix, sizeof(prefix), "%s/prefixes/item", root) && !pc5_mkdirs(prefix));
    assert(!pc5_join(reg, sizeof(reg), prefix, "system.reg") && !pc5_write_file(reg, "test", 4));
    assert(!pc5_join(dir, sizeof(dir), prefix, "pc5/store"));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card));
    assert(card.shot_count == 3 && !strcmp(card.description, "Описание"));
    load_shots(root, &card, &http, 3);
    assert(f.details == 1 && f.images == 3);
    /* No ID, no search, no transport calls. A trusted app change must miss. */
    f = (CacheFixture){0};
    assert(!pc5_store_page_cached(root, "item", 0, "sample of war", "sample", "ru", &http, &card));
    load_shots(root, &card, &http, 3);
    assert(!f.details && !f.images);
    assert(pc5_store_page_cached(root, "item", 621, NULL, NULL, "ru", NULL, &card) < 0 && !card.appid);
    assert(pc5_store_page_cached(root, "../item", 0, NULL, NULL, "ru", NULL, &card) < 0);
    assert(!pc5_store_page_cached(root, "item", 0, NULL, NULL, "ru", NULL, &card));
    load_shots(root, &card, NULL, 3);
    assert(pc5_store_page_cached(root, "item", 0, NULL, NULL, "en", NULL, &card) == 1);
    assert(!strcmp(card.language, "russian"));
    assert(!pc5_store_page_cached(root, "item", 0, NULL, NULL, "en", &http, &card));
    assert(!strcmp(card.description, "Description"));
    load_shots(root, &card, &http, 3);
    assert(f.details == 1 && !f.images);
    /* Same Steam content, new timestamp. Different language artwork keeps
     * the original intact in the shared slot. */
    pc5_copy(card.shots[0], sizeof(card.shots[0]), BASE ID "/" FILE1 "?t=456");
    load_shots(root, &card, &http, 3);
    assert(!f.images);
    pc5_copy(card.shots[0], sizeof(card.shots[0]), BASE ID "/" FILE2);
    load_shots(root, &card, &http, 3);
    assert(f.images == 1);
    load_shots(root, &card, NULL, 3);
    assert(!pc5_store_page_cached(root, "item", 0, NULL, NULL, "ru", &http, &card));
    load_shots(root, &card, &http, 3);
    assert(f.details == 1 && f.images == 1);

    /* An interrupted image publication cannot hide the other two slots.
     * Only the missing slot is retried, and a bad download is never kept. */
    assert(!pc5_join(file, sizeof(file), dir, "shot-0.bin") && !unlink(file));
    f = (CacheFixture){.offline = 1};
    load_shots(root, &card, &http, 2);
    assert(f.images == 1);
    f = (CacheFixture){.bad_image = 1};
    load_shots(root, &card, &http, 2);
    f.bad_image = 2;
    load_shots(root, &card, &http, 2);
    assert(f.images == 2 && !pc5_exists(file));
    f.bad_image = 0;
    load_shots(root, &card, &http, 3);
    assert(f.images == 3);
    corrupt(file);
    load_shots(root, &card, NULL, 2);
    load_shots(root, &card, &http, 3);
    assert(f.images == 4);
    assert(!pc5_join(file, sizeof(file), dir, "card-russian.bin.part") && !pc5_write_file(file, "broken", 6));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card) && !f.details);
    assert(!pc5_join(file, sizeof(file), dir, "card-russian.bin"));
    corrupt(file);
    assert(pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", NULL, &card) == 1);
    assert(!strcmp(card.language, "english"));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card) && f.details == 1);
    assert(!pc5_write_file(file, "short", 5));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card) && f.details == 2);
    assert(!pc5_join(file, sizeof(file), dir, "last.bin"));
    corrupt(file);
    assert(pc5_store_page_cached(root, "item", 0, NULL, NULL, "de", NULL, &card) == 1);
    assert(!pc5_join(file, sizeof(file), dir, "shot-2.bin") && !unlink(file));
    assert(!symlink(reg, file));
    load_shots(root, &card, NULL, 2);
    char notes[PC5_PATH], other[PC5_PATH];
    assert(!pc5_join(notes, sizeof(notes), prefix, "pc5"));
    const char *keep[] = {"shot-5.bin", "shot-english-1.bin.part.part", "card-other.bin", "notes.txt"};
    for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); ++i) {
        assert(!pc5_join(other, sizeof(other), dir, keep[i]) && !pc5_write_file(other, "mine", 4));
    }
    assert(!pc5_join(other, sizeof(other), dir, "card-french.bin") && !pc5_mkdirs(other));
    pc5_store_cache_delete(notes);
    /* A symlink occupying a managed filename, a directory and unrelated
     * files survive. The regular cached cards and JPEGs still disappear. */
    assert(pc5_exists(file) && pc5_is_file(reg) && !unlink(file));
    assert(pc5_is_dir(other) && !rmdir(other));
    for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); ++i) {
        assert(!pc5_join(other, sizeof(other), dir, keep[i]) && pc5_is_file(other) && !unlink(other));
    }
    assert(!rmdir(dir));
    assert(pc5_store_page_cached(root, "item", 0, NULL, NULL, "ru", NULL, &card) < 0);
    assert(!symlink(root, dir));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card));
    assert(!pc5_join(file, sizeof(file), root, "card-russian.bin") && !pc5_exists(file));
    assert(!pc5_write_file(file, "unrelated", 9));
    pc5_store_cache_delete(notes);
    assert(pc5_exists(dir) && pc5_is_file(file) && !unlink(file));
    assert(!unlink(dir) && !unlink(reg));
    *strrchr(dir, '/') = 0;
    assert(!rmdir(dir) && !rmdir(prefix));
    assert(!pc5_store_page_cached(root, "item", 620, NULL, NULL, "ru", &http, &card));
    assert(!pc5_exists(prefix));
    *strrchr(prefix, '/') = 0;
    assert(!rmdir(prefix) && !rmdir(root));
}

int main(void)
{
    card_data();
    limits();
    missing();
    catalogues();
    lookup();
    artwork();
    cache();
    puts("Steam store page metadata, languages, CDN thumbnails, limits and offline handling passed");
    return 0;
}

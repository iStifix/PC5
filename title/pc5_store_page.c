/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc5_store_page.h"
#include "pc5_json.h"

#include <string.h>

enum { ANSWER_BYTES = 256 * 1024, ANSWER_TOKENS = 8192 };

static const char *store_language(const char *locale)
{
    static const char *const map[][2] = {
        { "ar", "arabic" }, { "id", "indonesian" }, { "cs", "czech" }, { "da", "danish" },
        { "de", "german" }, { "es", "spanish" }, { "es-419", "latam" }, { "fr", "french" },
        { "fr-CA", "french" }, { "it", "italian" }, { "hu", "hungarian" }, { "nl", "dutch" },
        { "no", "norwegian" }, { "pl", "polish" }, { "pt-BR", "brazilian" }, { "pt-PT", "portuguese" },
        { "ro", "romanian" }, { "fi", "finnish" }, { "sv", "swedish" }, { "vi", "vietnamese" },
        { "tr", "turkish" }, { "el", "greek" }, { "ru", "russian" }, { "uk", "ukrainian" },
        { "ja", "japanese" }, { "ko", "koreana" }, { "zh-Hans", "schinese" }, { "zh-Hant", "tchinese" },
    };
    for (size_t i = 0; locale && i < sizeof(map) / sizeof(map[0]); ++i)
        if (!pc5_casecmp(locale, map[i][0])) return map[i][1];
    return "english";
}

/* Steam returns HTML in otherwise plain display fields. Decode one layer
 * of common entities, not the full store description or arbitrary links. */
static const char *entity(const char **at)
{
    static const char *const names[][2] = {
        { "&amp;", "&" }, { "&quot;", "\"" }, { "&#039;", "'" }, { "&#39;", "'" },
        { "&apos;", "'" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&nbsp;", " " },
        { "&#x27;", "'" }, { "&ndash;", "\xe2\x80\x93" }, { "&mdash;", "\xe2\x80\x94" },
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        size_t n = strlen(names[i][0]);
        if (!strncmp(*at, names[i][0], n)) {
            *at += n;
            return names[i][1];
        }
    }
    return NULL;
}

static void display_text(const Pc5Json *json, uint32_t token, char *out, size_t size, int languages)
{
    char raw[4096];
    uint16_t units[1536];
    char *dst = raw;
    int space = 0;

    *out = 0;
    if (!token || json->tokens[token].type != PC5_JSON_STRING ||
        pc5_json_text(json, token, raw, sizeof(raw))) return;
    for (const char *s = raw; *s; ) {
        if (*s == '<') {
            const char *end = strchr(s, '>');
            if (end) {
                if (!strncmp(s, "<br", 3) || !strncmp(s, "<BR", 3)) {
                    /* The text after the asterisk is a localized legend for full audio. */
                    if (languages && (!strncmp(end + 1, "<strong>*", 9) || end[1] == '*')) break;
                    space = 1;
                }
                s = end + 1;
                continue;
            }
        }
        const char *decoded = *s == '&' ? entity(&s) : NULL;
        if (decoded ? *decoded == ' ' : (unsigned char)*s <= ' ' || *s == 127) {
            space = 1;
            if (!decoded) ++s;
            continue;
        }
        if (!decoded && languages && *s == '*') { ++s; continue; }
        if (space && dst != raw) *dst++ = ' ';
        space = 0;
        if (decoded) {
            while (*decoded) *dst++ = *decoded++;
        } else {
            *dst++ = *s++;
        }
    }
    *dst = 0;
    /* Normalize malformed UTF-8 and cut only at character boundaries. */
    pc5_utf16_from_utf8(units, sizeof(units) / sizeof(units[0]), raw);
    pc5_utf8_from_utf16(out, size, units);
}

static int hex_digest(const char *s)
{
    for (unsigned i = 0; i < 40; ++i)
        if (!s[i] || !strchr("0123456789abcdefABCDEF", s[i])) return 0;
    return 1;
}

/* Match the whole authority and the requested app's screenshot directory.
 * Newer Steam uploads insert a content hash directory before the filename. */
static int thumbnail(const char *url, const char *id)
{
    static const char *const bases[] = {
        "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/",
        "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/",
        "https://shared.cloudflare.steamstatic.com/store_item_assets/steam/apps/",
        "https://cdn.akamai.steamstatic.com/steam/apps/",
        "https://cdn.cloudflare.steamstatic.com/steam/apps/",
        "https://cdn.fastly.steamstatic.com/steam/apps/",
    };
    const char *s = NULL;
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        size_t n = strlen(bases[i]);
        if (!strncmp(url, bases[i], n)) { s = url + n; break; }
    }
    if (!s || strncmp(s, id, strlen(id)) || s[strlen(id)] != '/') return 0;
    s += strlen(id) + 1;
    if (hex_digest(s) && s[40] == '/') s += 41;
    if (strncmp(s, "ss_", 3) || !hex_digest(s + 3)) return 0;
    s += 43;
    if (strncmp(s, ".600x338.jpg", 12) && strncmp(s, ".600x337.jpg", 12)) return 0;
    s += 12;
    if (!*s) return 1;
    if (strncmp(s, "?t=", 3)) return 0;
    size_t digits = strspn(s + 3, "0123456789");
    return digits && digits <= 20 && !s[3 + digits];
}

static void screenshots(const Pc5Json *json, uint32_t list, const char *id, Pc5StorePage *out)
{
    char url[sizeof(out->shots[0])];
    for (uint32_t i = 0; i < 64 && out->shot_count < PC5_STORE_SHOTS; ++i) {
        uint32_t item = pc5_json_item(json, list, i);
        if (!item) break;
        uint32_t token = pc5_json_get(json, item, "path_thumbnail");
        if (!token) continue;
        const Pc5JsonToken *t = &json->tokens[token];
        if (t->type != PC5_JSON_STRING || t->end - t->start >= sizeof(url)) continue;
        /* Do not accept a valid URL prefix followed by an escaped NUL. */
        uint32_t k;
        for (k = t->start; k + 6 <= t->end; ++k)
            if (!memcmp(json->text + k, "\\u0000", 6)) break;
        if (k + 6 <= t->end || pc5_json_text(json, token, url, sizeof(url)) || !thumbnail(url, id)) continue;
        int duplicate = 0;
        for (int j = 0; j < out->shot_count; ++j)
            if (!strcmp(out->shots[j], url)) duplicate = 1;
        if (!duplicate) pc5_copy(out->shots[out->shot_count++], sizeof(url), url);
    }
}

static int read_page(const Pc5Json *json, const char *id, Pc5StorePage *out)
{
    uint32_t entry = pc5_json_get(json, 0, id);
    if (!entry) return -1;
    uint32_t success = pc5_json_get(json, entry, "success"), data = pc5_json_get(json, entry, "data");
    if (!success || !data || json->tokens[success].type != PC5_JSON_LITERAL ||
        json->text[json->tokens[success].start] != 't') return -1;
    uint32_t app = pc5_json_get(json, data, "steam_appid");
    if (!app || json->tokens[app].type != PC5_JSON_NUMBER ||
        json->tokens[app].end - json->tokens[app].start != strlen(id) ||
        memcmp(json->text + json->tokens[app].start, id, strlen(id))) return -1;

    display_text(json, pc5_json_get(json, data, "short_description"), out->description, sizeof(out->description), 0);
    display_text(json, pc5_json_get(json, data, "supported_languages"), out->languages, sizeof(out->languages), 1);
    uint32_t release = pc5_json_get(json, data, "release_date");
    if (release) display_text(json, pc5_json_get(json, release, "date"), out->release_date, sizeof(out->release_date), 0);
    uint32_t genres = pc5_json_get(json, data, "genres");
    size_t used = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        char name[sizeof(out->genres)];
        uint32_t item = pc5_json_item(json, genres, i);
        if (!item) break;
        display_text(json, pc5_json_get(json, item, "description"), name, sizeof(name), 0);
        size_t length = strlen(name);
        if (!length) continue;
        if (used + (used ? 2 : 0) + length >= sizeof(out->genres)) break;
        if (used) { out->genres[used++] = ','; out->genres[used++] = ' '; }
        memcpy(out->genres + used, name, length + 1);
        used += length;
    }
    uint32_t rating = pc5_json_get(json, data, "metacritic");
    if (rating) {
        double score = pc5_json_number(json, pc5_json_get(json, rating, "score"), 0);
        if (score >= 1 && score <= 100 && score == (int)score) out->metacritic = (int)score;
    }
    screenshots(json, pc5_json_get(json, data, "screenshots"), id, out);
    return out->description[0] || out->genres[0] || out->release_date[0] || out->languages[0] ||
           out->metacritic || out->shot_count ? 0 : -1;
}

int pc5_store_page_fetch(uint32_t appid, const char *locale, const Pc5Http *http, Pc5StorePage *out)
{
    Pc5Buf reply = { 0 };
    Pc5Json json;
    char url[200], id[16];
    int status = 0;

    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!appid || !http || !http->get ||
        pc5_format(id, sizeof(id), "%u", (unsigned)appid) ||
        pc5_format(url, sizeof(url), "https://store.steampowered.com/api/appdetails?appids=%s&l=%s"
                   "&filters=basic,genres,release_date,screenshots,metacritic", id, store_language(locale))) return -1;
    if (http->get(http->context, url, &reply, ANSWER_BYTES, &status) || status != 200 ||
        !reply.data || !reply.len || reply.len > ANSWER_BYTES) {
        pc5_buf_free(&reply);
        return -1;
    }
    if (pc5_json_take(&json, &reply, ANSWER_TOKENS)) return -1;
    int result = read_page(&json, id, out);
    pc5_json_free(&json);
    if (!result) out->appid = appid;
    return result;
}

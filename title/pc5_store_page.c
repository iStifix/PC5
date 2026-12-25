/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc5_store_page.h"
#include "pc5_json.h"
#include "pc5_native_io.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

enum { ANSWER_BYTES = 256 * 1024, ANSWER_TOKENS = 8192 };

static const char *const languages[][2] = {
        { "ar", "arabic" }, { "id", "indonesian" }, { "cs", "czech" }, { "da", "danish" },
        { "de", "german" }, { "es", "spanish" }, { "es-419", "latam" }, { "fr", "french" },
        { "fr-CA", "french" }, { "it", "italian" }, { "hu", "hungarian" }, { "nl", "dutch" },
        { "no", "norwegian" }, { "pl", "polish" }, { "pt-BR", "brazilian" }, { "pt-PT", "portuguese" },
        { "ro", "romanian" }, { "fi", "finnish" }, { "sv", "swedish" }, { "vi", "vietnamese" },
        { "tr", "turkish" }, { "el", "greek" }, { "ru", "russian" }, { "uk", "ukrainian" },
        { "ja", "japanese" }, { "ko", "koreana" }, { "zh-Hans", "schinese" }, { "zh-Hant", "tchinese" },
};

static const char *store_language(const char *locale)
{
    for (size_t i = 0; locale && i < sizeof(languages) / sizeof(languages[0]); ++i)
        if (!pc5_casecmp(locale, languages[i][0])) return languages[i][1];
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

/* Restrict both installed artwork hints and screenshots to known hosts. */
static const char *steam_asset(const char *url)
{
    static const char *const bases[] = {
        "https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/",
        "https://shared.fastly.steamstatic.com/store_item_assets/steam/apps/",
        "https://shared.cloudflare.steamstatic.com/store_item_assets/steam/apps/",
        "https://cdn.akamai.steamstatic.com/steam/apps/",
        "https://cdn.cloudflare.steamstatic.com/steam/apps/",
        "https://cdn.fastly.steamstatic.com/steam/apps/",
    };
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        size_t n = strlen(bases[i]);
        if (!strncmp(url, bases[i], n)) return url + n;
    }
    return NULL;
}

static uint32_t decimal_id(const char *s, size_t n)
{
    uint32_t value = 0;
    if (!n || n > 10 || s[0] == '0') return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned digit = (unsigned)(s[i] - '0');
        if (digit > 9 || value > (UINT32_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    return value;
}

static int asset_suffix(const char *s)
{
    if (!*s) return 1;
    if (strncmp(s, "?t=", 3)) return 0;
    size_t digits = strspn(s + 3, "0123456789");
    return digits && digits <= 20 && !s[3 + digits];
}

static uint32_t artwork_id(const char *url)
{
    static const char *const files[] = { "library_hero.jpg", "library_600x900_2x.jpg",
                                         "library_600x900.jpg", "header.jpg", "capsule_616x353.jpg" };
    const char *at = steam_asset(url);
    if (!at) return 0;
    const char *end = strchr(at, '/');
    if (!end) return 0;
    uint32_t id = decimal_id(at, (size_t)(end - at));
    at = end + 1;
    if (hex_digest(at) && at[40] == '/') at += 41;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        size_t n = strlen(files[i]);
        if (!strncmp(at, files[i], n) && asset_suffix(at + n)) return id;
    }
    return 0;
}

uint32_t pc5_store_artwork_appid(const char *root, const char *prefix)
{
    char path[PC5_PATH];
    Pc5Buf text = {0};
    uint32_t id = 0;
    if (!root || !prefix || !prefix[0] || !strcmp(prefix, "default") || !strcmp(prefix, ".") ||
        !strcmp(prefix, "..") || strpbrk(prefix, "/\\") ||
        pc5_format(path, sizeof(path), "%s/prefixes/%s/pc5/background.txt", root, prefix)) return 0;
    if (!pc5_read_file(path, &text, 4096) && text.len && !memchr(text.data, 0, text.len) &&
        !pc5_buf_terminate(&text)) {
        char *url = (char *)text.data, *line = strchr(url, '\n');
        if (line) {
            *line++ = 0;
            id = decimal_id(line, strcspn(line, "\r\n"));
        }
        url[strcspn(url, "\r")] = 0;
        uint32_t asset = artwork_id(url);
        if (asset) id = id && id != asset ? 0 : asset;
    }
    pc5_buf_free(&text);
    return id;
}

/* Match the whole authority and the requested app's screenshot directory.
 * Newer Steam uploads insert a content hash directory before the filename. */
static int thumbnail(const char *url, const char *id)
{
    const char *s = steam_asset(url);
    if (!s || strncmp(s, id, strlen(id)) || s[strlen(id)] != '/') return 0;
    s += strlen(id) + 1;
    if (hex_digest(s) && s[40] == '/') s += 41;
    if (strncmp(s, "ss_", 3) || !hex_digest(s + 3)) return 0;
    s += 43;
    if (strncmp(s, ".600x338.jpg", 12) && strncmp(s, ".600x337.jpg", 12)) return 0;
    return asset_suffix(s + 12);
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

/* Use the same word breaks as a PC5 profile slug, preserving digits,
 * non-ASCII letters and significant symbols. Never drop sequel, edition
 * or DLC words. Only a title is sent, never a folder path or executable. */
static int title_key(const char *name, char *key, size_t size)
{
    size_t n = 0;
    int gap = 0;
    if (!name || !name[0] || strpbrk(name, "/\\\r\n")) return -1;
    for (const char *s = name; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (!strncmp(s, "\xc2\xae", 2)) { ++s; continue; }
        if (!strncmp(s, "\xe2\x84\xa2", 3)) { s += 2; continue; }
        if (c <= ' ' || strchr(":-_.,()[]", c)) { gap = n > 0; continue; }
        if (n + gap + 1 >= size) return -1;
        if (gap) key[n++] = ' ';
        gap = 0;
        key[n++] = (char)pc5_lower(c);
    }
    key[n] = 0;
    return !n || !strcmp(key, "game") || !strcmp(key, "unknown") ||
           strspn(key, " 0123456789") == n ? -1 : 0;
}

static int get_json(const Pc5Http *http, const char *url, Pc5Json *json)
{
    Pc5Buf reply = {0};
    int status = 0;
    if (http->get(http->context, url, &reply, ANSWER_BYTES, &status) || status != 200 ||
        !reply.data || !reply.len || reply.len > ANSWER_BYTES) {
        pc5_buf_free(&reply);
        return -1;
    }
    return pc5_json_take(json, &reply, ANSWER_TOKENS);
}

uint32_t pc5_store_find_app(const char *title, const char *profile, const char *locale, const Pc5Http *http)
{
    char key[PC5_NAME], term[3 * PC5_NAME], url[3 * PC5_NAME + 128];
    static const char hex[] = "0123456789ABCDEF";
    Pc5Json json;
    size_t n = 0;
    uint32_t match = 0;
    if (!http || !http->get) return 0;
    if (title_key(title, key, sizeof(key))) {
        /* pc5_new_id may truncate its 47-byte base or add a collision
         * suffix. Never strip a number or interpret it as an app ID. */
        if (!profile || strlen(profile) >= 47 || strspn(profile, "abcdefghijklmnopqrstuvwxyz0123456789-") != strlen(profile) ||
            title_key(profile, key, sizeof(key))) return 0;
    }
    for (const unsigned char *s = (const unsigned char *)key; *s; ++s) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9')) {
            term[n++] = (char)*s;
        } else {
            term[n++] = '%';
            term[n++] = hex[*s >> 4];
            term[n++] = hex[*s & 15];
        }
    }
    term[n] = 0;
    if (pc5_format(url, sizeof(url), "https://store.steampowered.com/api/storesearch/?term=%s&cc=US&l=%s",
                   term, store_language(locale)) || get_json(http, url, &json)) return 0;
    uint32_t items = pc5_json_get(&json, 0, "items");
    for (uint32_t i = 0; items && i <= 64; ++i) {
        uint32_t item = pc5_json_item(&json, items, i);
        if (!item) break;
        if (i == 64) { match = 0; break; }
        uint32_t type = pc5_json_get(&json, item, "type"), name = pc5_json_get(&json, item, "name");
        uint32_t id = pc5_json_get(&json, item, "id");
        char raw[256], candidate[PC5_NAME];
        if (!type || !name || !id || json.tokens[type].type != PC5_JSON_STRING ||
            json.tokens[type].end - json.tokens[type].start != 3 ||
            memcmp(json.text + json.tokens[type].start, "app", 3) ||
            json.tokens[id].type != PC5_JSON_NUMBER || json.tokens[name].type != PC5_JSON_STRING ||
            json.tokens[name].end - json.tokens[name].start >= sizeof(raw) ||
            pc5_json_text(&json, name, raw, sizeof(raw)) || title_key(raw, candidate, sizeof(candidate)) ||
            strcmp(key, candidate)) continue;
        const Pc5JsonToken *t = &json.tokens[id];
        uint32_t value = decimal_id(json.text + t->start, t->end - t->start);
        if (!value || (match && value != match)) { match = 0; break; }
        match = value;
    }
    pc5_json_free(&json);
    return match;
}

/* A valid negative or incomplete catalogue reply is distinct from an
 * invalid response or a failed transport. Only the former gets a retry. */
static int read_page(const Pc5Json *json, const char *id, Pc5StorePage *out)
{
    uint32_t entry = pc5_json_get(json, 0, id);
    if (!entry) return -1;
    uint32_t success = pc5_json_get(json, entry, "success"), data = pc5_json_get(json, entry, "data");
    if (!success || json->tokens[success].type != PC5_JSON_LITERAL) return -1;
    if (json->text[json->tokens[success].start] == 'f') return 1;
    if (!data || json->text[json->tokens[success].start] != 't') return -1;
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
    return 0;
}

int pc5_store_page_fetch(uint32_t appid, const char *locale, const Pc5Http *http, Pc5StorePage *out)
{
    Pc5Json json;
    char url[200], id[16];
    Pc5StorePage extra = {0};

    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!appid || !http || !http->get || pc5_format(id, sizeof(id), "%u", (unsigned)appid)) return -1;
    for (int us = 0; us < 2; ++us) {
        if (pc5_format(url, sizeof(url), "https://store.steampowered.com/api/appdetails?appids=%s&l=%s"
                       "&filters=basic,genres,release_date,screenshots,metacritic%s", id, store_language(locale),
                       us ? "&cc=US" : "") || get_json(http, url, &json)) break;
        int result = read_page(&json, id, us ? &extra : out);
        pc5_json_free(&json);
        if (result < 0) break;
        if (!us && out->description[0] && out->languages[0] && out->genres[0] &&
            out->release_date[0] && out->shot_count >= 3) break;
    }
    if (!out->description[0]) pc5_copy(out->description, sizeof(out->description), extra.description);
    if (!out->genres[0]) pc5_copy(out->genres, sizeof(out->genres), extra.genres);
    if (!out->languages[0]) pc5_copy(out->languages, sizeof(out->languages), extra.languages);
    if (!out->release_date[0]) pc5_copy(out->release_date, sizeof(out->release_date), extra.release_date);
    if (!out->metacritic) out->metacritic = extra.metacritic;
    for (int i = 0; i < extra.shot_count && out->shot_count < PC5_STORE_SHOTS; ++i) {
        int j = 0;
        while (j < out->shot_count && strcmp(out->shots[j], extra.shots[i])) ++j;
        if (j == out->shot_count) pc5_copy(out->shots[out->shot_count++], sizeof(out->shots[0]), extra.shots[i]);
    }
    if (!out->description[0] && !out->genres[0] && !out->release_date[0] && !out->languages[0] &&
        !out->metacritic && !out->shot_count) return -1;
    out->appid = appid;
    pc5_copy(out->language, sizeof(out->language), store_language(locale));
    return 0;
}

/* Only roots supplied by the launcher and one existing, installed prefix
 * can own a cache. Never construct a pathname from a URL or decoded text. */
static const char *known_language(const char *name)
{
    if (!strcmp(name, "english")) return "english";
    for (size_t i = 0; i < sizeof(languages) / sizeof(languages[0]); ++i)
        if (!strcmp(name, languages[i][1])) return languages[i][1];
    return NULL;
}

static int cache_dir(const char *root, const char *prefix, int create, char dir[PC5_PATH])
{
    struct stat st;
    char path[PC5_PATH];
    if (!root || !root[0] || !prefix || !prefix[0] || strlen(prefix) >= PC5_ID ||
        !strcmp(prefix, "default") || !strcmp(prefix, ".") || !strcmp(prefix, "..") ||
        strpbrk(prefix, "/\\:\r\n") || pc5_join(path, sizeof(path), root, "prefixes") ||
        lstat(path, &st) || !S_ISDIR(st.st_mode) || pc5_join(dir, PC5_PATH, path, prefix) ||
        lstat(dir, &st) || !S_ISDIR(st.st_mode) || pc5_join(path, sizeof(path), dir, "system.reg") ||
        lstat(path, &st) || !S_ISREG(st.st_mode) || pc5_join(path, sizeof(path), dir, "pc5")) return -1;
    if (create && mkdir(path, 0700) && errno != EEXIST) return -1;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode) || pc5_join(dir, PC5_PATH, path, "store")) return -1;
    if (create && mkdir(dir, 0700) && errno != EEXIST) return -1;
    return lstat(dir, &st) || !S_ISDIR(st.st_mode) ? -1 : 0;
}

/* Fixed little-endian PC5 records, versioned separately from the game.
 * Metadata contains no pointers. A changed structure size is a miss.
 * A screenshot is identified by its Steam content ID, independent of
 * the CDN host and the timestamp in the query. */
typedef struct StoreRecord {
    char version[8];
    uint32_t appid, bytes;
    char key[40];
    uint8_t checksum[32];
} StoreRecord;
_Static_assert(sizeof(StoreRecord) == 88, "Store cache header layout");
_Static_assert(sizeof(Pc5StorePage) == 5504, "Store card layout");

static void record_checksum(const StoreRecord *record, const void *data, uint8_t out[32])
{
    Pc5Sha256 sha;
    pc5_sha256_init(&sha);
    pc5_sha256_update(&sha, record, offsetof(StoreRecord, checksum));
    pc5_sha256_update(&sha, data, record->bytes);
    pc5_sha256_final(&sha, out);
}

static int transfer(int fd, void *bytes, size_t count, int write_data)
{
    uint8_t *p = bytes;
    while (count) {
        ssize_t n = write_data ? pc5_fd_write(fd, p, count) : pc5_fd_read(fd, p, count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || (size_t)n > count) return -1;
        p += n;
        count -= (size_t)n;
    }
    return 0;
}

/* Serialize only publication. The art worker can write the same card
 * as the open library screen. Neither worker holds this across HTTPS,
 * checksumming or decoding. A reader sees one complete generation. */
static pthread_mutex_t publish_lock = PTHREAD_MUTEX_INITIALIZER;

/* Keep unknown files, links and subdirectories intact. Interrupted
 * publications have exactly one additional .part suffix. */
static int cache_filename(const char *name)
{
    char leaf[64];
    size_t n = strlen(name);
    if (n >= sizeof(leaf)) return 0;
    memcpy(leaf, name, n + 1);
    if (n > 5 && !strcmp(leaf + n - 5, ".part")) n -= 5;
    if (n <= 4 || memcmp(leaf + n - 4, ".bin", 4)) return 0;
    n -= 4;
    leaf[n] = 0;
    if (!strcmp(leaf, "last")) return 1;
    if (!strncmp(leaf, "card-", 5)) return known_language(leaf + 5) != NULL;
    if (n < 6 || strncmp(leaf, "shot-", 5) || leaf[n - 2] != '-' ||
        leaf[n - 1] < '0' || leaf[n - 1] >= '0' + PC5_STORE_SHOTS) return 0;
    if (n == 6) return 1;
    leaf[n - 2] = 0;
    return known_language(leaf + 5) != NULL;
}

static void remove_regular(const char *dir, const char *name)
{
    char path[PC5_PATH];
    struct stat st;
    if (!pc5_join(path, sizeof(path), dir, name) && !lstat(path, &st) && S_ISREG(st.st_mode))
        pc5_path_unlink(path);
}

void pc5_store_cache_delete(const char *notes)
{
    char dir[PC5_PATH];
    struct stat st;
    if (!notes || lstat(notes, &st) || !S_ISDIR(st.st_mode) || pthread_mutex_lock(&publish_lock)) return;
    remove_regular(notes, "details.txt");
    remove_regular(notes, "details.txt.part");
    remove_regular(notes, "logo.png");
    remove_regular(notes, "logo.png.part");
    if (!pc5_join(dir, sizeof(dir), notes, "store") && !lstat(dir, &st) && S_ISDIR(st.st_mode)) {
        DIR *folder = opendir(dir);
        if (folder) {
            struct dirent *entry;
            while ((entry = readdir(folder)))
                if (cache_filename(entry->d_name)) remove_regular(dir, entry->d_name);
            closedir(folder);
            rmdir(dir); /* succeeds only for an empty cache */
        }
    }
    pthread_mutex_unlock(&publish_lock);
}

static int write_record(const char *path, const char *version, uint32_t appid, const char key[40],
                        void *data, size_t size)
{
    char part[PC5_PATH + 8];
    struct stat st;
    StoreRecord record = {.appid = appid, .bytes = (uint32_t)size};
    if (!size || size > PC5_STORE_SHOT_BYTES || pc5_format(part, sizeof(part), "%s.part", path)) return -1;
    memcpy(record.version, version, 8);
    memcpy(record.key, key, sizeof(record.key));
    record_checksum(&record, data, record.checksum);
    if (pthread_mutex_lock(&publish_lock)) return -1;
    int rc = -1;
    if (!lstat(part, &st) && (!S_ISREG(st.st_mode) || pc5_path_unlink(part))) goto done;
    int fd = pc5_fd_open(part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) goto done;
    int failed = transfer(fd, &record, sizeof(record), 1) || transfer(fd, data, size, 1) || pc5_fd_sync(fd);
    if (pc5_fd_close(fd) || failed || rename(part, path)) pc5_path_unlink(part);
    else rc = 0;
done:
    pthread_mutex_unlock(&publish_lock);
    return rc;
}

static int read_record(const char *path, const char *version, uint32_t appid, const char key[40],
                       void *fixed, size_t fixed_size, Pc5Buf *image)
{
    struct stat st;
    StoreRecord record;
    uint8_t sum[32];
    if (lstat(path, &st) || !S_ISREG(st.st_mode)) return -1;
    int fd = pc5_fd_open(path, O_RDONLY | O_NOFOLLOW, 0);
    if (fd < 0) return -1;
    int rc = -1;
    if (pc5_fd_stat(fd, &st) || !S_ISREG(st.st_mode) || transfer(fd, &record, sizeof(record), 0) ||
        memcmp(record.version, version, 8) || !record.appid || (appid && record.appid != appid) ||
        !record.bytes || record.bytes > PC5_STORE_SHOT_BYTES ||
        (uint64_t)st.st_size != sizeof(record) + record.bytes) goto done;
    if (memcmp(record.key, key, sizeof(record.key))) {
        rc = 1; /* a different image occupies this shared slot */
        goto done;
    }
    if (image) {
        if (pc5_buf_reserve(image, record.bytes)) goto done;
        fixed = image->data;
    } else if (record.bytes != fixed_size) goto done;
    if (transfer(fd, fixed, record.bytes, 0)) goto done;
    record_checksum(&record, fixed, sum);
    if (memcmp(sum, record.checksum, sizeof(sum))) goto done;
    if (image) image->len = record.bytes;
    rc = 0;
done:
    pc5_fd_close(fd);
    return rc;
}

static int valid_card(const Pc5StorePage *card, const char *language, uint32_t appid)
{
    char id[16];
    if (!card->appid || (appid && card->appid != appid) ||
        pc5_format(id, sizeof(id), "%u", (unsigned)card->appid) ||
        !memchr(card->language, 0, sizeof(card->language)) || strcmp(language, card->language) ||
        !memchr(card->description, 0, sizeof(card->description)) || !memchr(card->genres, 0, sizeof(card->genres)) ||
        !memchr(card->release_date, 0, sizeof(card->release_date)) || !memchr(card->languages, 0, sizeof(card->languages)) ||
        card->metacritic < 0 || card->metacritic > 100 || card->shot_count < 0 || card->shot_count > PC5_STORE_SHOTS)
        return 0;
    for (int i = 0; i < card->shot_count; ++i)
        if (!memchr(card->shots[i], 0, sizeof(card->shots[i])) || !thumbnail(card->shots[i], id)) return 0;
    return card->description[0] || card->genres[0] || card->release_date[0] ||
           card->languages[0] || card->shot_count || card->metacritic;
}

static int load_card(const char *dir, const char *language, uint32_t appid, Pc5StorePage *card)
{
    char path[PC5_PATH], key[40] = {0};
    pc5_copy(key, sizeof(key), language);
    return pc5_format(path, sizeof(path), "%s/card-%s.bin", dir, language) ||
           read_record(path, "PC5CARD1", appid, key, card, sizeof(*card), NULL) ||
           !valid_card(card, language, appid) ? -1 : 0;
}

static int other_card(const char *dir, const char *wanted, uint32_t appid, Pc5StorePage *card)
{
    char path[PC5_PATH], last[20], key[40] = {0};
    const char *name;
    if (!pc5_join(path, sizeof(path), dir, "last.bin") &&
        !read_record(path, "PC5LAST1", appid, key, last, sizeof(last), NULL) &&
        memchr(last, 0, sizeof(last)) && (name = known_language(last)) &&
        strcmp(name, wanted) && !load_card(dir, name, appid, card)) return 0;
    /* Recover even when an interruption lost the optional last-language
     * index. The bounded list comes entirely from the built-in locale map. */
    for (size_t i = 0; i <= sizeof(languages) / sizeof(languages[0]); ++i) {
        name = i ? languages[i - 1][1] : "english";
        if (strcmp(name, wanted) && !load_card(dir, name, appid, card)) return 0;
    }
    return -1;
}

static void save_card(const char *root, const char *prefix, Pc5StorePage *card)
{
    char dir[PC5_PATH], path[PC5_PATH], key[40] = {0};
    const char *language = known_language(card->language);
    if (!language || !valid_card(card, language, card->appid) || cache_dir(root, prefix, 1, dir) ||
        pc5_format(path, sizeof(path), "%s/card-%s.bin", dir, language)) return;
    pc5_copy(key, sizeof(key), language);
    if (write_record(path, "PC5CARD1", card->appid, key, card, sizeof(*card))) return;
    memset(key, 0, sizeof(key));
    if (!pc5_join(path, sizeof(path), dir, "last.bin"))
        write_record(path, "PC5LAST1", card->appid, key, card->language, sizeof(card->language));
}

int pc5_store_page_cached(const char *root, const char *prefix, uint32_t appid, const char *title,
                          const char *profile, const char *locale, const Pc5Http *http, Pc5StorePage *out)
{
    char dir[PC5_PATH];
    const char *language = store_language(locale);
    int fallback = 0;
    if (!out) return -1;
    if (!cache_dir(root, prefix, 0, dir)) {
        if (!load_card(dir, language, appid, out)) return 0;
        if (!other_card(dir, language, appid, out)) {
            fallback = 1;
            appid = out->appid;
        }
    }
    if (http && http->get) {
        Pc5StorePage fresh;
        if (!appid) appid = pc5_store_find_app(title, profile, locale, http);
        if (appid && !pc5_store_page_fetch(appid, locale, http, &fresh)) {
            save_card(root, prefix, &fresh);
            *out = fresh;
            return 0;
        }
    }
    if (fallback) return 1;
    memset(out, 0, sizeof(*out));
    return -1;
}

static int jpeg(const Pc5Buf *bytes)
{
    return bytes->data && bytes->len >= 8 && bytes->len <= PC5_STORE_SHOT_BYTES &&
           bytes->data[0] == 0xff && bytes->data[1] == 0xd8 &&
           bytes->data[bytes->len - 2] == 0xff && bytes->data[bytes->len - 1] == 0xd9;
}

int pc5_store_shot_cached(const char *root, const char *prefix, const Pc5StorePage *page, int index,
                          const Pc5Http *http, int *offline, Pc5StoreDecode decode, Pc5Image *out)
{
    char dir[PC5_PATH], path[PC5_PATH], key[40], id[16];
    Pc5Buf bytes = {0};
    int localized = 0, rc = -1;
    if (!out || !page || !decode || index < 0 || index >= PC5_STORE_SHOTS || index >= page->shot_count ||
        !page->appid || pc5_format(id, sizeof(id), "%u", (unsigned)page->appid) ||
        !memchr(page->language, 0, sizeof(page->language))) return -1;
    const char *language = known_language(page->language);
    const char *url = page->shots[index];
    if (!language || !memchr(url, 0, sizeof(page->shots[index])) || !thumbnail(url, id)) return -1;
    memcpy(key, strrchr(url, '/') + 4, sizeof(key)); /* validated /ss_<40 hex digits> */
    if (!cache_dir(root, prefix, 0, dir)) {
        /* The first set is shared across translations. A locale with
         * different media must not overwrite an already cached picture. */
        for (int variant = 0; variant < 2; ++variant) {
            if (pc5_format(path, sizeof(path), "%s/shot-%s%s%d.bin", dir,
                           variant ? language : "", variant ? "-" : "", index)) goto done;
            int result = read_record(path, "PC5JPEG1", page->appid, key, NULL, 0, &bytes);
            if (!variant && result == 1) localized = 1;
            if (!result && jpeg(&bytes) && !decode(bytes.data, bytes.len, out)) {
                rc = 0;
                goto done;
            }
        }
    }
    if (!http || !http->get || (offline && *offline)) goto done;
    bytes.len = 0;
    int status = 0;
    if (http->get(http->context, url, &bytes, PC5_STORE_SHOT_BYTES, &status)) {
        if (offline && !status) *offline = 1;
        goto done;
    }
    if (status != 200 || !jpeg(&bytes) || decode(bytes.data, bytes.len, out)) goto done;
    rc = 0;
    if (!cache_dir(root, prefix, 1, dir) &&
        !pc5_format(path, sizeof(path), "%s/shot-%s%s%d.bin", dir,
                    localized ? language : "", localized ? "-" : "", index))
        write_record(path, "PC5JPEG1", page->appid, key, bytes.data, bytes.len);
done:
    pc5_buf_free(&bytes);
    return rc;
}

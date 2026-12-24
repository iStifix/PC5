/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PC5: the account's Steam library, and a Steam game's download or update on a thread of its own
 * (pc5_steam_store.h): its depots planned, their keys and manifest codes, the manifests merged (a
 * later depot's file over an earlier one's), the files' chunks fetched several at once and written in
 * place with a journal (a download cut short goes on, with the plan kept from its start), then the game's
 * record, its steam_appid.txt and launch options; an update downloads the files whose content changed
 * into a staging folder, then moves them over the game's. After Playden's src/steam (depot_installer, steam_install_runner;
 * https://github.com/leolobato/playden-ps5, GPL 3.0 or later, Copyright Playden contributors),
 * written again in C for PC5. */
#include "pc5_net.h"
#include "pc5_native_io.h"
#include "pc5_steam_base.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define META ".pc5-steam"

/* ---- the library --------------------------------------------------------------------------- */

static int by_name(const void *a, const void *b)
{
    return pc5_casecmp(((const Pc5SteamGame *)a)->name, ((const Pc5SteamGame *)b)->name);
}

void pc5_steam_library_free(Pc5SteamLibrary *library)
{
    pc5_free(library->games);
    memset(library, 0, sizeof(*library));
}

static int library_path(char *out, size_t size)
{
    return pc5_format(out, size, "%s/pc5/steam/library.txt", steam_root);
}

int pc5_steam_library_cached(Pc5SteamLibrary *library)
{
    char path[PC5_PATH];
    Pc5Buf buf = { 0 };
    memset(library, 0, sizeof(*library));
    if (library_path(path, sizeof(path)) || pc5_read_file(path, &buf, 8u << 20) || pc5_buf_terminate(&buf)) {
        pc5_buf_free(&buf);
        return 0;
    }
    int lines = 1;
    for (size_t i = 0; i < buf.len; i++) lines += buf.data[i] == '\n';
    if (!(library->games = pc5_alloc(sizeof(Pc5SteamGame) * (size_t)lines))) {
        pc5_buf_free(&buf);
        return -1;
    }
    for (char *line = (char *)buf.data; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end++ = 0;
        char *tab = strchr(line, '\t');
        if (tab) {
            *tab = 0;
            Pc5SteamGame *g = &library->games[library->count];
            g->appid = (uint32_t)strtoul(line, NULL, 10);
            pc5_copy(g->name, sizeof(g->name), tab + 1);
            if (g->appid) library->count++;
        }
        line = end;
    }
    pc5_buf_free(&buf);
    return 0;
}

static int by_appid(const void *a, const void *b)
{
    uint32_t x = ((const Pc5SteamGame *)a)->appid, y = ((const Pc5SteamGame *)b)->appid;
    return (x > y) - (x < y);
}

static int by_number(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void clean_game_name(char *s)
{
    for (; *s; ++s) if ((unsigned char)*s < 0x20) *s = ' ';
}

enum { STORE_BATCH = 50 };
typedef struct StoreBatch {
    const uint32_t *ids;
    int count, answers;
    Pc5SteamGame games[STORE_BATCH];
} StoreBatch;

/* StoreBrowse returns StoreItem objects in arbitrary order. Only accept
 * successful game records whose ID came from this account's packages. */
static int store_games(void *context, const uint8_t *body, size_t size)
{
    StoreBatch *batch = context;
    PbReader r;
    PbField f;
    pb_reader(&r, body, size);
    while (pb_next(&r, &f) > 0) {
        if (f.field != 1 || f.wire != 2) continue;
        PbReader item;
        PbField field;
        uint64_t kind = UINT64_MAX, type = 0, id = 0, app = 0, success = 0;
        const uint8_t *name = NULL;
        size_t length = 0;
        int rc;
        pb_reader(&item, f.data, f.size);
        while ((rc = pb_next(&item, &field)) > 0) {
            if (field.wire == 2 && field.field == 6) { name = field.data; length = field.size; }
            if (field.wire != 0) continue;
            if (field.field == 1) kind = field.value;
            else if (field.field == 2) id = field.value;
            else if (field.field == 3) success = field.value;
            else if (field.field == 9) app = field.value;
            else if (field.field == 10) type = field.value;
        }
        if (rc < 0 || kind != 0 || (app && id && app != id)) continue;
        if (!app) app = id;
        for (int i = 0; i < batch->count; ++i) {
            if (batch->ids[i] != app) continue;
            batch->answers++;
            if (type != 0 || success != 1 || !name || !length || length >= PC5_NAME || memchr(name, 0, length)) break;
            Pc5SteamGame *game = &batch->games[i];
            game->appid = (uint32_t)app;
            memcpy(game->name, name, length);
            game->name[length] = 0;
            clean_game_name(game->name);
            break;
        }
    }
    return 1;
}

static int lookup_games(Cm *cm, StoreBatch *batch)
{
    Pc5Buf request = { 0 }, context = { 0 }, item = { 0 };
    int result = -1, eresult = 0;
    for (int i = 0; i < batch->count; ++i) {
        item.len = 0;
        if (pb_varint(&item, 1, batch->ids[i]) || pb_bytes(&request, 1, item.data, item.len)) goto out;
    }
    /* StoreBrowse rejects a language-only context. Use the account's
     * region from this connection, falling back to Steam's network region. */
    const char *country = cm_store_country(cm);
    if (!country[0]) {
        steam_say("PC5 Steam catalog: no country in logon response");
        goto out;
    }
    if (pb_string(&context, 1, "english") || pb_string(&context, 3, country) ||
        pb_bytes(&request, 2, context.data, context.len)) goto out;
    if (!cm_job(cm, EMSG_SERVICE_CALL, "StoreBrowse.GetItems#1", &request, store_games, batch, &eresult, 15000) &&
        eresult == 1 && batch->answers) result = 0;
    else steam_say("PC5 Steam catalog: store result=%d requested=%d returned=%d", eresult, batch->count, batch->answers);
out:
    pc5_buf_free(&item);
    pc5_buf_free(&context);
    pc5_buf_free(&request);
    return result;
}

static int include_licensed_games(Cm *cm, Pc5SteamLibrary *library)
{
    char error[PC5_ERROR] = "";
    uint32_t *apps = NULL;
    int count = 0;
    if (steam_library_appids(cm, &apps, &count, error, sizeof(error))) {
        steam_say("PC5 Steam catalog: licensed package lookup failed");
        return -1;
    }
    qsort(apps, (size_t)count, sizeof(*apps), by_number);
    int missing = 0, at = 0;
    for (int i = 0; i < count; ++i) {
        uint32_t id = apps[i];
        if (!id || (i && apps[i - 1] == id)) continue;
        while (at < library->count && library->games[at].appid < id) ++at;
        if (at == library->count || library->games[at].appid != id) apps[missing++] = id;
    }
    int result = 0;
    if (missing) {
        StoreBatch *batch = pc5_alloc(sizeof(*batch));
        int capacity = library->count;
        if (!batch) result = -1;
        for (int i = 0; !result && i < missing; i += STORE_BATCH) {
            memset(batch, 0, sizeof(*batch));
            batch->ids = apps + i;
            batch->count = missing - i < STORE_BATCH ? missing - i : STORE_BATCH;
            if (lookup_games(cm, batch)) { result = -1; break; }
            for (int k = 0; k < batch->count; ++k) {
                if (!batch->games[k].appid) continue;
                if (library->count >= capacity) {
                    capacity += capacity / 2 + STORE_BATCH;
                    Pc5SteamGame *grown = pc5_realloc(library->games, (size_t)capacity * sizeof(*grown));
                    if (!grown) { result = -1; break; }
                    library->games = grown;
                }
                library->games[library->count++] = batch->games[k];
            }
        }
        pc5_free(batch);
    }
    pc5_free(apps);
    return result;
}

int pc5_steam_library_load(Pc5SteamLibrary *library, char *error, size_t size, int *signed_out)
{
    char token[4200], url[4600], encoded[4400];
    Pc5Buf buf = { 0 }, list = { 0 };
    Pc5Json json = { 0 };
    int status = 0, result = -1;
    memset(library, 0, sizeof(*library));
    Cm *cm = steam_connect(NULL, error, size, signed_out);
    if (!cm) return -1;
    uint64_t steamid = cm_steamid(cm);
    int r = steam_access_token(cm, token, sizeof(token), error, size);
    if (r) goto out;
    size_t at = 0;
    for (const char *p = token; *p && at + 4 < sizeof(encoded); p++) {
        int plain = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '.' ||
                    *p == '_' || *p == '~';
        at += (size_t)(plain ? snprintf(encoded + at, 2, "%c", *p) : snprintf(encoded + at, 4, "%%%02X", (unsigned char)*p));
    }
    encoded[at] = 0;
    snprintf(url, sizeof(url),
             "https://api.steampowered.com/IPlayerService/GetOwnedGames/v1/?access_token=%s&steamid=%llu&include_appinfo=true"
             "&include_played_free_games=true&include_free_sub=true&skip_unvetted_apps=false&format=json",
             encoded, (unsigned long long)steamid);
    memset(token, 0, sizeof(token));
    memset(encoded, 0, sizeof(encoded));
    int failed = steam_net.get(steam_net.context, url, &buf, 16u << 20, &status);
    memset(url, 0, sizeof(url));
    if (failed || status != 200 || pc5_buf_terminate(&buf) || pc5_json_parse(&json, (char *)buf.data, buf.len, 2000000)) {
        snprintf(error, size, "Steam didn't list the account's games (%d). Try again later.", status);
        goto out;
    }
    uint32_t response = pc5_json_get(&json, 0, "response");
    uint32_t games = response ? pc5_json_get(&json, response, "games") : 0;
    if (!response || (games && json.tokens[games].type != PC5_JSON_ARRAY)) {
        snprintf(error, size, "Steam didn't list the account's games (%d). Try again later.", status);
        goto out;
    }
    uint32_t n = games ? json.tokens[games].children : 0;
    if (!(library->games = pc5_alloc(sizeof(Pc5SteamGame) * (size_t)(n + 1)))) goto out;
    /* Walk the parsed array once. Re-indexing from zero for every item
     * makes accounts with thousands of titles need quadratic work. */
    for (uint32_t g = games + 1; n && g < json.tokens[games].next; g = json.tokens[g].next) {
        Pc5SteamGame *game = &library->games[library->count];
        double id = pc5_json_number(&json, pc5_json_get(&json, g, "appid"), 0);
        if (!(id >= 1 && id <= UINT32_MAX) || id != (uint32_t)id) continue;
        game->appid = (uint32_t)id;
        uint32_t name = pc5_json_get(&json, g, "name");
        if (!game->appid || !name || pc5_json_text(&json, name, game->name, sizeof(game->name))) continue;
        if (!game->name[0]) continue;
        clean_game_name(game->name);
        library->count++;
    }
    pc5_json_free(&json);
    pc5_buf_free(&buf);
    qsort(library->games, (size_t)library->count, sizeof(Pc5SteamGame), by_appid);
    int unique = 0;
    for (int i = 0; i < library->count; ++i)
        if (!i || library->games[i].appid != library->games[i - 1].appid)
            library->games[unique++] = library->games[i];
    library->count = unique;
    int partial = include_licensed_games(cm, library);
    if (partial && !library->count) {
        snprintf(error, size, "Steam didn't list the account's games (%d). Try again later.", status);
        goto out;
    }
    qsort(library->games, (size_t)library->count, sizeof(Pc5SteamGame), by_name);
    for (int i = 0; i < library->count; i++)
        if (pc5_buf_printf(&list, "%u\t%s\n", library->games[i].appid, library->games[i].name)) goto out;
    char path[PC5_PATH];
    if (!partial && !library_path(path, sizeof(path)))
        steam_write_whole(path, list.data ? list.data : (const uint8_t *)"", list.len);
    steam_say("PC5 Steam library games=%d package_games=%d partial=%d", library->count, library->count - unique, !!partial);
    result = 0;
out:
    cm_close(cm);
    if (result) pc5_steam_library_free(library);
    pc5_buf_free(&buf);
    pc5_buf_free(&list);
    pc5_json_free(&json);
    return result;
}

/* ---- an installed game's record ------------------------------------------------------------- */

/* key's value in a file of "key<tab>value" lines (a record, a kept plan), "" when there is none. */
static void file_value(const char *path, const char *key, char *out, size_t size)
{
    char want[40];
    Pc5Buf buf = { 0 };
    out[0] = 0;
    if (pc5_read_file(path, &buf, 1 << 20) || pc5_buf_terminate(&buf)) {
        pc5_buf_free(&buf);
        return;
    }
    snprintf(want, sizeof(want), "%s\t", key);
    for (char *line = (char *)buf.data; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end++ = 0;
        if (!strncmp(line, want, strlen(want))) {
            pc5_copy(out, size, line + strlen(want));
            break;
        }
        line = end;
    }
    pc5_buf_free(&buf);
}

static void record_value(const char *dir, const char *key, char *out, size_t size)
{
    char path[PC5_PATH];
    out[0] = 0;
    if (!pc5_format(path, sizeof(path), "%s/" META "/record.txt", dir)) file_value(path, key, out, size);
}

uint32_t pc5_steam_installed_app(const char *game_dir)
{
    char value[32];
    record_value(game_dir, "app", value, sizeof(value));
    return (uint32_t)strtoul(value, NULL, 10);
}

int pc5_steam_download_ready(const char *install_dir, uint32_t appid, char *out, size_t size)
{
    DIR *dir = opendir(install_dir);
    if (!dir) return 0;
    struct dirent *entry;
    int found = 0;
    while (!found && (entry = readdir(dir))) {
        char path[PC5_PATH], journal[PC5_PATH];
        if (entry->d_name[0] == '.' || pc5_join(path, sizeof(path), install_dir, entry->d_name) ||
            pc5_format(journal, sizeof(journal), "%s/" META "/journal.txt", path) || pc5_exists(journal)) continue;
        if (appid && pc5_steam_installed_app(path) == appid && !pc5_format(out, size, "%s", path)) found = 1;
    }
    closedir(dir);
    return found;
}

int pc5_steam_launch_option(const char *game_dir, char *path, size_t path_size, char *arguments, size_t arguments_size,
                            char *working, size_t working_size)
{
    if (!pc5_steam_installed_app(game_dir)) return -1;
    record_value(game_dir, "executable", path, path_size);
    record_value(game_dir, "arguments", arguments, arguments_size);
    record_value(game_dir, "working", working, working_size);
    return path[0] ? 0 : -1;
}

/* ---- a job ---------------------------------------------------------------------------------- */

struct Pc5SteamJob {
    pthread_t thread;
    int started;
    pthread_mutex_t lock;
    volatile int cancel;
    int update;
    uint32_t appid;
    char name[PC5_NAME], language[24], install_dir[PC5_PATH], folder[PC5_PATH];
    Pc5SteamPhase phase;
    uint64_t done, total, game_size;
    uint32_t files_done, files;
    uint32_t depots_done, depots, entries_done, entries;
    int signed_out;
    char error[PC5_ERROR];
};

static void fail(Pc5SteamJob *job, const char *error)
{
    pthread_mutex_lock(&job->lock);
    if (!job->error[0]) pc5_copy(job->error, sizeof(job->error), error);
    job->phase = job->cancel ? PC5_STEAM_CANCELLED : PC5_STEAM_FAILED;
    pthread_mutex_unlock(&job->lock);
}

static void set_phase(Pc5SteamJob *job, Pc5SteamPhase phase)
{
    pthread_mutex_lock(&job->lock);
    job->phase = phase;
    pthread_mutex_unlock(&job->lock);
}

static void folder_name(const char *text, char *out, size_t size)
{
    size_t at = 0;
    for (const char *p = text; *p && at + 1 < size; p++) {
        unsigned char c = (unsigned char)*p;
        out[at++] = (c < 0x20 || strchr(":*?\"<>|/\\", c)) ? ' ' : (char)c;
    }
    out[at] = 0;
    while (at && (out[at - 1] == ' ' || out[at - 1] == '.')) out[--at] = 0;
    if (!out[0]) pc5_copy(out, size, "Steam game");
}

static void depot_progress(Pc5SteamJob *job, int done, int depots)
{
    pthread_mutex_lock(&job->lock);
    job->depots_done = (uint32_t)done;
    job->depots = (uint32_t)depots;
    pthread_mutex_unlock(&job->lock);
}

/* One pass through the manifest for merging, one for checking installed files on
 * updates, one for the fetch queue. Keep the UI lock out of the inner loops. */
static void entry_progress(Pc5SteamJob *job, uint32_t count, uint32_t pass, uint32_t at)
{
    if (at != count && (at & 255)) return;
    pthread_mutex_lock(&job->lock);
    job->entries = count * (job->update ? 3u : 2u);
    job->entries_done = pass * count + at;
    pthread_mutex_unlock(&job->lock);
}

/* At most 2/3 full. An index stores a one-based file number or byte offset. */
static size_t index_capacity(size_t count)
{
    size_t n = 8;
    while (n < count + count / 2 + 1) n *= 2;
    return n;
}

/* Preserve manifest order and chunk indexes. The last file wins, and two
 * directory records retain the first spelling. Compare paths on collisions. */
static int merge(Pc5SteamJob *job, SteamManifest *m, char *error, size_t size)
{
    uint64_t game_size = 0;
    size_t capacity = index_capacity(m->file_count);
    uint32_t *index = pc5_alloc(capacity * sizeof(*index));
    if (!index) { snprintf(error, size, "Out of memory."); return -1; }
    for (uint32_t i = 0; i < m->file_count; i++) {
        SteamFile *file = &m->files[i];
        entry_progress(job, m->file_count, 0, i);
        if (job->cancel) break;
        if (!file->path) continue;
        uint32_t hash = 2166136261u;
        for (const unsigned char *p = (const unsigned char *)file->path; *p; ++p)
            hash = (hash ^ (unsigned)tolower(*p)) * 16777619u;
        size_t slot = hash & (capacity - 1);
        while (index[slot]) {
            SteamFile *prev = &m->files[index[slot] - 1];
            if (!strcasecmp(prev->path, file->path)) {
                SteamFile *drop = prev->directory && file->directory ? file : prev;
                if (!drop->directory) game_size -= drop->size;
                pc5_free(drop->path);
                drop->path = NULL;
                break;
            }
            slot = (slot + 1) & (capacity - 1);
        }
        if (file->path) {
            index[slot] = i + 1;
            if (!file->directory) game_size += file->size;
        }
    }
    pc5_free(index);
    if (job->cancel) { snprintf(error, size, "Stopped."); return -1; }
    pthread_mutex_lock(&job->lock);
    job->game_size = game_size;
    pthread_mutex_unlock(&job->lock);
    entry_progress(job, m->file_count, 0, m->file_count);
    return 0;
}

typedef struct Plan {
    SteamApp app;
    SteamManifest manifest;
    uint8_t keys[STEAM_DEPOTS][32];
    SteamServer servers[STEAM_SERVERS];
    int server_count;
} Plan;

/* ---- the plan kept, for a download that goes on ------------------------------------------------
 *
 * What Steam said of the build stays beside the journal until the game is whole: plan.txt (the
 * record's lines) and lists/<depot>_<gid>.zip (each manifest as a server gave it; the depots' keys
 * are never kept). A download that goes on reads them, and asks Steam only for the keys and the
 * servers; it finishes the build it began, whatever has come out since. */

/* What a record and a kept plan say of the build: 0, or -1. */
static int plan_text(Pc5Buf *buf, const Plan *plan)
{
    const SteamLaunch *l = plan->app.launch_count ? &plan->app.launches[0] : NULL;
    int failed = pc5_buf_printf(buf, "app\t%u\nname\t%s\nlanguage\t%s\nbranch\tpublic\n", plan->app.appid, plan->app.name,
                                plan->app.language);
    if (!failed) failed = pc5_buf_puts(buf, "depots\t");
    for (int i = 0; i < plan->app.depot_count && !failed; i++)
        failed = pc5_buf_printf(buf, "%s%u:%llu:%u", i ? "," : "", plan->app.depots[i].id,
                                (unsigned long long)plan->app.depots[i].gid, plan->app.depots[i].app);
    if (!failed && l)
        failed = pc5_buf_printf(buf, "\nexecutable\t%s\narguments\t%s\nworking\t%s", l->executable, l->arguments, l->working);
    if (!failed) failed = pc5_buf_puts(buf, "\n");
    return failed ? -1 : 0;
}

/* Where the job keeps its plan: the game's .pc5-steam, an update's in its own folder there. */
static int kept_dir(const Pc5SteamJob *job, char *out, size_t size)
{
    return !job->folder[0] || pc5_format(out, size, "%s/" META "%s", job->folder, job->update ? "/update" : "") ? -1 : 0;
}

static int list_path(char *out, size_t size, const char *kept, uint32_t depot, uint64_t gid)
{
    return pc5_format(out, size, "%s/lists/%u_%llu.zip", kept, depot, (unsigned long long)gid);
}

static void kept_save(const char *kept, const Plan *plan)
{
    char path[PC5_PATH];
    Pc5Buf buf = { 0 };
    if (!plan_text(&buf, plan) && !pc5_format(path, sizeof(path), "%s/plan.txt", kept))
        steam_write_whole(path, buf.data, buf.len);   /* not kept: Steam is asked again */
    pc5_buf_free(&buf);
}

static void kept_drop(const char *kept)
{
    char lists[PC5_PATH], path[PC5_PATH];
    DIR *d;
    struct dirent *e;
    if (!pc5_format(path, sizeof(path), "%s/plan.txt", kept)) pc5_path_unlink(path);   /* first: it vouches for the lists */
    if (!pc5_format(lists, sizeof(lists), "%s/lists", kept) && (d = opendir(lists))) {
        while ((e = readdir(d)))
            if (e->d_name[0] != '.' && !pc5_format(path, sizeof(path), "%s/%s", lists, e->d_name)) pc5_path_unlink(path);
        closedir(d);
        rmdir(lists);
    }
    rmdir(kept);   /* when nothing else is in it */
}

/* After a plan that couldn't be made: what was half kept goes, and a new game's folder if empty. */
static void kept_unfinished(const Pc5SteamJob *job)
{
    char kept[PC5_PATH], path[PC5_PATH];
    if (kept_dir(job, kept, sizeof(kept)) || pc5_format(path, sizeof(path), "%s/plan.txt", kept) || pc5_exists(path)) return;
    kept_drop(kept);
    if (!job->update) rmdir(job->folder);
}

/* The folder in install_dir with a kept plan of appid's, into folder: 0, or -1. */
static int kept_find(const char *install_dir, uint32_t appid, char *folder, size_t size)
{
    DIR *d = opendir(install_dir);
    struct dirent *e;
    int result = -1;
    while (d && result && (e = readdir(d))) {
        char path[PC5_PATH], value[32];
        if (e->d_name[0] == '.' || pc5_format(path, sizeof(path), "%s/%s/" META "/plan.txt", install_dir, e->d_name)) continue;
        file_value(path, "app", value, sizeof(value));
        if ((uint32_t)strtoul(value, NULL, 10) == appid && !pc5_format(folder, size, "%s/%s", install_dir, e->d_name))
            result = 0;
    }
    if (d) closedir(d);
    return result;
}

static void set_folder(Pc5SteamJob *job, const char *folder)
{
    pthread_mutex_lock(&job->lock);
    pc5_copy(job->folder, sizeof(job->folder), folder);
    pthread_mutex_unlock(&job->lock);
}

/* What the newest build is: the app's depots, their keys, the manifests merged; kept as it comes. */
static int plan_make(Pc5SteamJob *job, Cm *cm, Plan *plan, char *error, size_t size)
{
    char kept[PC5_PATH] = "", path[PC5_PATH], name[PC5_NAME];
    memset(plan, 0, sizeof(*plan));
    if (steam_app_plan(cm, job->appid, job->language, &plan->app, error, size)) return -1;
    int count = steam_servers(plan->servers, STEAM_SERVERS, error, size);
    if (count <= 0) return -1;
    plan->server_count = count;
    if (!job->update) {
        folder_name(plan->app.installdir, name, sizeof(name));
        set_folder(job, pc5_format(path, sizeof(path), "%s/%s", job->install_dir, name) ? "" : path);
    }
    if (kept_dir(job, kept, sizeof(kept))) kept[0] = 0;
    else kept_drop(kept);   /* none of an earlier try's left */
    int taken = 0;
    for (int i = 0; i < plan->app.depot_count; i++) {
        depot_progress(job, i, plan->app.depot_count);
        if (job->cancel) return -1;
        SteamDepot *d = &plan->app.depots[i];
        uint64_t code = 0;
        int r = steam_depot_key(cm, d->app, d->id, plan->keys[taken], error, size);
        if (!r) r = steam_manifest_code(cm, d->app, d->id, d->gid, &code, error, size);
        if (r > 0 && d->app != job->appid) {
            steam_say("PC5 Steam depot %u left out: Steam refused it to the account", d->id);
            continue;   /* a borrowed or DLC depot Steam refuses: left out */
        }
        if (r) return -1;
        const char *keep = kept[0] && !list_path(path, sizeof(path), kept, d->id, d->gid) ? path : NULL;
        if (steam_manifest_add(&plan->manifest, plan->servers, plan->server_count, d->id, d->gid, code, plan->keys[taken],
                               keep, &job->cancel, error, size))
            return -1;
        plan->app.depots[taken++] = *d;
        if (job->cancel) return -1;
    }
    depot_progress(job, plan->app.depot_count, plan->app.depot_count);
    plan->app.depot_count = taken;
    if (merge(job, &plan->manifest, error, size)) return -1;
    if (kept[0]) kept_save(kept, plan);   /* last: every list is there */
    return 0;
}

/* The kept plan into plan, its keys asked for anew: 0; 1 when there is none that can be used (Steam
 * is then asked as for a new download); -1 with why. */
static int plan_load(Pc5SteamJob *job, Cm *cm, const char *kept, Plan *plan, char *error, size_t size)
{
    enum { DEPOT_LINE = STEAM_DEPOTS * 48 };
    char path[PC5_PATH], value[32];
    memset(plan, 0, sizeof(*plan));
    if (pc5_format(path, sizeof(path), "%s/plan.txt", kept)) return 1;
    file_value(path, "app", value, sizeof(value));
    if ((uint32_t)strtoul(value, NULL, 10) != job->appid) return 1;
    SteamLaunch *l = &plan->app.launches[0];
    plan->app.appid = job->appid;
    file_value(path, "name", plan->app.name, sizeof(plan->app.name));
    file_value(path, "language", plan->app.language, sizeof(plan->app.language));
    file_value(path, "executable", l->executable, sizeof(l->executable));
    file_value(path, "arguments", l->arguments, sizeof(l->arguments));
    file_value(path, "working", l->working, sizeof(l->working));
    plan->app.launch_count = l->executable[0] != 0;
    char *depots = pc5_alloc(DEPOT_LINE);
    if (!depots) {
        snprintf(error, size, "%s", "Out of memory.");
        return -1;
    }
    file_value(path, "depots", depots, DEPOT_LINE);
    for (const char *p = depots; *p && plan->app.depot_count < STEAM_DEPOTS;) {
        SteamDepot *d = &plan->app.depots[plan->app.depot_count];
        unsigned long long gid;
        if (sscanf(p, "%u:%llu:%u", &d->id, &gid, &d->app) != 3) break;
        d->gid = gid;
        plan->app.depot_count++;
        const char *comma = strchr(p, ',');
        p = comma ? comma + 1 : p + strlen(p);
    }
    pc5_free(depots);
    if (!plan->app.depot_count) return 1;
    depot_progress(job, 0, plan->app.depot_count);
    for (int i = 0; i < plan->app.depot_count; i++) {
        const SteamDepot *d = &plan->app.depots[i];
        int r = job->cancel ? -1 : steam_depot_key(cm, d->app, d->id, plan->keys[i], error, size);
        if (r > 0) return 1;   /* refused since: planned afresh */
        if (r) return -1;
    }
    for (int i = 0; i < plan->app.depot_count; i++) {
        const SteamDepot *d = &plan->app.depots[i];
        if (job->cancel) return -1;
        if (list_path(path, sizeof(path), kept, d->id, d->gid) ||
            steam_manifest_load(&plan->manifest, path, d->id, d->gid, plan->keys[i])) {
            steam_manifest_free(&plan->manifest);
            return 1;
        }
        depot_progress(job, i + 1, plan->app.depot_count);
    }
    int count = steam_servers(plan->servers, STEAM_SERVERS, error, size);
    if (count <= 0) return -1;
    plan->server_count = count;
    return merge(job, &plan->manifest, error, size);
}

/* The job's plan: the one kept since its download began, else what Steam says now (*was_kept: which). */
static int plan_get(Pc5SteamJob *job, Cm *cm, Plan *plan, int *was_kept, char *error, size_t size)
{
    char kept[PC5_PATH], folder[PC5_PATH];
    uint64_t began = steam_now_ms();
    int r = 1;
    *was_kept = 0;
    if (!job->update && !kept_find(job->install_dir, job->appid, folder, sizeof(folder))) set_folder(job, folder);
    if (!kept_dir(job, kept, sizeof(kept))) r = plan_load(job, cm, kept, plan, error, size);
    if (r > 0) {
        error[0] = 0;
        r = plan_make(job, cm, plan, error, size);
    } else {
        *was_kept = !r;
    }
    if (!r) {
        unsigned ms = (unsigned)(steam_now_ms() - began);
        steam_say("PC5 Steam plan for app %u: %u.%u s (%s)", job->appid, ms / 1000, ms % 1000 / 100,
                  *was_kept ? "saved" : "from Steam");
    }
    return r;
}

static const uint8_t *key_of(const Plan *plan, uint32_t depot)
{
    for (int i = 0; i < plan->app.depot_count; i++)
        if (plan->app.depots[i].id == depot) return plan->keys[i];
    return NULL;
}

/* Byte offsets into a record or journal. Keep the original text alive until
 * comparison finishes, so a bucket collision can never skip a file or chunk. */
typedef struct LineSet {
    const char *text;
    uint32_t *slots;
    size_t mask;
} LineSet;

static uint64_t line_hash(const char *text, size_t size)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < size; i++) h = (h ^ (uint8_t)text[i]) * 1099511628211ull;
    return h;
}

static int lineset_load(LineSet *set, Pc5Buf *buf)
{
    size_t lines = 0;
    memset(set, 0, sizeof(*set));
    if (!buf->len) return 0;
    if (buf->len > UINT32_MAX) return -1;
    char *text = (char *)buf->data;
    for (size_t i = 0; i < buf->len; i++) lines += text[i] == '\n';
    if (!lines) return 0;
    size_t capacity = index_capacity(lines);
    if (!(set->slots = pc5_alloc(capacity * sizeof(*set->slots)))) return -1;
    set->mask = capacity - 1;
    set->text = text;
    for (size_t at = 0; at < buf->len;) {
        char *end = memchr(text + at, '\n', buf->len - at);
        if (!end) break;  /* never trust a torn final record */
        size_t len = (size_t)(end - (text + at));
        *end = 0;
        if (len && !memchr(text + at, 0, len)) {
            size_t slot = line_hash(text + at, len) & set->mask;
            while (set->slots[slot] && strcmp(text + set->slots[slot] - 1, text + at))
                slot = (slot + 1) & set->mask;
            set->slots[slot] = (uint32_t)at + 1;
        }
        at += len + 1;
    }
    return 0;
}

static int lineset_has(const LineSet *set, const char *line)
{
    if (!set->slots) return 0;
    size_t slot = line_hash(line, strlen(line)) & set->mask;
    while (set->slots[slot]) {
        if (!strcmp(set->text + set->slots[slot] - 1, line)) return 1;
        slot = (slot + 1) & set->mask;
    }
    return 0;
}

/* ---- the chunks, several fetched at once ------------------------------------------------------ */

enum {
    FETCHERS = PC5_NET_DOWNLOAD_SLOTS,
    FETCH_SERVERS = 8,         /* two connections per host on a long download */
    FETCH_MEMORY = 64 << 20,   /* shared budget for wire, decrypted and unpacked data */
    FETCH_ROUNDS = 6,          /* a chunk's rounds of tries with nothing written by anyone, then no more */
};
static int fetch_wait_ms = 5000;   /* between those rounds (tests shorten it) */
static int home_again_ms = 60000;  /* away from its own server this long, a fetcher asks it again */
enum { DOWNLOAD_UNSERVED = -2 };   /* download(): Steam gave nothing at all of what was wanted */

/* A chunk to fetch: its file and itself, as indexes into the manifest. */
typedef struct Want {
    uint32_t file, chunk;
} Want;

typedef struct Download {
    Pc5SteamJob *job;
    const Plan *plan;
    const char *dir;
    FILE *journal;
    const Want *wants;
    uint32_t count, next, written;   /* wants; the one to take next; those on the disk */
    uint32_t *left;                  /* each file's chunks still to be written */
    atomic_int *fds;                 /* each file's descriptor, -1 when it isn't open */
    size_t biggest, scratch;         /* per worker: output, then each of two scratch areas */
    pthread_mutex_t lock;            /* next, written, left, journal, bytes, times, running, no_memory, error */
    pthread_mutex_t open_lock;       /* a file is opened once */
    volatile int stop;               /* the user's Stop, or the first error */
    int running, no_memory;          /* no_memory: a fetcher got none for its chunks */
    int unserved;                    /* the error is Steam not delivering a chunk */
    uint64_t bytes;
    SteamTimes times;
    char error[PC5_ERROR];
} Download;

typedef struct Fetcher {
    pthread_t thread;
    Download *download;
    int number;
} Fetcher;

/* A chunk's line in the journal. */
static void chunk_line(char *line, size_t size, const SteamFile *f, const SteamChunk *c)
{
    snprintf(line, size, "%u\t%llu\t%s", f->depot, (unsigned long long)c->offset, f->path);
}

/* Most directory entries in a large manifest share a parent that already
 * exists. Walk the parent chain only if a directory really is missing. */
static int prepare_directory(const char *path)
{
    if (!mkdir(path, 0777)) return 0;
    if (errno == EEXIST) return pc5_is_dir(path) ? 0 : -1;
    return errno == ENOENT ? pc5_mkdirs(path) : -1;
}

/* dir's file f made at its size, its folders too: its descriptor, or -1 with why. */
static int open_file(const char *dir, const SteamFile *f, char *error, size_t size)
{
    char path[PC5_PATH];
    if (pc5_format(path, sizeof(path), "%s/%s", dir, f->path)) {
        snprintf(error, size, "%s", "A file's path is too long for the console.");
        return -1;
    }
    /* Most directories already exist. Avoid walking back up the entire path with
     * mkdir/stat for each of a game's many thousands of small files. */
    int fd = pc5_fd_open(path, O_WRONLY | O_CREAT, 0666);
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR)) {
        if (steam_parent_dirs(path)) {
            snprintf(error, size, "The console couldn't make a folder: %s.", strerror(errno));
            return -1;
        }
        fd = pc5_fd_open(path, O_WRONLY | O_CREAT, 0666);
    }
    if (fd < 0 || ftruncate(fd, (off_t)f->size)) {
        snprintf(error, size, "The console couldn't make %s: %s.", f->path, strerror(errno));
        if (fd >= 0) pc5_fd_close(fd);
        return -1;
    }
    return fd;
}

/* The first error is the download's, and stops the other fetchers. */
static void download_failed(Download *d, const char *error, int unserved)
{
    pthread_mutex_lock(&d->lock);
    if (!d->error[0]) {
        pc5_copy(d->error, sizeof(d->error), error);
        d->unserved = unserved;
    }
    d->stop = 1;
    pthread_mutex_unlock(&d->lock);
}

/* One chunk fetched into buffer (asked of *server first, which comes back as the one that served
 * it), written into its file and noted in the journal: 0; 1 with why when Steam didn't deliver it,
 * so it can be asked for again; -1 with why for what trying again won't mend. */
static int fetch_one(Download *d, const Want *want, int *server, uint8_t *buffer, SteamTimes *times, char *error,
                     size_t size)
{
    const Plan *plan = d->plan;
    const SteamFile *f = &plan->manifest.files[want->file];
    const SteamChunk *c = &plan->manifest.chunks[want->chunk];
    const uint8_t *key = key_of(plan, f->depot);
    if (!key) {
        snprintf(error, size, "Steam didn't give the key for part of the game (depot %u).", f->depot);
        return -1;
    }
    uint8_t *wire = buffer + d->biggest;
    if (steam_chunk_fetch(plan->servers, plan->server_count, server, f->depot, c, key, buffer,
                          wire, wire + d->scratch, &d->stop, times, error, size))
        return 1;
    uint64_t came = steam_now_ms();
    /* No other worker can open a one-chunk file. Those need no shared lock. */
    int fd = f->chunks == 1 ? open_file(d->dir, f, error, size) : atomic_load(&d->fds[want->file]);
    if (f->chunks == 1 && fd < 0) return -1;
    if (fd < 0) {
        pthread_mutex_lock(&d->open_lock);
        if ((fd = atomic_load(&d->fds[want->file])) < 0 && (fd = open_file(d->dir, f, error, size)) >= 0)
            atomic_store(&d->fds[want->file], fd);
        pthread_mutex_unlock(&d->open_lock);
        if (fd < 0) return -1;
    }
    size_t written = 0;
    while (written < c->original) {
        ssize_t n = pc5_fd_pwrite(fd, buffer + written, c->original - written, (off_t)(c->offset + written));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        written += (size_t)n;
    }
    if (f->chunks == 1) {
        int saved = errno;
        if (pc5_fd_close(fd) && written == c->original) {
            snprintf(error, size, "The console couldn't write %s: %s.", f->path, strerror(errno));
            return -1;
        }
        errno = saved;
    }
    if (written != c->original) {
        snprintf(error, size, "The console couldn't write %s: %s.", f->path, strerror(errno));
        return -1;
    }
    times->write += steam_now_ms() - came;
    char line[PC5_PATH + 64];
    chunk_line(line, sizeof(line), f, c);
    pthread_mutex_lock(&d->lock);
    /* Bound the cost of a sudden shutdown to a short tail of already checked
     * chunks. A normal stop, retry or completion always flushes before returning. */
    if (fprintf(d->journal, "%s\n", line) < 0 || ((d->written + 1) % 16 == 0 && fflush(d->journal))) {
        pthread_mutex_unlock(&d->lock);
        snprintf(error, size, "%s", "The console couldn't keep the download's progress.");
        return -1;
    }
    d->written++;
    d->bytes += c->compressed;
    int whole = !--d->left[want->file];
    pthread_mutex_unlock(&d->lock);
    /* every chunk of it is written, so no other fetcher has it */
    if (whole && f->chunks > 1) pc5_fd_close(atomic_exchange(&d->fds[want->file], -1));
    pthread_mutex_lock(&d->job->lock);
    d->job->done += c->compressed;
    d->job->files_done += (uint32_t)whole;
    pthread_mutex_unlock(&d->job->lock);
    return 0;
}

/* fetch_one, again while Steam doesn't deliver, until FETCH_ROUNDS rounds in a row passed with no
 * chunk written by anyone: a network gone for a while (or a console just woken) is waited out.
 * Each round goes on from the server after those the last one tried, so none is left unasked.
 * Rounds are counted, not time, as the clock may run on in rest mode. 0, or -1 when the download
 * is stopped or has now failed. */
static int fetch_patiently(Download *d, const Want *want, int *server, uint8_t *buffer, SteamTimes *times)
{
    char error[PC5_ERROR] = "";
    uint32_t seen = 0;
    int rounds = 0, r;
    for (;;) {
        r = fetch_one(d, want, server, buffer, times, error, sizeof(error));
        if (!r) return 0;
        pthread_mutex_lock(&d->lock);
        if (d->written != seen) {
            seen = d->written;
            rounds = 0;
        }
        pthread_mutex_unlock(&d->lock);
        if (r < 0 || ++rounds >= FETCH_ROUNDS) break;
        *server = (*server + STEAM_CHUNK_TRIES) % d->plan->server_count;
        if (steam_sleep_ms(fetch_wait_ms, &d->stop)) return -1;
    }
    download_failed(d, error, r > 0);
    return -1;
}

static void *fetch_main(void *arg)
{
    Fetcher *fetcher = arg;
    Download *d = fetcher->download;
    SteamTimes times = { 0, 0, 0 };
    int servers = d->plan->server_count < FETCH_SERVERS ? d->plan->server_count : FETCH_SERVERS;
    int own = fetcher->number % servers;
    int server = own;     /* then whichever served the last chunk */
    uint64_t away = 0;    /* when another than its own was first seen to serve it */
    /* A single allocation for the lifetime of the worker. On the console, growing
     * a chunk as the HTTPS body arrived meant several mmap/copy/munmap cycles. */
    uint8_t *buffer = pc5_alloc(d->biggest + 2 * d->scratch);
    /* With no memory it leaves the chunks to the others. */
    while (buffer && !d->stop && !d->job->cancel) {
        /* What moved it off its own server may have passed: asked again after a while. */
        if (server == own) {
            away = 0;
        } else if (!away) {
            away = steam_now_ms();
        } else if (steam_now_ms() - away >= (uint64_t)home_again_ms) {
            server = own;
            away = 0;
        }
        pthread_mutex_lock(&d->lock);
        uint32_t at = d->next < d->count ? d->next++ : d->count;
        pthread_mutex_unlock(&d->lock);
        if (at == d->count || fetch_patiently(d, &d->wants[at], &server, buffer, &times)) break;
    }
    pthread_mutex_lock(&d->lock);
    if (!buffer) d->no_memory = 1;
    pc5_free(buffer);
    d->times.network += times.network;
    d->times.unpack += times.unpack;
    d->times.write += times.write;
    d->running--;
    pthread_mutex_unlock(&d->lock);
    return NULL;
}

static int fetch_count(const Download *d)
{
    int wanted = d->count < 256 ? 8 : FETCHERS;
    int hosts = d->plan->server_count;
    if (hosts < 4) hosts = 4;  /* retain the existing eight streams with few servers */
    if (wanted > hosts * 2) wanted = hosts * 2;
    if ((uint32_t)wanted > d->count) wanted = (int)d->count;
    /* One unusually large chunk must still be downloadable on its own. */
    while (wanted > 1 && (size_t)wanted * (d->biggest + 2 * d->scratch) > FETCH_MEMORY) wanted--;
    return wanted;
}

/* d's wants fetched by several threads at once, until all are written, one fails or the job is
 * stopped: how many fetched at once, 0 when none could start. */
static int fetch_all(Download *d)
{
    Fetcher fetchers[FETCHERS];
    int wanted = fetch_count(d), started = 0;
    for (; started < wanted; started++) {
        fetchers[started].download = d;
        fetchers[started].number = started;
        pthread_mutex_lock(&d->lock);
        d->running++;
        pthread_mutex_unlock(&d->lock);
        if (pc5_thread_start(&fetchers[started].thread, fetch_main, &fetchers[started], 0)) {
            pthread_mutex_lock(&d->lock);
            d->running--;
            pthread_mutex_unlock(&d->lock);
            break;
        }
    }
    for (;;) {
        pthread_mutex_lock(&d->lock);
        int running = d->running;
        pthread_mutex_unlock(&d->lock);
        if (!running) break;
        if (d->job->cancel) d->stop = 1;
        steam_sleep_ms(100, NULL);
    }
    for (int i = 0; i < started; i++) pthread_join(fetchers[i].thread, NULL);
    return started;
}

/* Only on a resumed update whose staged file is gone. A same-sized old
 * build is not proof that the rename succeeded. Check against the depot's
 * chunk digests and stop on the first difference. */
static int already_applied(const Pc5SteamJob *job, const Plan *plan, const SteamFile *file)
{
    char path[PC5_PATH];
    struct stat st;
    if (pc5_join(path, sizeof(path), job->folder, file->path)) return 0;
    int fd = pc5_fd_open(path, O_RDONLY, 0);
    if (fd < 0) return 0;
    int valid = !pc5_fd_stat(fd, &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size == file->size;
    uint8_t *buffer = NULL;
    size_t cap = 0;
    for (uint32_t k = 0; valid && k < file->chunks; k++) {
        const SteamChunk *chunk = &plan->manifest.chunks[file->first_chunk + k];
        if (job->cancel) { valid = 0; break; }
        if (cap < chunk->original) {
            pc5_free(buffer);
            buffer = pc5_alloc(cap = chunk->original);
            if (!buffer) { valid = 0; break; }
        }
        size_t got = 0;
        while (got < chunk->original) {
            ssize_t n = pc5_fd_read(fd, buffer + got, chunk->original - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { valid = 0; break; }
            got += (size_t)n;
        }
        if (valid) {
            uint8_t digest[20];
            steam_sha1(buffer, got, digest);
            valid = !memcmp(digest, chunk->sha, sizeof(digest));
        }
    }
    pc5_free(buffer);
    pc5_fd_close(fd);
    return valid;
}

/* Downloads plan's files (those marked in todo; NULL: all) into dir, its journal in journal_path:
 * 0, -1 with why, or DOWNLOAD_UNSERVED with why. */
static int download(Pc5SteamJob *job, const Plan *plan, const uint8_t *todo, const char *dir, const char *journal_path,
                    char *error, size_t size)
{
    Pc5Buf journal = { 0 }, header = { 0 };
    LineSet written = { 0 };
    const uint32_t count = plan->manifest.file_count;
    uint64_t total = 0, left = 0, done = 0, free_bytes = 0;
    uint32_t files = 0, whole = 0;
    int failed = 0;
    for (int i = 0; i < plan->app.depot_count && !failed; i++)
        failed = pc5_buf_printf(&header, "%s%u:%llu", i ? "," : "#v1 ", plan->app.depots[i].id,
                                (unsigned long long)plan->app.depots[i].gid);
    if (failed || pc5_buf_puts(&header, "\n")) {
        pc5_buf_free(&header);
        snprintf(error, size, "Out of memory.");
        return -1;
    }
    size_t trim = 0;
    if (pc5_read_file(journal_path, &journal, 256u << 20) || journal.len < header.len ||
        memcmp(journal.data, header.data, header.len)) {
        /* none, or another build's: begun again */
        if (steam_write_whole(journal_path, header.data, header.len)) {
            snprintf(error, size, "%s", "The console couldn't keep the download's progress. Is it full?");
            pc5_buf_free(&journal);
            pc5_buf_free(&header);
            return -1;
        }
    } else {
        if (journal.data[journal.len - 1] != '\n') {
            while (journal.len > header.len && journal.data[journal.len - 1] != '\n') journal.len--;
            trim = journal.len;
        }
        if (journal.len > header.len && lineset_load(&written, &journal)) {
            snprintf(error, size, "%s", "Out of memory.");
            pc5_buf_free(&journal);
            pc5_buf_free(&header);
            return -1;
        }
    }
    pc5_buf_free(&header);
    FILE *out = fopen(journal_path, "a");
    if (!out || (trim && ftruncate(fileno(out), (off_t)trim))) {
        if (out) fclose(out);
        pc5_free(written.slots);
        pc5_buf_free(&journal);
        snprintf(error, size, "%s", "The console couldn't keep the download's progress.");
        return -1;
    }
    Download d;
    memset(&d, 0, sizeof(d));
    d.job = job;
    d.plan = plan;
    d.dir = dir;
    d.journal = out;
    pthread_mutex_init(&d.lock, NULL);
    pthread_mutex_init(&d.open_lock, NULL);
    uint32_t chunks = plan->manifest.chunk_count;
    if (todo) {
        chunks = 0;
        for (uint32_t i = 0; i < count; i++)
            if (todo[i]) chunks += plan->manifest.files[i].chunks;
    }
    Want *wants = pc5_alloc(sizeof(Want) * ((size_t)chunks + 1));
    d.left = pc5_alloc(sizeof(uint32_t) * ((size_t)plan->manifest.file_count + 1));
    d.fds = pc5_alloc(sizeof(atomic_int) * ((size_t)plan->manifest.file_count + 1));
    int result = -1;
    if (!wants || !d.left || !d.fds) { snprintf(error, size, "%s", "Out of memory."); goto out; }
    d.wants = wants;
    /* The folders, and the files with nothing to fetch (empty, or written before), made now; the
     * chunks still wanted listed. */
    for (uint32_t i = 0; i < count; i++) {
        const SteamFile *f = &plan->manifest.files[i];
        atomic_init(&d.fds[i], -1);
        entry_progress(job, count, job->update ? 2 : 1, i);
        if (job->cancel) { snprintf(error, size, "%s", "Stopped."); goto out; }
        if (!f->path || (todo && !todo[i])) continue;
        char there[PC5_PATH];
        if (pc5_join(there, sizeof(there), dir, f->path)) {
            snprintf(error, size, "A file's path is too long for the console.");
            goto out;
        }
        if (f->directory) {
            if (prepare_directory(there)) {
                snprintf(error, size, "The console couldn't make a folder: %s.", strerror(errno));
                goto out;
            }
            continue;
        }
        ++files;
        /* A new plan has no saved chunks. On resume check an existing file
         * only when its first journal hit is found, then reuse the result. */
        int resume = written.slots ? -1 : 0;
        for (uint32_t k = 0; k < f->chunks; k++) {
            const SteamChunk *c = &plan->manifest.chunks[f->first_chunk + k];
            if (job->cancel) { snprintf(error, size, "Stopped."); goto out; }
            total += c->compressed;
            if (resume == 2) { done += c->compressed; continue; }
            if (resume) {
                char line[PC5_PATH + 64];
                chunk_line(line, sizeof(line), f, c);
                if (lineset_has(&written, line)) {
                    if (resume < 0) {
                        struct stat st;
                        int missing = pc5_path_stat(there, &st);
                        resume = !missing && S_ISREG(st.st_mode) && (uint64_t)st.st_size == f->size;
                        /* An interrupted apply may already have moved this file. */
                        if (missing && todo && k == 0 && errno == ENOENT && already_applied(job, plan, f))
                            resume = 2;
                    }
                    if (resume) { done += c->compressed; continue; }
                }
            }
            left += c->original;
            wants[d.count].file = i;
            wants[d.count].chunk = f->first_chunk + k;
            d.count++;
            d.left[i]++;
            if (c->original > d.biggest) d.biggest = ((size_t)c->original + 15) & ~(size_t)15;
            size_t scratch = (size_t)c->compressed + STEAM_CHUNK_SLACK;
            if (scratch > d.scratch) d.scratch = (scratch + 15) & ~(size_t)15;
        }
        if (!d.left[i]) whole++;
        if (!f->chunks) {
            int fd = open_file(dir, f, error, size);
            if (fd < 0) goto out;
            pc5_fd_close(fd);
        }
    }
    entry_progress(job, count, job->update ? 2 : 1, count);
    pc5_buf_free(&journal);
    pc5_free(written.slots);
    written.slots = NULL;
    if (left && !pc5_free_bytes(job->update ? job->folder : dir, &free_bytes) && left + (64u << 20) > free_bytes) {
        char need[32], have[32];
        pc5_size_text(left + (64u << 20), need, sizeof(need));
        pc5_size_text(free_bytes, have, sizeof(have));
        snprintf(error, size, "The game needs %s more. The selected drive has %s free.", need, have);
        goto out;
    }
    pthread_mutex_lock(&job->lock);
    job->total = total;
    job->done = done;
    job->files = files;
    job->files_done = whole;
    job->phase = PC5_STEAM_DOWNLOADING;
    pthread_mutex_unlock(&job->lock);
    uint64_t began = steam_now_ms();
    int at_once = fetch_all(&d);
    uint64_t took = steam_now_ms() - began;
    pc5_net_close_idle();   /* none of the fetchers' connections stay open behind them */
    for (uint32_t i = 0; i < plan->manifest.file_count; i++)
        if (atomic_load(&d.fds[i]) >= 0) pc5_fd_close(atomic_load(&d.fds[i]));
    if (d.bytes) {
        char got[32], rate[32];
        pc5_size_text(d.bytes, got, sizeof(got));
        pc5_size_text(took ? d.bytes * 1000 / took : d.bytes, rate, sizeof(rate));
        steam_say("PC5 Steam fetched %s in %u s (%s/s), %d at once; summed over them: network %u s, unpacking %u s, "
                  "writing %u s", got, (unsigned)(took / 1000), rate, at_once, (unsigned)(d.times.network / 1000),
                  (unsigned)(d.times.unpack / 1000), (unsigned)(d.times.write / 1000));
    }
    if (d.written == d.count)
        result = 0;
    else if (d.error[0]) {
        snprintf(error, size, "%s", d.error);
        if (d.unserved && !d.written && !job->cancel) result = DOWNLOAD_UNSERVED;
    } else
        snprintf(error, size, "%s", job->cancel ? "Stopped." : d.no_memory ? "Out of memory." : "PC5 couldn't start the download.");
out:
    pthread_mutex_destroy(&d.lock);
    pthread_mutex_destroy(&d.open_lock);
    pc5_free(wants);
    pc5_free(d.left);
    pc5_free(d.fds);
    if (fclose(out) && !result) {
        snprintf(error, size, "%s", "The console couldn't keep the download's progress.");
        result = -1;
    }
    pc5_free(written.slots);
    pc5_buf_free(&journal);
    return result;
}

static int write_record(const char *dir, const Plan *plan)
{
    char path[PC5_PATH];
    Pc5Buf buf = { 0 }, tree = { 0 };
    int failed = plan_text(&buf, plan);
    for (uint32_t i = 0; i < plan->manifest.file_count && !failed; i++) {
        const SteamFile *f = &plan->manifest.files[i];
        char hex[41];
        if (!f->path || f->directory) continue;
        steam_hex(f->sha, 20, hex);
        failed = pc5_buf_printf(&tree, "%s\t%llu\t%s\n", hex, (unsigned long long)f->size, f->path);
    }
    if (!failed) failed = pc5_format(path, sizeof(path), "%s/" META "/tree.txt", dir) ||
                          steam_write_whole(path, tree.data ? tree.data : (const uint8_t *)"", tree.len);
    if (!failed) failed = pc5_format(path, sizeof(path), "%s/" META "/record.txt", dir) || steam_write_whole(path, buf.data, buf.len);
    pc5_buf_free(&buf);
    pc5_buf_free(&tree);
    return failed ? -1 : 0;
}

/* The game's Steam app id beside it, and its launch options beside its program. */
static void write_launch(const char *dir, const Plan *plan)
{
    char path[PC5_PATH * 2], text[64];
    snprintf(text, sizeof(text), "%u\n", plan->app.appid);
    if (!pc5_format(path, sizeof(path), "%s/steam_appid.txt", dir) && !pc5_exists(path)) pc5_write_file(path, text, strlen(text));
    if (!plan->app.launch_count) return;
    const SteamLaunch *l = &plan->app.launches[0];
    char exe_dir[PC5_PATH];
    pc5_copy(exe_dir, sizeof(exe_dir), l->executable);
    char *slash = strrchr(exe_dir, '/');
    if (slash) {
        *slash = 0;
        if (!pc5_format(path, sizeof(path), "%s/%s/steam_appid.txt", dir, exe_dir) && !pc5_exists(path))
            pc5_write_file(path, text, strlen(text));
    }
    if (l->arguments[0] && !pc5_format(path, sizeof(path), "%s/%s%slaunch.txt", dir, slash ? exe_dir : "", slash ? "/" : "") &&
        !pc5_exists(path)) {
        char line[600];
        snprintf(line, sizeof(line), "%s\n", l->arguments);
        pc5_write_file(path, line, strlen(line));
    }
}

static void *install_main(void *arg)
{
    Pc5SteamJob *job = arg;
    char error[PC5_ERROR] = "", journal[PC5_PATH], kept[PC5_PATH];
    int signed_out = 0, was_kept = 0;
    Plan *plan = pc5_alloc(sizeof(Plan));
    if (!plan) { fail(job, "Out of memory."); return NULL; }
    Cm *cm = steam_connect(&job->cancel, error, sizeof(error), &signed_out);
    if (!cm) {
        pthread_mutex_lock(&job->lock);
        job->signed_out = signed_out;
        pthread_mutex_unlock(&job->lock);
        fail(job, error);
        goto out;
    }
    int r = plan_get(job, cm, plan, &was_kept, error, sizeof(error));
    cm_close(cm);
    if (r) {
        kept_unfinished(job);
        fail(job, error[0] ? error : "The game's download couldn't be worked out.");
        goto out;
    }
    if (!job->folder[0] || pc5_mkdirs(job->folder) ||
        pc5_format(journal, sizeof(journal), "%s/" META "/journal.txt", job->folder) || steam_parent_dirs(journal)) {
        fail(job, "PC5 couldn't make the game's folder in its INSTALL folder.");
        goto out;
    }
    if ((r = download(job, plan, NULL, job->folder, journal, error, sizeof(error)))) {
        /* nothing came of a kept plan: its build may be gone, so the next try asks anew */
        if (r == DOWNLOAD_UNSERVED && was_kept && !kept_dir(job, kept, sizeof(kept))) kept_drop(kept);
        fail(job, error);
        goto out;
    }
    if (write_record(job->folder, plan)) { fail(job, "The console couldn't write the game's record."); goto out; }
    write_launch(job->folder, plan);
    pc5_path_unlink(journal);
    if (!kept_dir(job, kept, sizeof(kept))) kept_drop(kept);
    steam_say("PC5 Steam downloaded app %u", job->appid);
    set_phase(job, PC5_STEAM_DONE);
out:
    steam_manifest_free(&plan->manifest);
    pc5_free(plan);
    return NULL;
}

static Pc5SteamJob *job_new(char *error, size_t size)
{
    Pc5SteamJob *job = pc5_alloc(sizeof(Pc5SteamJob));
    if (!job) {
        snprintf(error, size, "%s", "Out of memory.");
        return NULL;
    }
    pthread_mutex_init(&job->lock, NULL);
    job->phase = PC5_STEAM_PLANNING;
    return job;
}

Pc5SteamJob *pc5_steam_install_begin(uint32_t appid, const char *name, const char *install_dir, const char *language,
                                     char *error, size_t size)
{
    if (!pc5_steam_signed_in(NULL, 0)) {
        snprintf(error, size, "%s", "Sign in to Steam first.");
        return NULL;
    }
    Pc5SteamJob *job = job_new(error, size);
    if (!job) return NULL;
    job->appid = appid;
    pc5_copy(job->name, sizeof(job->name), name);
    pc5_copy(job->language, sizeof(job->language), language ? language : "english");
    pc5_copy(job->install_dir, sizeof(job->install_dir), install_dir);
    if (pc5_thread_start(&job->thread, install_main, job, 0)) {
        snprintf(error, size, "%s", "PC5 couldn't start the download.");
        pthread_mutex_destroy(&job->lock);
        pc5_free(job);
        return NULL;
    }
    job->started = 1;
    return job;
}

/* ---- an update ------------------------------------------------------------------------------ */

/* Read-only metadata probes are independent. Keep nearby files together,
 * allow only two additional filesystem requests in flight and use the job
 * thread for all remaining work if a helper cannot start. */
typedef struct Compare {
    Pc5SteamJob *job;
    const SteamManifest *manifest;
    const LineSet *records;
    uint8_t *todo;
    uint32_t next, changed;
} Compare;

static void *compare_files(void *arg)
{
    Compare *c = arg;
    Pc5SteamJob *job = c->job;
    const uint32_t count = c->manifest->file_count;
    for (;;) {
        pthread_mutex_lock(&job->lock);
        uint32_t start = c->next, n = count - start;
        if (n > 128) n = 128;
        c->next += n;
        pthread_mutex_unlock(&job->lock);
        if (!n) break;
        uint32_t changed = 0;
        for (uint32_t i = start; i < start + n; i++) {
            if (job->cancel) return NULL;
            const SteamFile *f = &c->manifest->files[i];
            if (!f->path || f->directory) continue;
            if (c->records->slots) {
                char hex[41], line[PC5_PATH + 80], path[PC5_PATH];
                struct stat st;
                steam_hex(f->sha, 20, hex);
                if (!pc5_format(line, sizeof(line), "%s\t%llu\t%s", hex, (unsigned long long)f->size, f->path) &&
                    lineset_has(c->records, line) && !pc5_join(path, sizeof(path), job->folder, f->path) &&
                    !pc5_path_stat(path, &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size == f->size) continue;
            }
            c->todo[i] = 1;
            changed++;
        }
        pthread_mutex_lock(&job->lock);
        c->changed += changed;
        job->entries_done += n;
        pthread_mutex_unlock(&job->lock);
    }
    return NULL;
}

static uint32_t compare_installed(Pc5SteamJob *job, const SteamManifest *manifest, const LineSet *records, uint8_t *todo)
{
    Compare compare = { job, manifest, records, todo, 0, 0 };
    pthread_t workers[2];
    int started = 0;
    if (records->slots && manifest->file_count >= 4096)
        while (started < 2 && !pc5_thread_start(&workers[started], compare_files, &compare, 0)) started++;
    compare_files(&compare);
    for (int i = 0; i < started; i++) pthread_join(workers[i], NULL);
    return compare.changed;
}

/* The staged files moved over the game's: 0, or -1 with why (run again, the update finishes it). */
static int apply_update(const Pc5SteamJob *job, const Plan *plan, const uint8_t *todo, const char *staging,
                        const char *journal, char *error, size_t size)
{
    for (uint32_t i = 0; i < plan->manifest.file_count; i++) {
        const SteamFile *f = &plan->manifest.files[i];
        char from[PC5_PATH], to[PC5_PATH];
        struct stat st;
        if (!f->path) continue;
        if (pc5_join(to, sizeof(to), job->folder, f->path)) {
            snprintf(error, size, "The game's folder's path is too long.");
            return -1;
        }
        if (f->directory) {
            if (prepare_directory(to)) {
                snprintf(error, size, "The console couldn't make a folder: %s.", strerror(errno));
                return -1;
            }
            continue;
        }
        if (!todo[i]) continue;
        if (pc5_join(from, sizeof(from), staging, f->path)) {
            snprintf(error, size, "%s", "The game's folder's path is too long.");
            return -1;
        }
        if (!rename(from, to)) continue;
        if (errno == ENOENT && !steam_parent_dirs(to) && !rename(from, to)) continue;
        int why = errno;
        /* moved already by an update cut short before */
        if (why == ENOENT && !pc5_path_stat(to, &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size == f->size &&
            already_applied(job, plan, f)) continue;
        steam_say("PC5 Steam update: %s not moved: %s", f->path, strerror(why));
        if (why == ENOENT) pc5_path_unlink(journal);   /* neither staged nor in place: fetched again next time */
        snprintf(error, size, "%s", "The console couldn't put an updated file in place. Update again to finish it.");
        return -1;
    }
    return 0;
}

static void *update_main(void *arg)
{
    Pc5SteamJob *job = arg;
    char error[PC5_ERROR] = "", journal[PC5_PATH], staging[PC5_PATH], tree_path[PC5_PATH], plan_dir[PC5_PATH];
    int signed_out = 0, was_kept = 0;
    Pc5Buf tree = { 0 };
    LineSet kept = { 0 };
    uint8_t *todo = NULL;
    Plan *plan = pc5_alloc(sizeof(Plan));
    if (!plan) { fail(job, "Out of memory."); return NULL; }
    Cm *cm = steam_connect(&job->cancel, error, sizeof(error), &signed_out);
    if (!cm) {
        pthread_mutex_lock(&job->lock);
        job->signed_out = signed_out;
        pthread_mutex_unlock(&job->lock);
        fail(job, error);
        goto out;
    }
    int r = plan_get(job, cm, plan, &was_kept, error, sizeof(error));
    cm_close(cm);
    if (r) {
        kept_unfinished(job);
        fail(job, error[0] ? error : "The game's update couldn't be worked out.");
        goto out;
    }
    if (pc5_format(journal, sizeof(journal), "%s/" META "/update/journal.txt", job->folder) ||
        pc5_format(staging, sizeof(staging), "%s/" META "/update/files", job->folder) ||
        pc5_format(tree_path, sizeof(tree_path), "%s/" META "/tree.txt", job->folder) || steam_parent_dirs(journal)) {
        fail(job, "The game's folder's path is too long.");
        goto out;
    }
    if (pc5_read_file(tree_path, &tree, 256u << 20)) pc5_buf_free(&tree);
    if (lineset_load(&kept, &tree)) { fail(job, "Out of memory."); goto out; }
    if (!(todo = pc5_alloc((size_t)plan->manifest.file_count + 1))) { fail(job, "Out of memory."); goto out; }
    uint64_t began = steam_now_ms();
    uint32_t changed = compare_installed(job, &plan->manifest, &kept, todo);
    if (job->cancel) { fail(job, "Stopped."); goto out; }
    entry_progress(job, plan->manifest.file_count, changed ? 1 : 2, plan->manifest.file_count);
    pc5_buf_free(&tree);
    pc5_free(kept.slots);
    kept.slots = NULL;
    steam_say("PC5 Steam update app %u: %u files changed among %u entries in %u ms", job->appid, changed,
              plan->manifest.file_count, (unsigned)(steam_now_ms() - began));
    if (changed && (r = download(job, plan, todo, staging, journal, error, sizeof(error)))) {
        if (r == DOWNLOAD_UNSERVED && was_kept && !kept_dir(job, plan_dir, sizeof(plan_dir))) kept_drop(plan_dir);
        fail(job, error);
        goto out;
    }
    set_phase(job, PC5_STEAM_APPLYING);
    if (apply_update(job, plan, todo, staging, journal, error, sizeof(error))) { fail(job, error); goto out; }
    if (write_record(job->folder, plan)) { fail(job, "The console couldn't write the game's record."); goto out; }
    pc5_path_unlink(journal);
    if (!kept_dir(job, plan_dir, sizeof(plan_dir))) kept_drop(plan_dir);
    set_phase(job, PC5_STEAM_DONE);
out:
    pc5_free(todo);
    pc5_free(kept.slots);
    pc5_buf_free(&tree);
    steam_manifest_free(&plan->manifest);
    pc5_free(plan);
    return NULL;
}

Pc5SteamJob *pc5_steam_update_begin(const char *game_dir, char *error, size_t size)
{
    uint32_t appid = pc5_steam_installed_app(game_dir);
    if (!appid) {
        snprintf(error, size, "%s", "This game wasn't installed from Steam.");
        return NULL;
    }
    Pc5SteamJob *job = job_new(error, size);
    if (!job) return NULL;
    job->update = 1;
    job->appid = appid;
    record_value(game_dir, "name", job->name, sizeof(job->name));
    record_value(game_dir, "language", job->language, sizeof(job->language));
    if (!job->language[0]) pc5_copy(job->language, sizeof(job->language), "english");
    pc5_copy(job->folder, sizeof(job->folder), game_dir);
    if (pc5_thread_start(&job->thread, update_main, job, 0)) {
        snprintf(error, size, "%s", "PC5 couldn't start the update.");
        pthread_mutex_destroy(&job->lock);
        pc5_free(job);
        return NULL;
    }
    job->started = 1;
    return job;
}

int pc5_steam_update_available(const char *game_dir, char *error, size_t size)
{
    uint32_t appid = pc5_steam_installed_app(game_dir);
    if (!appid) {
        snprintf(error, size, "%s", "This game wasn't installed from Steam.");
        return -1;
    }
    Pc5SteamScan *scan = pc5_steam_scan_begin(NULL, error, size);
    if (!scan) return -1;
    int result = pc5_steam_scan_game(scan, game_dir, appid, error, size);
    pc5_steam_scan_end(scan);
    return result;
}

void pc5_steam_status(Pc5SteamJob *job, Pc5SteamStatus *status)
{
    memset(status, 0, sizeof(*status));
    if (!job) return;
    pthread_mutex_lock(&job->lock);
    status->phase = job->phase;
    status->done = job->done;
    status->total = job->total;
    status->game_size = job->game_size;
    status->files_done = job->files_done;
    status->files = job->files;
    status->depots_done = job->depots_done;
    status->depots = job->depots;
    status->entries_done = job->entries_done;
    status->entries = job->entries;
    status->signed_out = job->signed_out;
    pc5_copy(status->error, sizeof(status->error), job->error);
    pc5_copy(status->folder, sizeof(status->folder), job->folder);
    pc5_copy(status->title, sizeof(status->title), job->name);
    pthread_mutex_unlock(&job->lock);
}

void pc5_steam_cancel(Pc5SteamJob *job)
{
    if (job) job->cancel = 1;
}

void pc5_steam_end(Pc5SteamJob *job)
{
    if (!job) return;
    job->cancel = 1;
    if (job->started) pthread_join(job->thread, NULL);
    pthread_mutex_destroy(&job->lock);
    pc5_free(job);
}

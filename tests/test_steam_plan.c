/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the download test's flags with -ffunction-sections -fdata-sections
 * -Wl,--gc-sections. Link pc5_base.c, pc5_steam_wire.c and libmbedtls-pc5.a. */
#include "../title/pc5_steam_job.c"
#include <assert.h>
#include <time.h>

static char *path_copy(const char *path)
{
    char *copy = pc5_alloc(strlen(path) + 1);
    assert(copy);
    return strcpy(copy, path);
}

static void duplicate_paths(Pc5SteamJob *job)
{
    char error[PC5_ERROR];
    const char *names[] = { "Data", "Data/a", "DATA", "DATA/A", "b", "B", "c", "C" };
    SteamFile files[8] = { 0 };
    SteamManifest m = { .files = files, .file_count = 8 };
    for (uint32_t i = 0; i < m.file_count; i++) {
        files[i].path = path_copy(names[i]);
        files[i].size = i + 1;
    }
    files[0].directory = files[2].directory = files[5].directory = files[6].directory = 1;
    assert(!merge(job, &m, error, sizeof(error)));
    assert(job->game_size == files[3].size + files[7].size);
    for (uint32_t i = 0; i < m.file_count; i++) {
        int keep = i == 0 || i == 3 || i == 5 || i == 7;
        assert(!!files[i].path == keep);
        if (keep) assert(!strcmp(files[i].path, names[i]));
        pc5_free(files[i].path);
    }
}

static void journal(void)
{
    Pc5Buf buf = { 0 };
    LineSet set;
    assert(!pc5_buf_puts(&buf, "aa\naa\nbb\npartial"));
    assert(!lineset_load(&set, &buf));
    assert(lineset_has(&set, "aa") && lineset_has(&set, "bb"));
    assert(!lineset_has(&set, "partial"));
    char probe[32];
    for (int i = 0; ; ++i) {
        snprintf(probe, sizeof(probe), "other%d", i);
        if (!((line_hash("aa", 2) ^ line_hash(probe, strlen(probe))) & set.mask)) break;
    }
    assert(!lineset_has(&set, probe));
    pc5_free(set.slots);
    pc5_buf_free(&buf);
}

static void large_depot(Pc5SteamJob *job)
{
    enum { COUNT = 200000 };
    char name[128], error[PC5_ERROR];
    Pc5SteamStatus status;
    SteamFile *files = pc5_alloc(sizeof(*files) * COUNT);
    uint8_t *todo = pc5_alloc(COUNT);
    SteamManifest m = { .files = files, .file_count = COUNT };
    assert(files && todo);
    for (uint32_t i = 0; i < COUNT; i++) {
        snprintf(name, sizeof(name), "Game/content/region_%04u/item_%08u.bin", i / 256, i);
        files[i].path = path_copy(name);
    }
    depot_progress(job, 2, 3);
    pc5_steam_status(job, &status);
    assert(status.depots == 3 && status.depots_done == 2);
    clock_t begin = clock();
    assert(!merge(job, &m, error, sizeof(error)));
    printf("Merged %u unique Steam paths in %.2f CPU ms\n", COUNT, 1000.0 * (clock() - begin) / CLOCKS_PER_SEC);
    pc5_steam_status(job, &status);
    assert(status.entries_done == COUNT && status.entries == 3 * COUNT);
    for (uint32_t i = 0; i < COUNT; i++) assert(files[i].path);

    /* Two records match. One of the files is gone. Keep the other one. */
    pc5_free(files[0].path);
    files[0].path = path_copy("present");
    files[0].size = 3;
    char present[PC5_PATH];
    assert(!pc5_join(present, sizeof(present), job->folder, files[0].path));
    assert(!pc5_write_file(present, "new", 3));
    Pc5Buf buf = { 0 };
    LineSet kept;
    for (int i = 0; i < 2; i++)
        assert(!pc5_buf_printf(&buf, "%040u\t%llu\t%s\n", 0u, (unsigned long long)files[i].size, files[i].path));
    assert(!lineset_load(&kept, &buf));
    assert(compare_installed(job, &m, &kept, todo) == COUNT - 1);
    assert(!todo[0]);
    for (uint32_t i = 1; i < COUNT; i++) assert(todo[i]);
    pc5_steam_status(job, &status);
    assert(status.entries_done == COUNT * 2 && status.entries == 3 * COUNT);
    pc5_free(kept.slots);
    pc5_buf_free(&buf);

    Plan *plan = pc5_alloc(sizeof(*plan));
    SteamChunk chunk = { .original = 3 };
    assert(plan);
    plan->manifest.chunks = &chunk;
    files[0].chunks = 1;
    steam_sha1("new", 3, chunk.sha);
    assert(already_applied(job, plan, &files[0]));
    assert(!pc5_write_file(present, "old", 3));
    assert(!already_applied(job, plan, &files[0]));
    assert(!unlink(present));
    pc5_free(plan);
    pc5_steam_cancel(job);
    assert(merge(job, &m, error, sizeof(error)) == -1);
    for (uint32_t i = 0; i < COUNT; i++) pc5_free(files[i].path);
    pc5_free(files);
    pc5_free(todo);
}

int main(void)
{
    Pc5SteamJob job = { .update = 1, .lock = PTHREAD_MUTEX_INITIALIZER };
    pc5_copy(job.folder, sizeof(job.folder), "/tmp/pc5-plan-XXXXXX");
    assert(mkdtemp(job.folder));
    duplicate_paths(&job);
    journal();
    large_depot(&job);
    assert(!rmdir(job.folder));
    pthread_mutex_destroy(&job.lock);
    puts("Steam plan tests passed");
    return 0;
}

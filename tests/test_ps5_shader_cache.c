/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "util/pc5_telemetry.h"
#include "disk_cache.h"
#include "disk_cache_os.h"
#include "mesa_cache_db_multipart.h"
#include "u_debug.h"

static atomic_uint probes, writes;
static atomic_uint seeks, tells;
static atomic_uint searches;
static FILE *fail_seek, *fail_write;
static atomic_uint compressions;
static atomic_bool fail_flush, fail_stat;
static bool exclusive = true;
static int parts = 50;

int __real_stat(const char *path, struct stat *info);
size_t __real_fwrite(const void *buf, size_t size, size_t n, FILE *f);
int __real_fflush(FILE *f);
int __real_fseek(FILE *f, long offset, int whence);
long __real_ftell(FILE *f);

void *__real__mesa_hash_table_u64_search(struct hash_table_u64 *ht, uint64_t key);
void *__wrap__mesa_hash_table_u64_search(struct hash_table_u64 *ht, uint64_t key)
{
    atomic_fetch_add(&searches, 1);
    return __real__mesa_hash_table_u64_search(ht, key);
}

size_t __real_util_compress_deflate(const uint8_t *, size_t, uint8_t *, size_t);
size_t __wrap_util_compress_deflate(const uint8_t *data, size_t n, uint8_t *out, size_t capacity)
{
    atomic_fetch_add(&compressions, 1);
    return __real_util_compress_deflate(data, n, out, capacity);
}

int __wrap_stat(const char *path, struct stat *info)
{
    atomic_fetch_add(&probes, 1);
    if (atomic_exchange(&fail_stat, false)) {
        errno = EIO;
        return -1;
    }
    return __real_stat(path, info);
}

size_t __wrap_fwrite(const void *buf, size_t size, size_t n, FILE *f)
{
    atomic_fetch_add(&writes, 1);
    if (f == fail_write) {
        fail_write = NULL;
        errno = ENOSPC;
        return 0;
    }
    return __real_fwrite(buf, size, n, f);
}

int __wrap_fseek(FILE *f, long offset, int whence)
{
    atomic_fetch_add(&seeks, 1);
    if (f == fail_seek) {
        fail_seek = NULL;
        errno = EIO;
        return -1;
    }
    return __real_fseek(f, offset, whence);
}

long __wrap_ftell(FILE *f)
{
    atomic_fetch_add(&tells, 1);
    return __real_ftell(f);
}

int __wrap_fflush(FILE *f)
{
    if (atomic_exchange(&fail_flush, false)) {
        errno = ENOSPC;
        return EOF;
    }
    return __real_fflush(f);
}

bool debug_get_bool_option(const char *name, bool fallback)
{
    return !strcmp(name, "MESA_DISK_CACHE_DATABASE_EXCLUSIVE") ? exclusive : fallback;
}

int64_t debug_get_num_option(const char *name, int64_t fallback)
{
    return !strcmp(name, "MESA_DISK_CACHE_DATABASE_NUM_PARTS") ? parts : fallback;
}

typedef struct mesa_cache_db_multipart Cache;

static void open_cache(Cache *db, const char *root, unsigned part_bytes)
{
    if (mkdir(root, 0700))
        assert(errno == EEXIST);
    assert(mesa_cache_db_multipart_open(db, root));
    mesa_cache_db_multipart_set_size_limit(db, (uint64_t)parts * part_bytes);
}

static void key_for(cache_key key, unsigned n)
{
    memset(key, 0xA5, CACHE_KEY_SIZE);
    memcpy(key, &n, sizeof(n));
}

static bool put(Cache *db, unsigned n)
{
    cache_key key;
    key_for(key, n);
    return mesa_cache_db_multipart_entry_write(db, key, &n, sizeof(n));
}

static void expect(Cache *db, unsigned n, bool found)
{
    cache_key key;
    size_t size = 0;
    key_for(key, n);
    unsigned *value = mesa_cache_db_multipart_read_entry(db, key, &size);
    assert(found ? value && size == sizeof(n) && *value == n : !value);
    free(value);
}

static off_t file_size(const char *name)
{
    struct stat st;
    assert(!stat(name, &st));
    return st.st_size;
}

static void test_misses(void)
{
    Cache a = {0}, b = {0};
    open_cache(&a, "missing", 65536);
    fail_stat = true;
    expect(&a, 1, false);
    assert(probes == 50);
    expect(&a, 1, false);
    assert(probes == 51); /* EIO is retried, ENOENT is remembered. */
    probes = 0;
    for (int i = 0; i < 1000; i++)
        expect(&a, i, false);
    printf("Repeated misses (1000, 50 absent parts): %u stat calls\n", atomic_load(&probes));
    assert(!probes);

    cache_key key;
    key_for(key, 1);
    mesa_cache_db_multipart_entry_remove(&a, key);
    assert(access("missing/part0", F_OK) < 0 && errno == ENOENT);
    open_cache(&b, "missing", 65536);
    assert(put(&b, 1));
    expect(&a, 1, true);
    mesa_cache_db_multipart_close(&b);
    expect(&a, 1, true);
    key[CACHE_KEY_SIZE - 1] ^= 1;
    size_t size;
    assert(!mesa_cache_db_multipart_read_entry(&a, key, &size));
    mesa_cache_db_multipart_close(&a);

    exclusive = false;
    open_cache(&a, "shared", 65536);
    expect(&a, 1, false);
    open_cache(&b, "shared", 65536);
    assert(put(&b, 1));
    expect(&a, 1, true);
    assert(put(&b, 2));
    expect(&a, 2, true);
    key_for(key, 2);
    assert(!mesa_cache_db_multipart_has_verified_key(&a, key));
    mesa_cache_db_multipart_close(&b);
    mesa_cache_db_multipart_close(&a);
    exclusive = true;
}

/* A permutation keeps the hit and miss sets disjoint while spreading
 * the low bits of synthetic keys across the filter. */
static unsigned spread(unsigned n)
{
    n *= 0x9e3779b1u;
    n ^= n >> 16;
    return n * 0x85ebca6bu;
}

static void test_populated_misses(void)
{
    Cache db = {0};
    enum { entries = 5000, rounds = 1000 };
    parts = 4;
    unsigned limit = entries * (mesa_cache_db_file_entry_size() + sizeof(unsigned));
    open_cache(&db, "populated", limit);
    for (unsigned i = 1; i <= parts * entries; i++)
        assert(put(&db, spread(i)));
    for (unsigned run = 0; run < 2; run++) {
        for (unsigned i = 1; i <= parts * entries; i++)
            expect(&db, spread(i), true);
        searches = 0;
        for (unsigned i = 1; i <= rounds; i++)
            expect(&db, spread(parts * entries + i), false);
        printf("Populated misses (%u x %u, %s): %u index probes\n",
               rounds, parts, run ? "reopened" : "live", atomic_load(&searches));
        assert(searches < rounds * parts / 4);
        mesa_cache_db_multipart_close(&db);
        if (!run)
            open_cache(&db, "populated", limit);
    }
    parts = 50;
}

static void test_persistence(void)
{
    const char *data = "persist/part0/mesa_cache.db";
    const char *index = "persist/part0/mesa_cache.idx";
    Cache db = {0};
    open_cache(&db, "persist", 65536);
    assert(put(&db, 1)); /* Exclude lazy opening and validation. */
    seeks = tells = 0;
    for (unsigned n = 2; n <= 512; n++)
        assert(put(&db, n));
    printf("Owned appends (511): %u fseek, %u ftell calls\n", atomic_load(&seeks), atomic_load(&tells));
    assert(seeks <= 511 && !tells);
    mesa_cache_db_multipart_close(&db);

    open_cache(&db, "persist", 65536);
    writes = 0;
    cache_key key;
    key_for(key, 1);
    assert(!mesa_cache_db_multipart_has_verified_key(&db, key));
    unsigned value = 1;
    off_t original = file_size(data);
    key[CACHE_KEY_SIZE - 1] ^= 1;
    assert(mesa_cache_db_multipart_write_result(&db, key, &value, sizeof(value)) == MESA_DB_WRITE_FAILED);
    assert(!mesa_cache_db_multipart_has_verified_key(&db, key));
    key[CACHE_KEY_SIZE - 1] ^= 1;
    assert(mesa_cache_db_multipart_write_result(&db, key, &value, sizeof(value)) == MESA_DB_WRITE_DUPLICATE);
    assert(mesa_cache_db_multipart_has_verified_key(&db, key));
    assert(!writes && file_size(data) == original);
    for (unsigned n = 1; n <= 512; n++)
        expect(&db, n, true);
    assert(mesa_cache_db_multipart_has_verified_key(&db, key));
    key[CACHE_KEY_SIZE - 1] ^= 1; /* Same 64-bit hash and tag, different 160-bit key. */
    assert(!mesa_cache_db_multipart_has_verified_key(&db, key));
    printf("Warm hits (512): %u writes in lookups", atomic_load(&writes));
    assert(!writes);
    mesa_cache_db_multipart_close(&db);
    printf(", %u writes at close\n", atomic_load(&writes));
    assert(writes == 4);

    off_t data_end = file_size(data), index_end = file_size(index);
    /* A torn index record with orphan payload, then a partial payload. */
    FILE *f = fopen(index, "ab");
    assert(f && fputs("partial", f) >= 0 && !fclose(f));
    f = fopen(data, "ab");
    assert(f && fputs("orphan", f) >= 0 && !fclose(f));
    open_cache(&db, "persist", 65536);
    expect(&db, 512, true);
    assert(file_size(data) == data_end && file_size(index) == index_end);
    assert(put(&db, 513));
    mesa_cache_db_multipart_close(&db);
    assert(!truncate(data, data_end + 2));
    open_cache(&db, "persist", 65536);
    expect(&db, 513, false);
    expect(&db, 512, true);
    assert(file_size(data) == data_end && file_size(index) == index_end);
    fail_flush = true;
    assert(!put(&db, 513));
    mesa_cache_db_multipart_close(&db);
    open_cache(&db, "persist", 65536);
    expect(&db, 513, false);
    expect(&db, 512, true);
    assert(put(&db, 513));
    mesa_cache_db_multipart_close(&db);

    f = fopen(data, "r+b");
    assert(f && !fseek(f, -1, SEEK_END) && fputc(0x55, f) >= 0 && !fclose(f));
    open_cache(&db, "persist", 65536);
    key_for(key, 513);
    value = 513;
    assert(mesa_cache_db_multipart_write_result(&db, key, &value, sizeof(value)) == MESA_DB_WRITE_FAILED);
    assert(!mesa_cache_db_multipart_has_verified_key(&db, key));
    expect(&db, 513, false); /* CRC mismatch. */
    expect(&db, 512, true);
    assert(put(&db, 513));
    expect(&db, 513, true);
    mesa_cache_db_multipart_close(&db);
}

static void test_append_errors(void)
{
    cache_key first, next;
    key_for(first, 1);
    key_for(next, 2);
    unsigned value = 42;
    assert(!mkdir("append", 0700));
    for (int pass = 0; pass < 3; pass++) {
        struct mesa_cache_db db = {0};
        assert(mesa_cache_db_open_exclusive(&db, "append"));
        mesa_cache_db_set_size_limit(&db, UINT64_MAX);
        if (!pass)
            assert(mesa_cache_db_entry_write(&db, first, &value, sizeof(value), false) == MESA_DB_WRITE_OK);
        size_t size;
        unsigned *saved = mesa_cache_db_read_entry(&db, first, &size);
        assert(saved && size == sizeof(value) && *saved == value);
        free(saved);
        assert(!mesa_cache_db_read_entry(&db, next, &size));
        off_t data_end = db.cache.offset, index_end = db.index.offset;
        assert(file_size("append/mesa_cache.db") == data_end);
        assert(file_size("append/mesa_cache.idx") == index_end);
        if (pass == 2) {
            assert(mesa_cache_db_entry_write(&db, next, &value, sizeof(value), false) == MESA_DB_WRITE_OK);
            assert(db.cache.offset == file_size("append/mesa_cache.db"));
            assert(db.index.offset == file_size("append/mesa_cache.idx"));
        } else {
            /* Reject unrepresentable ends before touching either file. */
            off_t *offset = pass ? &db.index.offset : &db.cache.offset;
            *offset = LONG_MAX - 1;
            writes = seeks = 0;
            assert(mesa_cache_db_entry_write(&db, next, &value, sizeof(value), false) == MESA_DB_WRITE_FAILED);
            assert(db.alive && !writes && !seeks);
            *offset = pass ? index_end : data_end;

            /* Seek failure, then an orphan payload after an index write failure. */
            if (pass) fail_write = db.index.file;
            else fail_seek = db.cache.file;
            assert(mesa_cache_db_entry_write(&db, next, &value, sizeof(value), false) == MESA_DB_WRITE_FAILED);
            assert(!fail_write && !fail_seek && !db.alive);
            assert(db.cache.offset == data_end && db.index.offset == index_end);
        }
        mesa_cache_db_close(&db);
    }
}

static void check_exclusive(const char *path, bool held)
{
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    int result = flock(fd, LOCK_EX | LOCK_NB);
    if (held) assert(result < 0 && errno == EWOULDBLOCK);
    else assert(!result);
    assert(!close(fd));
}

static void test_file_slots(void)
{
    struct rlimit saved;
    assert(!getrlimit(RLIMIT_NOFILE, &saved));
    struct rlimit limit = saved;
    if (limit.rlim_cur > 128) limit.rlim_cur = 128;
    assert(!setrlimit(RLIMIT_NOFILE, &limit));
    Cache db[2] = {0};
    const unsigned bytes = mesa_cache_db_file_entry_size() + sizeof(unsigned);
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < 2; ++i) {
            parts = i ? 8 : 50;
            open_cache(&db[i], i ? "builtins" : "app", bytes);
            if (pass) {
                cache_key key;
                unsigned value = 4000;
                key_for(key, value);
                writes = 0;
                assert(mesa_cache_db_multipart_write_result(&db[i], key, &value, sizeof(value)) == MESA_DB_WRITE_DUPLICATE);
                assert(!writes);
            }
            for (int j = 0; j < parts; ++j) {
                if (!pass) assert(put(&db[i], 4000u + j));
                expect(&db[i], 4000u + j, true);
            }
        }
        unsigned open_count = 0;
        for (unsigned fd = 0; fd < limit.rlim_cur; ++fd)
            if (fcntl(fd, F_GETFD) >= 0) open_count++;
        assert(open_count >= 116 && open_count < 128);
        printf("58 exclusive cache parts: %u process descriptors including stdio, pass %d\n", open_count, pass);
        for (int i = 0; i < 2; ++i) mesa_cache_db_multipart_close(&db[i]);
    }
    assert(!setrlimit(RLIMIT_NOFILE, &saved));
    parts = 50;
}

static void test_lru(void)
{
    Cache db = {0};
    parts = 1;
    unsigned limit = 8 * (mesa_cache_db_file_entry_size() + sizeof(unsigned));
    open_cache(&db, "small", limit);
    for (unsigned n = 1; n <= 8; n++)
        assert(put(&db, n));
    expect(&db, 1, true);
    assert(put(&db, 9));
    cache_key survivor;
    key_for(survivor, 1);
    unsigned saved = 1;
    writes = 0;
    assert(mesa_cache_db_multipart_write_result(&db, survivor, &saved, sizeof(saved)) == MESA_DB_WRITE_DUPLICATE);
    assert(!writes);
    cache_key evicted;
    key_for(evicted, 2);
    assert(!mesa_cache_db_multipart_has_verified_key(&db, evicted));
    check_exclusive("small/part0/mesa_cache.db", true);
    check_exclusive("small/part0/mesa_cache.idx", true);
    expect(&db, 2, false);
    expect(&db, 1, true);
    expect(&db, 9, true);
    cache_key key;
    key_for(key, 9);
    assert(mesa_cache_db_multipart_has_verified_key(&db, key));
    mesa_cache_db_multipart_entry_remove(&db, key);
    assert(!mesa_cache_db_multipart_has_verified_key(&db, key));
    mesa_cache_db_multipart_close(&db);
    check_exclusive("small/part0/mesa_cache.db", false);
    check_exclusive("small/part0/mesa_cache.idx", false);
    open_cache(&db, "small", limit);
    expect(&db, 1, true);
    expect(&db, 9, false);
    mesa_cache_db_multipart_close(&db);
}

struct worker {
    Cache *db;
    unsigned start;
};

static void *exercise(void *arg)
{
    struct worker *w = arg;
    for (unsigned n = w->start; n < w->start + 100; n++) {
        assert(put(w->db, n));
        expect(w->db, n, true);
        expect(w->db, n + 1000, false);
    }
    return NULL;
}

static void test_contention(void)
{
    parts = 12;
    Cache db[2] = {0};
    pthread_t threads[8];
    struct worker args[8];
    for (unsigned i = 0; i < 2; i++)
        open_cache(&db[i], "threads", 8192);
    for (unsigned i = 0; i < 8; i++) {
        args[i] = (struct worker){ &db[i % 2], 100 * i };
        assert(!pthread_create(&threads[i], NULL, exercise, &args[i]));
    }
    for (unsigned i = 0; i < 8; i++)
        assert(!pthread_join(threads[i], NULL));
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned n = 0; n < 800; n++)
            expect(&db[i], n, true);
        mesa_cache_db_multipart_close(&db[i]);
    }
}

/* Keep job creation, compression, CRC, database access and cleanup intact.
 * Execute jobs synchronously so ownership and counters can be asserted. */
static void *transferred;
static unsigned submissions;
static bool fail_job, fail_keys;

void *__real_malloc(size_t n);
void *__wrap_malloc(size_t n)
{
    if (fail_job && n == sizeof(struct disk_cache_put_job)) {
        fail_job = false;
        return NULL;
    }
    if (fail_keys && n == 2 * sizeof(cache_key)) {
        fail_keys = false;
        return NULL;
    }
    return __real_malloc(n);
}

void util_queue_add_job(struct util_queue *queue, void *job, struct util_queue_fence *fence,
                        util_queue_execute_func run, util_queue_execute_func cleanup, size_t size)
{
    struct disk_cache_put_job *put_job = job;
    assert(put_job->cache && queue && fence && cleanup && size == put_job->size);
    assert(!transferred || put_job->data == transferred);
    submissions++;
    run(job, NULL, 0);
    cleanup(job, NULL, 0);
}

static void test_disk_jobs(void)
{
    static uint8_t driver_keys[] = { 1, 2, 3, 4, 5 };
    struct disk_cache disk = {
        .type = DISK_CACHE_DATABASE,
        .driver_keys_blob = driver_keys,
        .driver_keys_blob_size = sizeof(driver_keys),
    };
    parts = 2;
    open_cache(&disk.cache_db, "jobs", 1024 * 1024);
    cache_key key, glsl[2];
    key_for(glsl[0], 500);
    key_for(glsl[1], 501);
    struct cache_item_metadata metadata = { .type = CACHE_ITEM_TYPE_GLSL, .keys = glsl, .num_keys = 2 };
    size_t size = 0;
    key_for(key, 1);
    assert(!disk_cache_get(&disk, key, &size));
#if PC5_TELEMETRY
    disk_cache_ps5_enable_stats();
#endif
    assert(!disk_cache_get(&disk, key, &size));
    disk_cache_put_nocopy(&disk, key, malloc(32), 32, NULL);
    thrd_t thread;
    disk.cache_queue.threads = &thread;
    fail_job = true;
    disk_cache_put_nocopy(&disk, key, malloc(32), 32, NULL);
    assert(!fail_job && !submissions);
    fail_keys = true;
    disk_cache_put_nocopy(&disk, key, malloc(32), 32, &metadata);
    assert(!fail_keys && !submissions);

    uint8_t data[65537];
    uint32_t r = 1;
    for (unsigned i = 0; i < sizeof(data); i++) {
        r = 1664525u * r + 1013904223u;
        data[i] = r >> 24;
    }
    for (unsigned n = 1; n <= 4; n++) {
        key_for(key, n);
        disk.compression_disabled = n > 2;
        transferred = malloc(sizeof(data));
        assert(transferred);
        memcpy(transferred, data, sizeof(data));
        disk_cache_put_nocopy(&disk, key, transferred, sizeof(data), n % 2 ? &metadata : NULL);
        transferred = NULL;
        assert(submissions == n);
    }
    /* Exact duplicates across both job ownership modes bypass compression,
     * all directory probes and all writes, even with a full-size input. */
    unsigned before = atomic_load(&compressions);
    assert(before == 2);
    writes = probes = 0;
    disk.compression_disabled = false;
    key_for(key, 2);
    for (int i = 0; i < 128; i++)
        disk_cache_put(&disk, key, data, sizeof(data), NULL);
    transferred = malloc(sizeof(data));
    assert(transferred);
    memcpy(transferred, data, sizeof(data));
    disk_cache_put_nocopy(&disk, key, transferred, sizeof(data), NULL);
    transferred = NULL;
    assert(submissions == 133 && compressions == before && !writes && !probes);
    puts("129 duplicate jobs: zero deflates, file writes or stat calls");
    /* A failed append remains a failure. Never publish its key as a hit. */
    key_for(key, 5);
    fail_flush = true;
    disk_cache_put(&disk, key, data, sizeof(data), NULL);
    assert(!fail_flush && compressions == before + 1);
    assert(!mesa_cache_db_multipart_has_verified_key(&disk.cache_db, key));
    mesa_cache_db_multipart_close(&disk.cache_db);

    open_cache(&disk.cache_db, "jobs", 1024 * 1024);
    key_for(key, 2);
    writes = 0;
    disk.compression_disabled = false;
    disk_cache_put(&disk, key, data, sizeof(data), NULL);
    assert(!writes && mesa_cache_db_multipart_has_verified_key(&disk.cache_db, key));
    for (unsigned n = 1; n <= 4; n++) {
        key_for(key, n);
        disk.compression_disabled = n > 2;
        void *result = disk_cache_get(&disk, key, &size);
        assert(result && size == sizeof(data) && !memcmp(result, data, size));
        free(result);
    }
#if PC5_TELEMETRY
    disk_cache_ps5_report();
    disk_cache_ps5_report();
#endif
    mesa_cache_db_multipart_close(&disk.cache_db);
}

int main(void)
{
    test_misses();
    test_populated_misses();
    test_persistence();
    test_append_errors();
    test_file_slots();
    test_lru();
    test_contention();
    test_disk_jobs();
    puts("PS5 shader cache tests passed");
    return 0;
}

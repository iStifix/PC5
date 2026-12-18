/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t client_ptr_t, mem_size_t;
typedef unsigned obj_handle_t, data_size_t, HANDLE, NTSTATUS, SECTION_INFORMATION_CLASS;
typedef size_t SIZE_T;
typedef int BOOL;
#include "protocol.inc"

enum { FALSE, TRUE, SectionBasicInformation = 0, SectionImageInformation = 1 };
enum { SECTION_QUERY = 1, SECTION_MAP_WRITE = 2, SECTION_MAP_READ = 4,
       SEC_IMAGE = 0x1000000, SEC_FILE = 0x800000, SEC_RESERVE = 0x4000000,
       GENERIC_READ = 8, GENERIC_WRITE = 16, SIG_BLOCK, SIG_SETMASK };
enum { STATUS_INVALID_HANDLE = 1, STATUS_ACCESS_DENIED, STATUS_INFO_LENGTH_MISMATCH,
       STATUS_ACCESS_VIOLATION, STATUS_SECTION_NOT_IMAGE, STATUS_NOT_IMPLEMENTED };
typedef struct { void *BaseAddress; unsigned Attributes; struct { uint64_t QuadPart; } Size; }
    SECTION_BASIC_INFORMATION;
typedef struct { uint64_t base; unsigned entry; } SECTION_IMAGE_INFORMATION;
struct __server_request_info {
    union {
        union { struct request_header request_header; struct get_mapping_info_request get_mapping_info_request; } req;
        struct get_mapping_info_reply reply;
    } u;
    unsigned data_count;
    void *reply_data;
};
#define __PROSPERO__ 1
#define WINAPI
#define FIXME(...) ((void)0)
#define wine_server_obj_handle(h) (h)
#define SERVER_START_REQ(name) do { struct __server_request_info packet = {0}; \
    struct get_mapping_info_request *req = &packet.u.req.get_mapping_info_request; \
    const struct get_mapping_info_reply *reply = &packet.u.reply; \
    req->__header.req = REQ_get_mapping_info; do
#define SERVER_END_REQ while (0); } while (0)
#define DECL_HANDLER(name) static void req_##name(const struct name##_request *req, struct name##_reply *reply)
#define min(a,b) ((a) < (b) ? (a) : (b))
#define abort_thread(x) assert(0)

static struct thread_data { unsigned tid; } caller = {17};
static struct thread_data *get_thread_data(void) { return &caller; }
static client_ptr_t inprocess_teb(void) { return 73; }
typedef int sigset_t;
static sigset_t server_block_set = 1;
static int blocked, locked, refuse, deny, fail_mask;
static unsigned probes, transports, lookups, refs, allocations, handles;
static int pthread_sigmask(int op, sigset_t *set, sigset_t *old)
{
    if (op == SIG_BLOCK) {
        assert(set == &server_block_set && !blocked);
        if (fail_mask) return 1;
        *old = blocked;
        blocked = 1;
    } else {
        assert(op == SIG_SETMASK && blocked && !locked && !old);
        blocked = *set;
    }
    return 0;
}

static struct { int process; unsigned status, capacity, bytes; unsigned char data[256]; } thread = { .process = 9 };
#define current (&thread)
struct unicode_str { const char *str; unsigned len; };
static const struct unicode_str empty_str = {0};
static struct unicode_str get_nt_name(int fd) { assert(fd == 5); return (struct unicode_str){"NT", 2}; }
static int ps5_readonly_data(int fd) { return fd == 5; }
static const char *get_fd_unix_name(int fd) { assert(fd == 5); return "/file"; }
struct shared { int file; };
static struct shared shared = { 7 };
static struct mapping {
    mem_size_t size;
    unsigned flags, growable, ver_len, exp_len;
    int fd;
    struct pe_image_info image;
    const char *ver_res, *exp_name;
    struct shared *shared;
} section = {
    .size = UINT64_C(0x100005432), .flags = SEC_IMAGE, .fd = 5,
    .image = { .base = UINT64_C(0x140000000), .entry_point = 0xabcd },
    .ver_res = "VER", .ver_len = 3, .exp_name = "EXP", .exp_len = 3, .shared = &shared
};

static struct mapping *get_mapping_obj(int process, unsigned handle, unsigned access)
{
    assert(locked && process == 9 && access);
    ++lookups;
    if (handle != 4 || deny) {
        current->status = handle != 4 ? STATUS_INVALID_HANDLE : STATUS_ACCESS_DENIED;
        return NULL;
    }
    ++refs;
    return &section;
}
static void release_object(struct mapping *obj)
{
    assert(locked && obj == &section && refs == 1);
    --refs;
}
static unsigned alloc_handle(int process, int file, int access, int attributes)
{
    assert(process == 9 && file == 7 && access == (GENERIC_READ | GENERIC_WRITE) && !attributes);
    ++handles;
    return 42;
}
static unsigned get_reply_max_size(void) { return current->capacity; }
static void *set_reply_data_size(unsigned size)
{
    assert(size <= current->capacity && size <= sizeof(current->data));
    ++allocations;
    current->bytes = size;
    return current->data;
}
static void set_reply_data(const void *src, unsigned len) { memcpy(set_reply_data_size(len), src, len); }
static void *mem_append(void *ptr, const void *src, size_t size)
{
    memcpy(ptr, src, size);
    return (char *)ptr + size;
}
static void virtual_fill_image_information(const struct pe_image_info *pe, SECTION_IMAGE_INFORMATION *out)
{
    assert(!locked && !blocked);
    out->base = pe->base;
    out->entry = pe->entry_point;
}
static void wine_server_set_reply(void *packet, void *out, unsigned size)
{
    struct __server_request_info *info = packet;
    info->reply_data = out;
    info->u.req.request_header.reply_size = size;
}
static unsigned wine_server_call(void *packet);
static int (*call_server_direct)(unsigned, client_ptr_t, struct __server_request_info *);
#include "mapping.inc"

static unsigned dispatch(struct __server_request_info *info)
{
    struct get_mapping_info_request request = info->u.req.get_mapping_info_request;
    assert(!locked && !refs);
    locked = 1;
    current->capacity = request.__header.reply_size;
    current->bytes = current->status = 0;
    memset(&info->u.reply, 0, sizeof(info->u.reply));
    req_get_mapping_info(&request, &info->u.reply);
    info->u.reply.__header.error = current->status;
    info->u.reply.__header.reply_size = current->bytes;
    assert(!refs);
    locked = 0;
    if (current->bytes) memcpy(info->reply_data, current->data, current->bytes);
    return current->status;
}

static int direct(unsigned tid, client_ptr_t teb, struct __server_request_info *info)
{
    assert(tid == 17 && teb == 73 && blocked && !info->reply_data);
    assert(is_direct_request(REQ_get_mapping_info, info));
    ++probes;
    if (refuse) return 1;
    dispatch(info);
    assert(!current->bytes);
    return 0;
}

static unsigned wine_server_call(void *packet)
{
    struct __server_request_info *info = packet;
    assert(!blocked && !locked && info->reply_data);
    assert(info->u.req.request_header.reply_size == sizeof(struct pe_image_info));
    assert(!is_direct_request(REQ_get_mapping_info, info));
    ++transports;
    return dispatch(info);
}

static void check_shapes(void)
{
    for (unsigned mask = 0; mask < 16; ++mask) {
        struct __server_request_info info = {0};
        info.data_count = mask & 1;
        info.u.req.request_header.request_size = mask & 2;
        info.u.req.request_header.reply_size = mask & 4;
        info.u.req.get_mapping_info_request.access = SECTION_QUERY | (mask & 8 ? SECTION_MAP_READ : 0);
        assert(is_direct_request(REQ_get_mapping_info, &info) == !mask);
    }
}

static void check_transport(void)
{
    SECTION_BASIC_INFORMATION out;
    SECTION_IMAGE_INFORMATION image;
    size_t length = 777;

    call_server_direct = direct;
    assert(NtQuerySection(4, SectionBasicInformation, &out, 1, &length) == STATUS_INFO_LENGTH_MISMATCH);
    assert(NtQuerySection(4, SectionBasicInformation, NULL, sizeof(out), &length) == STATUS_ACCESS_VIOLATION);
    assert(NtQuerySection(4, 99, &out, sizeof(out), &length) == STATUS_NOT_IMPLEMENTED);
    assert(!probes && !lookups && !transports && length == 777);

    out.Attributes = 99;
    assert(NtQuerySection(8, SectionBasicInformation, &out, sizeof(out), &length) == STATUS_INVALID_HANDLE);
    deny = 1;
    assert(NtQuerySection(4, SectionBasicInformation, &out, sizeof(out), &length) == STATUS_ACCESS_DENIED);
    deny = 0;
    assert(out.Attributes == 99 && length == 777 && probes == 2 && lookups == 2 && !transports);

    assert(!NtQuerySection(4, SectionBasicInformation, &out, sizeof(out), &length));
    assert(out.Size.QuadPart == section.size && out.Attributes == SEC_IMAGE && !out.BaseAddress);
    assert(length == sizeof(out) && !blocked && !allocations && !handles && probes == 3);
    assert(!NtQuerySection(4, SectionImageInformation, &image, sizeof(image), &length));
    assert(image.base == section.image.base && image.entry == section.image.entry_point);
    assert(length == sizeof(image) && probes == 3 && transports == 1 && allocations == 1 && !handles);

    for (unsigned i = 0; i < 4; ++i) {
        refuse = i == 0;
        caller.tid = i == 1 ? 0 : 17;
        fail_mask = i == 2;
        call_server_direct = i == 3 ? NULL : direct;
        assert(!NtQuerySection(4, SectionBasicInformation, &out, sizeof(out), NULL));
        assert(out.Attributes == SEC_IMAGE && out.Size.QuadPart == section.size && !blocked);
    }
    assert(probes == 4 && transports == 5 && lookups == 8 && allocations == 5 && !handles);
    call_server_direct = direct;
}

static void check_variable_mapping(void)
{
    unsigned char data[256] = {0};
    struct __server_request_info info = {0};
    struct get_mapping_info_request *req = &info.u.req.get_mapping_info_request;
    req->handle = 4;
    req->access = SECTION_MAP_READ;
    wine_server_set_reply(&info, data, sizeof(data));
    assert(!is_direct_request(REQ_get_mapping_info, &info));
    assert(!dispatch(&info) && info.u.reply.shared_file == 42 && handles == 1);
    assert(info.u.reply.total == sizeof(section.image) + 8 && info.u.reply.ver_len == 3 && info.u.reply.name_len == 2);
    assert(!memcmp(data + sizeof(section.image), "VERNTEXP", 8));

    section.flags = SEC_FILE;
    section.growable = 1;
    section.shared = NULL;
    SECTION_BASIC_INFORMATION basic;
    SECTION_IMAGE_INFORMATION image;
    assert(!NtQuerySection(4, SectionBasicInformation, &basic, sizeof(basic), NULL));
    assert(basic.Attributes == SEC_FILE);
    assert(NtQuerySection(4, SectionImageInformation, &image, sizeof(image), NULL) == STATUS_SECTION_NOT_IMAGE);
    *req = (struct get_mapping_info_request){.handle = 4, .access = SECTION_MAP_READ};
    wine_server_set_reply(&info, data, sizeof(data));
    assert(!dispatch(&info) && info.u.reply.flags == (SEC_FILE | SEC_RESERVE));
    assert(!info.u.reply.total && !strcmp((char *)data, "/file") && handles == 1);
}

int main(void)
{
    check_shapes();
    check_transport();
    check_variable_mapping();
    assert(!locked && !refs && !blocked);
    puts("Basic section query, PE metadata, file path, permissions, refusal and reply ownership passed");
    return 0;
}

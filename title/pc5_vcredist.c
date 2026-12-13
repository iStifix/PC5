/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Visual C++ is opt-in. Only a completed installation in the selected
 * game's own prefix may contribute files to Wine's system directory. */
#include "pc5_vcredist.h"
#include "pc5_vc_package.h"
#include "pc5_i18n.h"
#include "pc5_library.h"
#include "pw_wine_library.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int directory(const char *path)
{
    struct stat st;
    return !lstat(path, &st) && S_ISDIR(st.st_mode);
}

/* Never use the default Windows, a profile alias or a linked directory.
 * The game files themselves may live on a different volume. */
static int game_path(const char *root, const char *id, Pc5Info *info, char *dir)
{
    char prefix[PC5_PATH];
    if (!root || !*root || !id || !*id || strlen(id) >= PC5_ID || !strcmp(id, "default") ||
        id[strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-_")] ||
        pc5_format(prefix, sizeof(prefix), "%s/prefixes/%s", root, id) || !directory(prefix) ||
        pc5_join(dir, PC5_PATH, prefix, "pc5") || !directory(dir) || pc5_info_read(root, id, info))
        return -1;
    return 0;
}

static int private_profile(const PwWineLibrary *library, const char *id)
{
    int found = 0;
    for (uint32_t i = 0; i < library->count; i++) {
        const PwWineLibraryEntry *entry = &library->entries[i];
        const PwAppProfile *app = &entry->profile.app;
        if (entry->status != PW_OK || strcmp(app->prefix, id)) continue;
        if (found || strcmp(app->id, id)) return 0;
        found = 1;
    }
    return found;
}

/* Only search the redistributable trees beside the selected executable or
 * its ancestors up to the game root. Never descend into sibling games. */
static int find_package(const char *dir, int bits, int depth, char *out)
{
    static const char *const folders[] = {
        "_CommonRedist", "CommonRedist", "_Redist", "Redist", "Redistributables",
        "vcredist", "Prerequisites", "Support", "Installer", "__Installer", "Extras"
    };
    const char *name = bits == 64 ? "VC_redist.x64.exe" : "VC_redist.x86.exe";
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;
    if (!d) return 0;
    while (!found && (e = readdir(d))) {
        const char *item = e->d_name;
        char file[PC5_PATH];
        struct stat st;
        if (item[0] == '.') continue;
        int package = !strcasecmp(item, name);
        if (!package) {
            if (depth >= 4) continue;
            if (!depth) {
                size_t i = 0;
                while (i < sizeof(folders) / sizeof(folders[0]) && strcasecmp(item, folders[i])) i++;
                if (i == sizeof(folders) / sizeof(folders[0])) continue;
            }
        }
        if (pc5_join(file, sizeof(file), dir, item) || lstat(file, &st)) continue;
        if (package && S_ISREG(st.st_mode) && pc5_vc_package_matches(bits, (uint64_t)st.st_size)) {
            pc5_copy(out, PC5_PATH, file);
            found = 1;
        } else if (!package && S_ISDIR(st.st_mode)) found = find_package(file, bits, depth + 1, out);
    }
    closedir(d);
    return found;
}

static int package_for(const char *root, const char *id, const Pc5Info *info, char *out)
{
    char dir[PC5_PATH];
    if (pc5_game_folder(root, id, dir, sizeof(dir)) || !directory(dir)) return 0;
    size_t base = strlen(dir);
    const char *part = info->exe;
    for (const char *slash; (slash = strchr(part, '/')); part = slash + 1) {
        size_t n = (size_t)(slash - part), len = strlen(dir);
        if (!n || (n == 1 && *part == '.') || (n == 2 && !memcmp(part, "..", 2)) ||
            len + n + 2 > sizeof(dir)) return 0;
        dir[len] = '/';
        memcpy(dir + len + 1, part, n);
        dir[len + n + 1] = 0;
        if (!directory(dir)) return 0;
    }
    for (;;) {
        if (find_package(dir, info->bits, 0, out)) return 1;
        if (strlen(dir) == base) return 0;
        *strrchr(dir, '/') = 0;
    }
}

/* The marker binds consent to the game and architecture. A copied marker
 * or a change from a 32-bit launcher to a 64-bit program cannot enable it. */
static int choice_path(const char *dir, int bits, char *path)
{
    return pc5_format(path, PC5_PATH, "%s/vc14-%d.txt", dir, bits);
}

static int read_choice(const char *dir, const char *id, int bits)
{
    char path[PC5_PATH], text[PC5_ID + 32];
    Pc5Buf data = { 0 };
    struct stat st;
    int state = PC5_VC_NONE;
    if (!choice_path(dir, bits, path) && !lstat(path, &st) && S_ISREG(st.st_mode) &&
        !pc5_read_file(path, &data, sizeof(text)) && data.len == strlen((char *)data.data)) {
        if (!pc5_format(text, sizeof(text), "wine %s %d\n", id, bits) && !strcmp((char *)data.data, text))
            state = PC5_VC_WINE;
        if (!pc5_format(text, sizeof(text), "14.51.36247 %s %d\n", id, bits) && !strcmp((char *)data.data, text))
            state = PC5_VC_MICROSOFT;
    }
    pc5_buf_free(&data);
    return state;
}

static int runtime_path(const char *dir, int bits, char *path)
{
    return pc5_format(path, PC5_PATH, "%s/vc14-%d", dir, bits);
}

static int complete(const char *dir, int bits)
{
    char file[PC5_PATH];
    struct stat st;
    if (!directory(dir)) return 0;
    for (const Pc5VcDll *dll = pc5_vc_dlls; dll->name; dll++) {
        uint32_t bytes = bits == 64 ? dll->x64 : dll->x86;
        if (!bytes) continue;
        if (pc5_format(file, sizeof(file), "%s/%s.dll", dir, dll->name) ||
            lstat(file, &st) || !S_ISREG(st.st_mode) || st.st_size != bytes) return 0;
    }
    return 1;
}

int pc5_vc_state(const char *root, const char *id)
{
    Pc5Info info;
    char dir[PC5_PATH], file[PC5_PATH];
    if (game_path(root, id, &info, dir)) return PC5_VC_NONE;
    int state = read_choice(dir, id, info.bits);
    if (state == PC5_VC_WINE) return state;
    if (state == PC5_VC_MICROSOFT)
        return !runtime_path(dir, info.bits, file) && complete(file, info.bits) ? state : PC5_VC_ASK;
    return package_for(root, id, &info, file) ? PC5_VC_ASK : PC5_VC_NONE;
}

/* Only remove files owned by our extractor, including interrupted writes. */
static int clear_runtime(const char *dir)
{
    char file[PC5_PATH];
    if (!pc5_exists(dir)) return 0;
    if (!directory(dir)) return -1;
    for (const Pc5VcDll *dll = pc5_vc_dlls; dll->name; dll++)
        for (int part = 0; part < 2; part++)
            if (pc5_format(file, sizeof(file), "%s/%s.dll%s", dir, dll->name, part ? ".part" : "") ||
                (unlink(file) && errno != ENOENT)) return -1;
    return rmdir(dir);
}

static int problem(char *error, size_t size, const char *why)
{
    pc5_copy(error, size, why);
    return -1;
}

int pc5_vc_choose(const char *root, const char *id, int choice, char *error, size_t size)
{
    Pc5Info info;
    char dir[PC5_PATH], marker[PC5_PATH], runtime[PC5_PATH], stage[PC5_PATH], file[PC5_PATH], text[PC5_ID + 32];
    const char *bad = N_("The Visual C++ package for this game is missing, damaged or unsupported.");
    const char *io = N_("Couldn't save the Visual C++ libraries for this game.");
    if (choice != PC5_VC_WINE && choice != PC5_VC_MICROSOFT) return problem(error, size, bad);
    if (game_path(root, id, &info, dir)) goto shared;
    PwWineLibrary *library = pc5_alloc(sizeof(*library));
    int own = library && pw_wine_library_load(library, root) == PW_OK && private_profile(library, id);
    pc5_free(library);
    if (!own) goto shared;
    if (choice_path(dir, info.bits, marker) || runtime_path(dir, info.bits, runtime) ||
        pc5_format(stage, sizeof(stage), "%s.new", runtime) ||
        pc5_format(text, sizeof(text), "%s %s %d\n", choice == PC5_VC_WINE ? "wine" : "14.51.36247", id, info.bits))
        return problem(error, size, io);
    if (choice == PC5_VC_MICROSOFT) {
        if (read_choice(dir, id, info.bits) == choice && complete(runtime, info.bits)) return 0;
        if (!package_for(root, id, &info, file)) return problem(error, size, bad);
        if (clear_runtime(stage) || mkdir(stage, 0777)) return problem(error, size, io);
        int result = pc5_vc_extract(file, info.bits, stage);
        if (result || clear_runtime(runtime) || rename(stage, runtime)) {
            clear_runtime(stage);
            return problem(error, size, result == -1 ? bad : io);
        }
    }
    /* The atomic marker is the commit point. No registry writes, no DLLs
     * beside the game or in the template. Uncommitted files are invisible. */
    if (pc5_format(file, sizeof(file), "%s.part", marker) || (unlink(file) && errno != ENOENT) ||
        pc5_write_file(marker, text, strlen(text))) {
        if (choice == PC5_VC_MICROSOFT) clear_runtime(runtime);
        return problem(error, size, io);
    }
    if (choice == PC5_VC_WINE) {
        clear_runtime(runtime);
        clear_runtime(stage);
    }
    return 0;
shared:
    return problem(error, size, N_("Visual C++ requires a private Windows folder for this game."));
}

int pc5_vc_launch(const char *root, const char *id, const PwWineLibrary *library,
                  char *overrides, size_t capacity, char *private_dlls, size_t size)
{
    Pc5Info info;
    char dir[PC5_PATH], runtime[PC5_PATH], names[256];
    size_t used = 0;
    if (!private_dlls || !size) return -1;
    private_dlls[0] = 0;
    if (!id || !library || !private_profile(library, id) || game_path(root, id, &info, dir) ||
        read_choice(dir, id, info.bits) != PC5_VC_MICROSOFT) return 0;
    if (runtime_path(dir, info.bits, runtime) || !complete(runtime, info.bits)) return -1;
    for (const Pc5VcDll *dll = pc5_vc_dlls; dll->name; dll++) {
        if (!(info.bits == 64 ? dll->x64 : dll->x86)) continue;
        if (pc5_format(names + used, sizeof(names) - used, "%s%s", used ? "," : "", dll->name)) return -1;
        used += strlen(names + used);
    }
    size_t base = strlen(overrides);
    if (base + !!base + used + sizeof("=n,b") > capacity ||
        pc5_format(private_dlls, size, "%s|,%s,", runtime, names)) {
        private_dlls[0] = 0;
        return -1;
    }
    snprintf(overrides + base, capacity - base, "%s%s=n,b", base ? ";" : "", names);
    return info.bits;
}

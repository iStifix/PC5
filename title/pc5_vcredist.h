/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC5_VCREDIST_H
#define PC5_VCREDIST_H
#include "pc5.h"

enum { PC5_VC_NONE, PC5_VC_ASK, PC5_VC_WINE, PC5_VC_MICROSOFT };

/* The decision belongs to the installed game's private Windows prefix. */
int pc5_vc_state(const char *root, const char *id);
int pc5_vc_choose(const char *root, const char *id, int choice, char *error, size_t size);

struct PwWineLibrary;
/* Resolve again in the game process, including direct starts from a home tile.
 * On success, extend the existing per-process overrides and supply the exact
 * prefix, architecture and DLL names for Wine's virtual system directory. */
int pc5_vc_launch(const char *root, const char *id, const struct PwWineLibrary *library,
                  char *overrides, size_t capacity, char *private_dlls, size_t size);

#endif

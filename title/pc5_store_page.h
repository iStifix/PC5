/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A Steam store card owns its text and thumbnail URLs. No account is required. */
#ifndef PC5_STORE_PAGE_H
#define PC5_STORE_PAGE_H
#include "pc5_cover.h"

enum { PC5_STORE_SHOTS = 5 };

typedef struct Pc5StorePage {
    uint32_t appid;
    char description[1536], genres[256], release_date[96], languages[1024];
    int metacritic, shot_count;     /* Metacritic score 1..100, or zero if absent */
    char shots[PC5_STORE_SHOTS][512];
} Pc5StorePage;

/* Parse an install's background.txt, never a number from an arbitrary
 * profile name. A chosen store ID or a verified Steam artwork URL can
 * identify the card even if the online client is disabled. */
uint32_t pc5_store_artwork_appid(const char *root, const char *prefix);

/* One public search. Only a unique, exact normalized title is accepted.
 * The profile slug is a fallback for installations without a usable title. */
uint32_t pc5_store_find_app(const char *title, const char *profile, const char *locale, const Pc5Http *http);

/* A public GET on the caller's worker and at most one US catalogue lookup
 * for missing data in a valid reply. Both use the requested PC5 language.
 * Returns 0 on usable data, -1 with a cleared card on failure. */
int pc5_store_page_fetch(uint32_t appid, const char *locale, const Pc5Http *http, Pc5StorePage *out);

#endif

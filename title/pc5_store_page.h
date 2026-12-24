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

/* One synchronous public GET on the caller's worker, with the transport's
 * timeout. locale is a PC5 language code. Missing fields are empty.
 * Returns 0 on usable data, -1 with a cleared card on failure. */
int pc5_store_page_fetch(uint32_t appid, const char *locale, const Pc5Http *http, Pc5StorePage *out);

#endif

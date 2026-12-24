/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "pc5_lsfg_pack.h"
int main(int argc, char **argv)
{
    struct pc5_ls_graph g;
    assert(!pc5_ls_open(&g, NULL, 0, 0, 0));
    if (argc == 1) return 0;
    FILE *fp = fopen(argv[1], "rb");
    assert(fp && !fseek(fp,0,SEEK_END));
    long bytes = ftell(fp);
    assert(bytes > 0 && bytes <= 4*1024*1024);
    rewind(fp);
    unsigned char *buf = (unsigned char *)malloc(bytes);
    assert(buf && fread(buf,1,bytes,fp) == (size_t)bytes && !fclose(fp));
    const unsigned size[][2] = {{1920,1080},{2560,1440},{3840,2160}};
    for (unsigned i = 0; i < 3; ++i) {
        assert(pc5_ls_open(&g,buf,bytes,size[i][0],size[i][1]));
        assert(g.phase == 20 && g.count == (i == 2 ? 256 : 231));
        unsigned roles[5] = {0};
        for (unsigned j=0;j<g.count;++j) {
            assert(g.images[j].role<5 && g.images[j].format<5);
            ++roles[g.images[j].role];
        }
        for (unsigned j=1;j<5;++j) assert(roles[j] == 1);
        for (unsigned k=0;k<2;++k) {
            assert(g.real[k].count==(i == 2 ? 332u : 300u) && g.added[k].count==1);
            for (unsigned p=0;p<g.real[k].count;++p) {
                const struct pc5_ls_pass *pass=g.real[k].passes+p;
                for (unsigned b=0;b<pass->count;++b)
                    assert(pass->binds[b].kind!=1 || g.images[pass->binds[b].image].role!=4);
            }
        }
    }
    assert(!pc5_ls_open(&g,buf,bytes,1280,720));
    assert(!pc5_ls_open(&g,buf,bytes-1,1920,1080));
    assert(!pc5_ls_open(&g,buf+1,bytes-1,1920,1080));
    buf[bytes-1] ^= 1;
    assert(!pc5_ls_open(&g,buf,bytes,1920,1080));
    free(buf);
    puts("LSFG 4 pack passed 32 shaders, three resolutions, state pairs, roles, corruption and unsupported size");
    return 0;
}

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static uint32_t IMG_DIAC[297];

static void img_diac_load(void)
{
    FILE* f = fopen("tests/corpus/kitty/rowcolumn-diacritics.txt", "r");
    char line[512];
    unsigned n = 0;
    while (f && fgets(line, sizeof line, f)) {
        char* end;
        unsigned long cp;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        cp = strtoul(line, &end, 16);
        if (end == line || *end != ';' || n >= 297 || cp > 0x10FFFF)
            break;
        IMG_DIAC[n++] = (uint32_t)cp;
    }
    if (!f || !feof(f) || n != 297) {
        fprintf(stderr, "cannot read the 297 pinned diacritics from tests/corpus/kitty (run from the repository root): %u\n", n);
        abort();
    }
    fclose(f);
}

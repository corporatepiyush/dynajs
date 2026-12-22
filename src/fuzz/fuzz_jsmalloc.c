#include "dynajs.h"
#include "tests/lib/dyn-jsmalloc-model.h"

#define FZ_COVER_ENGINE 1

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static jm_t* held[2];
    static unsigned runs;
    jm_t* m;
    int mode;
    if (size < 1)
        return 0;
    mode = data[0] & 1;
    if (!held[mode])
        held[mode] = jm_open(mode);
    m = held[mode];
    jm_ops(m, data + 1, size - 1);
    jm_reset(m);
    if (++runs % 2048 == 0) {
        for (mode = 0; mode < 2; mode++)
            if (held[mode]) {
                jm_close(held[mode]);
                held[mode] = NULL;
            }
    }
    return 0;
}

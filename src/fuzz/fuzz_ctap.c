#include <stddef.h>
#include <stdint.h>

#include "../../tests/lib/dyn-ctap-run.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 1 || size > 16384)
        return 0;
    ct_run(data, size);
    return 0;
}

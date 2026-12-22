#include "../dyn-ftpk.h"
#include "../simdk/simdk.h"

#include <string.h>

int ftpk_utf8_valid(const uint8_t* p, size_t n)
{
    simd_init();
    return simd.validate_utf8(p, n) >= n;
}

int ftpk_path_resolve(const char* cwd, size_t cwdn, const uint8_t* arg, size_t argn, char* out, size_t cap, size_t* outn)
{
    size_t o = 0, i, s;
    int pass;
    if (cap < 2 || !cwdn || cwd[0] != '/')
        return FTPK_EBAD;
    for (i = 0; i < argn; i++)
        if (arg[i] < 0x20 || arg[i] == 0x7F)
            return FTPK_EBAD;
    if (!ftpk_utf8_valid(arg, argn))
        return FTPK_EBAD;
    out[o++] = '/';
    for (pass = argn && arg[0] == '/' ? 1 : 0; pass < 2; pass++) {
        const uint8_t* p = pass ? arg : (const uint8_t*)cwd;
        size_t n = pass ? argn : cwdn;
        i = 0;
        while (i < n) {
            while (i < n && p[i] == '/')
                i++;
            s = i;
            while (i < n && p[i] != '/')
                i++;
            if (i == s || (i - s == 1 && p[s] == '.'))
                continue;
            if (i - s == 2 && p[s] == '.' && p[s + 1] == '.') {
                if (o == 1)
                    return FTPK_EESCAPE;
                o--;
                while (o > 1 && out[o - 1] != '/')
                    o--;
                if (o > 1)
                    o--;
                continue;
            }
            if (i - s > FTPK_NAME_MAX)
                return FTPK_ELONG;
            if (o > 1) {
                if (o + 1 >= cap)
                    return FTPK_ELONG;
                out[o++] = '/';
            }
            if (o + (i - s) >= cap)
                return FTPK_ELONG;
            memcpy(out + o, p + s, i - s);
            o += i - s;
        }
    }
    out[o] = 0;
    *outn = o;
    return FTPK_OK;
}

size_t ftpk_path_base(const char* p, size_t n)
{
    size_t i = n;
    while (i > 0 && p[i - 1] != '/')
        i--;
    return i;
}

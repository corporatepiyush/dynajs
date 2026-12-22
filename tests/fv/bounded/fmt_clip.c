// dyn_fmt_clip (src/core/dyn-fmt.h): "%s" of a <=5 char string into n<=8 bytes is NUL-terminated, a prefix of the text, of length min(len, n-1); n=0 writes nothing.
// formal: tools=esbmc
// CBMC is not run: its vsnprintf model leaves the destination unterminated (a model gap, the real vsnprintf terminates).
// formal: unwind=12
// formal: esbmc-unwind=12
// formal: timeout=300
#include "formal.h"
#include <core/dyn-fmt.h>

int main(void)
{
    char s[6], buf[9];
    size_t n = nondet_size_t(), i, len, want;

    for (i = 0; i < 5; i++)
        s[i] = nondet_char();
    s[5] = '\0';
    for (i = 0; i < sizeof buf; i++)
        buf[i] = 'Z';
    ASSUME(n <= 8);
    len = strlen(s);
    dyn_fmt_clip(buf, n, "%s", s);
    if (n == 0) {
        assert(buf[0] == 'Z');
        return 0;
    }
    want = len < n - 1 ? len : n - 1;
    for (i = 0; i < n && buf[i]; i++)
        ;
    assert(i == want);
    assert(memcmp(buf, s, want) == 0);
    return 0;
}

// resp_int, any bytes, spans of up to 6 bytes: syntax verdicts, value and untouched output on error.
// formal: unwind=8
// formal: esbmc-unwind=8
// formal: define=DIGITS=0 MAXLEN=6
// formal: timeout=180
#include "resp_int.inc"

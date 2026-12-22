#include "../dyn-tty.h"

void dyn_tty_raw_attrs(const struct termios* in, struct termios* out, int isig)
{
    *out = *in;
    out->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    out->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | IEXTEN);
    if (isig)
        out->c_lflag |= (tcflag_t)ISIG;
    else
        out->c_lflag &= ~(tcflag_t)ISIG;
    out->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    out->c_cflag |= (tcflag_t)CS8;
    out->c_cc[VMIN] = 1;
    out->c_cc[VTIME] = 0;
}

// covers: c:src/modules/jobqueue/jobqueue-module.c -- a second close() that fails to allocate does not reopen the queue
#include "../lib/dyn-oomat.h"

#include <unistd.h>

static const char* const script =
    "const J = await import('dyna:jobqueue');\n"
    "let reached = 0; const bad = [];\n"
    "for (let n = 1; n <= 40; n++) {\n"
    "    const q = new J.JobQueue(':memory:');\n"
    "    const first = q.close();\n"
    "    let threw = false, second;\n"
    "    __failAt(n);\n"
    "    try { second = q.close(); } catch { threw = true; }\n"
    "    __failAt(0);\n"
    "    if (threw) reached++;\n"
    "    if (!q.closed) bad.push('closed is false at ' + n);\n"
    "    let refused = false;\n"
    "    try { q.add('x').catch(() => {}); } catch (e) { refused = e instanceof TypeError; }\n"
    "    if (!refused) bad.push('add() taken at ' + n);\n"
    "    await first; if (second) await second.catch(() => {});\n"
    "}\n"
    "globalThis.__report = (reached && !bad.length ? 'ok' : 'FAIL') + ' reached=' + reached + ' ' + bad.slice(0, 4).join('; ');\n";

int main(void)
{
    alarm(900);
    return oomat_run("jobqueue close twice", script, NULL, 0);
}

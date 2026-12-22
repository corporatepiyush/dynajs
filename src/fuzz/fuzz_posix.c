#include "dynajs.h"
#include "dyna-nat.h"
#include "src/fuzz/fuzz_common.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static fz_env_t env;

void js_str_atom_unpin_all(JSRuntime* rt);

static const char SRC[] =
    "import * as P from 'dyna:posix';\n"
    "const bad = m => { throw new Error('oracle: ' + m); };\n"
    "const NUMS = [0, 1, 2, 3, 7, 63, 64, -0, -1, 0.5, 1.5, NaN, Infinity, -Infinity, 2 ** 53, 2 ** 53 + 2, 1e300, undefined];\n"
    "const BADFD = [-1, 2 ** 31, 0.5, NaN, Infinity, 1e300];\n"
    "const isInt = v => typeof v === 'number' && Number.isInteger(v);\n"
    "const argErr = e => e instanceof RangeError || e instanceof TypeError;\n"
    "const want = (n, off, len) => {\n"
    "    if (off !== undefined && !(isInt(off) && off >= 0 && off <= n)) return null;\n"
    "    const o = off === undefined ? 0 : off;\n"
    "    if (len !== undefined && !(isInt(len) && len >= 0 && len <= n - o)) return null;\n"
    "    return [o, len === undefined ? n - o : len];\n"
    "};\n"
    "globalThis.__fz = (ab) => {\n"
    "    const b = new Uint8Array(ab);\n"
    "    let i = 0;\n"
    "    const u8 = () => (i < b.length ? b[i++] : 0);\n"
    "    const num = () => NUMS[u8() % NUMS.length];\n"
    "    const [r, w] = P.pipe();\n"
    "    const open = [r, w], dups = [];\n"
    "    let q = [];\n"
    "    const hostile = (v) => ({ valueOf() { P.write(w, Uint8Array.of(90)); q.push(90); return v; } });\n"
    "    const drainCheck = () => {\n"
    "        if (!q.length) return;\n"
    "        const buf = new Uint8Array(q.length);\n"
    "        let got = 0;\n"
    "        while (got < q.length) { const c = P.read(r, buf, got); if (c <= 0) bad('pipe read returned ' + c + ' with bytes pending'); got += c; }\n"
    "        for (let k = 0; k < q.length; k++) if (buf[k] !== q[k]) bad('pipe bytes differ from the model at ' + k);\n"
    "        q = [];\n"
    "    };\n"
    "    try {\n"
    "        if (P.isatty(r) || P.isatty(w)) bad('a pipe end is a tty');\n"
    "        for (let ops = 0; i < b.length && ops < 64; ops++) {\n"
    "            const op = u8() % 9;\n"
    "            if (op <= 1) {\n"
    "                const n = Math.min(u8() % 48, b.length - i), src = b.slice(i, i + n);\n"
    "                i += n;\n"
    "                const m = u8(), view = m & 16;\n"
    "                const off = m & 1 ? num() : undefined, len = m & 2 ? num() : undefined;\n"
    "                const pre = view ? new Uint8Array(n + 3) : null;\n"
    "                if (pre) pre.set(src, 2);\n"
    "                const data = view ? pre.subarray(2, 2 + n) : src;\n"
    "                const ex = want(n, off, len);\n"
    "                const hz = m & 4 && ex && off !== undefined;\n"
    "                if (q.length + n + 1 > 8192) continue;\n"
    "                const args = [w, data, hz ? hostile(off) : off, len];\n"
    "                if (len === undefined) args.length = off === undefined && !hz ? 2 : 3;\n"
    "                let c;\n"
    "                try { c = P.write(...args); }\n"
    "                catch (e) { if (ex) bad('write threw on valid arguments: ' + e); if (!argErr(e)) bad('write threw a non-argument error: ' + e); continue; }\n"
    "                if (!ex) bad('write accepted offset ' + off + ' length ' + len + ' on ' + n + ' bytes');\n"
    "                if (c !== ex[1]) bad('pipe write count ' + c + ' != ' + ex[1]);\n"
    "                for (let k = 0; k < c; k++) q.push(data[ex[0] + k]);\n"
    "            } else if (op === 2) {\n"
    "                const n = u8() % 24;\n"
    "                let s = '';\n"
    "                for (let k = 0; k < n; k++) { const c = u8(); s += String.fromCharCode(c & 128 ? 0x80 + (c & 0x7f) * 3 : c & 0x7f); }\n"
    "                const enc = new TextEncoder().encode(s);\n"
    "                if (q.length + enc.length > 8192) continue;\n"
    "                const c = P.write(w, s);\n"
    "                if (c !== enc.length) bad('string write count ' + c + ' != UTF-8 length ' + enc.length);\n"
    "                for (const x of enc) q.push(x);\n"
    "            } else if (op === 3) {\n"
    "                const m = u8(), size = 1 + (u8() % 48);\n"
    "                const off = m & 1 ? num() : undefined, len = m & 2 ? num() : undefined;\n"
    "                const store = new Uint8Array(size + 4).fill(0xaa), buf = m & 16 ? store.subarray(2, 2 + size) : new Uint8Array(size).fill(0xaa);\n"
    "                const ex = want(size, off, len);\n"
    "                if (ex && ex[1] > 0 && !q.length) continue;\n"
    "                const hz = m & 4 && ex && off !== undefined && q.length + 1 <= 8192;\n"
    "                const args = [r, buf, hz ? hostile(off) : off, len];\n"
    "                if (len === undefined) args.length = off === undefined && !hz ? 2 : 3;\n"
    "                let c;\n"
    "                try { c = P.read(...args); }\n"
    "                catch (e) {\n"
    "                    if (ex) bad('read threw on valid arguments: ' + e);\n"
    "                    if (!argErr(e)) bad('read threw a non-argument error: ' + e);\n"
    "                    for (const x of buf) if (x !== 0xaa) bad('a refused read wrote into the buffer');\n"
    "                    continue;\n"
    "                }\n"
    "                if (!ex) bad('read accepted offset ' + off + ' length ' + len + ' on ' + size + ' bytes');\n"
    "                if (c < (ex[1] ? 1 : 0) || c > Math.min(ex[1], q.length)) bad('read count ' + c + ' outside 1..min(' + ex[1] + ', ' + q.length + ')');\n"
    "                for (let k = 0; k < buf.length; k++) {\n"
    "                    const inside = k >= ex[0] && k < ex[0] + c;\n"
    "                    if (inside ? buf[k] !== q[k - ex[0]] : buf[k] !== 0xaa) bad('read byte ' + k + (inside ? ' differs from the model' : ' outside the range was written'));\n"
    "                }\n"
    "                if (m & 16 && (store[0] !== 0xaa || store[1] !== 0xaa || store[size + 2] !== 0xaa || store[size + 3] !== 0xaa)) bad('read wrote outside the view');\n"
    "                q = q.slice(c);\n"
    "            } else if (op === 4) {\n"
    "                if (dups.length >= 4) continue;\n"
    "                const d = P.dup(w);\n"
    "                if (!isInt(d) || d < 3 || open.includes(d)) bad('dup returned ' + d);\n"
    "                dups.push(d); open.push(d);\n"
    "            } else if (op === 5) {\n"
    "                const fd = dups.length ? dups[u8() % dups.length] : w;\n"
    "                const n = Math.min(u8() % 16, b.length - i), src = b.slice(i, i + n);\n"
    "                i += n;\n"
    "                if (q.length + n > 8192) continue;\n"
    "                if (P.write(fd, src) !== n) bad('write through a dup was short');\n"
    "                for (const x of src) q.push(x);\n"
    "            } else if (op === 6) {\n"
    "                if (!dups.length) continue;\n"
    "                const d = dups.pop();\n"
    "                open.splice(open.indexOf(d), 1);\n"
    "                P.close(d);\n"
    "                let e = null;\n"
    "                try { P.write(d, 'x'); } catch (x) { e = x; }\n"
    "                if (!(e instanceof P.PosixError) || e.code !== 'EBADF' || e.syscall !== 'write') bad('write to a closed fd is not EBADF: ' + e);\n"
    "            } else if (op === 7) {\n"
    "                const k = u8();\n"
    "                let e = null;\n"
    "                let res;\n"
    "                try { res = k & 1 ? P.seek(r, num() || 0) : P.read(r, new Uint8Array(4), 0, 0, k & 2 ? 0 : 5n); } catch (x) { e = x; }\n"
    "                if (!e && !(!(k & 1) && res === 0)) bad('seek/pread on a pipe did not fail: ' + res);\n"
    "                if (e && !(e instanceof P.PosixError || argErr(e))) bad('seek/pread on a pipe threw ' + e);\n"
    "                if (e instanceof P.PosixError && e.code !== 'ESPIPE') bad('seek/pread on a pipe: ' + e.code);\n"
    "                const fd = BADFD[k % BADFD.length];\n"
    "                let f = null;\n"
    "                try { P.write(fd, 'x'); } catch (x) { f = x; }\n"
    "                if (!(f instanceof RangeError)) bad('write to fd ' + fd + ' is not a RangeError: ' + f);\n"
    "            } else {\n"
    "                const en = num();\n"
    "                let e = null, s = null;\n"
    "                try { s = P.strerror(en); } catch (x) { e = x; }\n"
    "                if (e ? !argErr(e) : typeof s !== 'string' || !s.length) bad('strerror(' + en + ')');\n"
    "                if (isInt(en) && en >= 0 && en < 200) {\n"
    "                    const pe = new P.PosixError(en, 'op', 'p');\n"
    "                    if (!(pe instanceof Error) || pe.errno !== en || pe.syscall !== 'op' || pe.path !== 'p' || typeof pe.code !== 'string' || !pe.code.length) bad('PosixError fields for ' + en);\n"
    "                }\n"
    "            }\n"
    "        }\n"
    "        drainCheck();\n"
    "    } finally {\n"
    "        for (const fd of open) { try { P.close(fd); } catch (e) {} }\n"
    "    }\n"
    "};\n";

static void init(JSContext* ctx)
{
    JSValue v;
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0)
        fz_fail("js_nat_init_all");
#endif
    v = JS_Eval(ctx, SRC, sizeof SRC - 1, "<posix-fuzz>", JS_EVAL_TYPE_MODULE);
    fuzz_drain_or_abort(ctx, v);
    JS_FreeValue(ctx, v);
}

static void oracle_check(JSContext* ctx)
{
    JSValue x = JS_GetException(ctx);
    const char* m = JS_ToCString(ctx, x);
    if (m && !strncmp(m, "Error: oracle: ", 15)) {
        fprintf(stderr, "oracle: %s\n", m + 15);
        abort();
    }
    if (m)
        JS_FreeCString(ctx, m);
    JS_Throw(ctx, x);
}

static void run(fz_env_t* e, const uint8_t* data, size_t size)
{
    JSContext* ctx = e->ctx[0];
    JSValue g, f, r, a;
    fz_arm(500000000u, 0);
    g = JS_GetGlobalObject(ctx);
    f = JS_GetPropertyStr(ctx, g, "__fz");
    JS_FreeValue(ctx, g);
    if (JS_IsException(f))
        abort();
    a = JS_NewArrayBufferCopy(ctx, data, size);
    r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&a);
    if (JS_IsException(r))
        oracle_check(ctx);
    fz_settle(ctx, r, NULL);
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, f);
    js_str_atom_unpin_all(e->rt);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size <= 4096)
        fz_one(&env, data, size);
    return 0;
}

int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    fz_args(*argc, *argv);
    fz_env_open(&env, 1, 256, init, run);
    return 0;
}

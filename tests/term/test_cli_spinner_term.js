// covers: dyna:cli.Spinner
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_cli_spinner_term");
import { StyleText, Styles, IsTTY, Columns, ColorDepth,
         prompt, confirm, select, keypress, ProgressBar, Spinner, Table } from "dyna:cli";

import * as file from "dyna:file";
import { removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

let n = 0, fails = 0;
function assert(c, msg) { n++; if (!c) { fails++; print("FAIL: " + msg); } }
function eq(a, b, msg) {
    assert(a === b, msg + " (got " + JSON.stringify(a) + ", want " + JSON.stringify(b) + ")");
}
function throws(fn, msg) {
    let t = false;
    try { fn(); } catch (e) { t = true; }
    assert(t, msg);
}
const E = "\x1B[";

const PIN_FC = sys.getEnv("FORCE_COLOR");
const PIN_NC = sys.getEnv("NO_COLOR");
sys.setEnv("FORCE_COLOR", "1");

const TABLE = [
    ["reset", "0m", "0m"],
    ["bold", "1m", "22m"],
    ["dim", "2m", "22m"],
    ["italic", "3m", "23m"],
    ["underline", "4m", "24m"],
    ["blink", "5m", "25m"],
    ["inverse", "7m", "27m"],
    ["hidden", "8m", "28m"],
    ["strikethrough", "9m", "29m"],
    ["doubleunderline", "21m", "24m"],
    ["black", "30m", "39m"],
    ["red", "31m", "39m"],
    ["green", "32m", "39m"],
    ["yellow", "33m", "39m"],
    ["blue", "34m", "39m"],
    ["magenta", "35m", "39m"],
    ["cyan", "36m", "39m"],
    ["white", "37m", "39m"],
    ["bgBlack", "40m", "49m"],
    ["bgRed", "41m", "49m"],
    ["bgGreen", "42m", "49m"],
    ["bgYellow", "43m", "49m"],
    ["bgBlue", "44m", "49m"],
    ["bgMagenta", "45m", "49m"],
    ["bgCyan", "46m", "49m"],
    ["bgWhite", "47m", "49m"],
    ["framed", "51m", "54m"],
    ["overlined", "53m", "55m"],
    ["gray", "90m", "39m"],
    ["grey", "90m", "39m"],
    ["redBright", "91m", "39m"],
    ["greenBright", "92m", "39m"],
    ["yellowBright", "93m", "39m"],
    ["blueBright", "94m", "39m"],
    ["magentaBright", "95m", "39m"],
    ["cyanBright", "96m", "39m"],
    ["whiteBright", "97m", "39m"],
    ["bgGray", "100m", "49m"],
    ["bgGrey", "100m", "49m"],
    ["bgRedBright", "101m", "49m"],
    ["bgGreenBright", "102m", "49m"],
    ["bgYellowBright", "103m", "49m"],
    ["bgBlueBright", "104m", "49m"],
    ["bgMagentaBright", "105m", "49m"],
    ["bgCyanBright", "106m", "49m"],
    ["bgWhiteBright", "107m", "49m"],
];
function getenv_maybe(k) {
    const v = sys.getEnv(k);
    return v === undefined ? null : v;
}
function restore_env(k, v) {
    if (v === null) sys.unsetEnv(k); else sys.setEnv(k, v);
}
const TMPD = sys.getEnv("TMPDIR") || "/tmp";
const TMPN = "dj_e3_term_" + sys.pid();
function withIO(data, fn) {
    const pin = TMPD + "/" + TMPN + ".in", pout = TMPD + "/" + TMPN + ".out";
    if (typeof data === "string") {
        file.writeFile(pin, data);
    } else {
        const fd = posix.open(pin, posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o644);
        posix.write(fd, new Uint8Array(data).buffer);
        posix.close(fd);
    }
    const fo = posix.open(pout, posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o666);
    const fi = posix.open(pin, posix.O_RDONLY);
    const sin = posix.dup(0), sout = posix.dup(1);
    posix.dup2(fi, 0);
    posix.dup2(fo, 1);
    let r, err;
    try { r = fn(); } catch (e) { err = e; }
    posix.dup2(sin, 0); posix.dup2(sout, 1);
    posix.close(sin); posix.close(sout); posix.close(fi); posix.close(fo);
    const out = file.readFile(pout);
    removeQuiet(pin); removeQuiet(pout);
    if (err) throw err;
    return { result: r, out: out };
}
function keys(inp, n) {
    return withIO(inp, () => {
        const out = [];
        for (let i = 0; i < n; i++) {
            const k = keypress();
            if (k === null) { out.push("EOF"); break; }
            out.push(k);
        }
        return out;
    }).result;
}

__kitS.section("r| workx1b", () => {
    const r = withIO("", () => {
        const s = new Spinner({ text: "work" });
        s.start().tick().tick().tick().tick();
        s.stop("done");
    });
    eq(r.out,
       "\r| work\x1b[K\r/ work\x1b[K\r- work\x1b[K\r\\ work\x1b[K\r| work\x1b[K\rdone\x1b[K\n",
       "the four frames cycle on one cleared line and stop leaves the final text");
});

__kitS.section("r| x1b[Krx1b[K", () => {
    const r = withIO("", () => {
        const s = new Spinner();
        s.start();
        s.stop();
    });
    eq(r.out, "\r| \x1b[K\r\x1b[K", "an empty label renders, and a bare stop clears the line");
});

__kitS.section("tick before start is refused", () => {
    const s = new Spinner();
    throws(() => s.tick(), "tick before start is refused");
    throws(() => s.stop(), "stop before start is refused");
    eq(withIO("", () => { s.start(); return s.tick(); }).result, s, "tick returns this");
    throws(() => s.start(), "a second start is refused");
    withIO("", () => s.stop());
    throws(() => s.tick(), "tick after stop is refused");
    throws(() => s.stop(), "stop after stop is refused");
    throws(() => s.start(), "start after stop is refused");
    throws(() => new Spinner({ txt: 1 }), "an unknown Spinner key is refused");
    throws(() => new Spinner({ text: 5 }), "a non-string label is refused");
    throws(() => new Spinner(5), "a non-object opts is refused");
    throws(() => withIO("", () => new Spinner().start().stop(5)), "stop(text) needs a string");
});

__kitS.section("FORCE_COLOR", () => {
    const setenv = sys.setEnv, unsetenv = sys.unsetEnv;
    if (PIN_FC === undefined) unsetenv("FORCE_COLOR"); else setenv("FORCE_COLOR", PIN_FC);
    if (PIN_NC === undefined) unsetenv("NO_COLOR"); else setenv("NO_COLOR", PIN_NC);
});
__kitS.end();

if (fails) {
    print("test_term: " + fails + " FAILED of " + n + " assertions");
    throw new Error("test_term failed");
}
print("test_term: " + n + " assertions, 0 failures");

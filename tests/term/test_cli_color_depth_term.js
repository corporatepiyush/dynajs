// covers: dyna:cli.ColorDepth
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_cli_color_depth_term");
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

__kitS.section("ColorDepth is 0, 4, 8 or 24", () => {
    const setenv = sys.setEnv, unsetenv = sys.unsetEnv;
    const hadFC = getenv_maybe("FORCE_COLOR"), hadNC = getenv_maybe("NO_COLOR");
    const depth = () => ColorDepth(1);
    unsetenv("FORCE_COLOR"); unsetenv("NO_COLOR");
    const d = depth();
    assert([0, 4, 8, 24].indexOf(d) >= 0, "ColorDepth is 0, 4, 8 or 24 (got " + d + ")");
    if (!IsTTY(1)) eq(d, 0, "a piped stdout reports no colour");
    setenv("FORCE_COLOR", "0");     eq(depth(), 0, "FORCE_COLOR=0 refuses");
    setenv("FORCE_COLOR", "false"); eq(depth(), 0, "and so does false");
    setenv("FORCE_COLOR", "1");     eq(depth(), 4, "1 is 16-colour");
    setenv("FORCE_COLOR", "true");  eq(depth(), 4, "true too");
    setenv("FORCE_COLOR", "9");     eq(depth(), 4, "any other non-empty is level 1");
    setenv("FORCE_COLOR", "2");     eq(depth(), 8, "2 is 256-colour");
    setenv("FORCE_COLOR", "3");     eq(depth(), 24, "3 is truecolor");
    setenv("NO_COLOR", "1");        eq(depth(), 24, "FORCE_COLOR beats NO_COLOR");
    unsetenv("FORCE_COLOR");
    eq(depth(), 0, "NO_COLOR alone refuses on any stream");
    setenv("NO_COLOR", ""); unsetenv("NO_COLOR");
    eq(depth(), 0, "an EMPTY NO_COLOR is not a refusal (non-TTY is 0 anyway)");
    restore_env("FORCE_COLOR", hadFC);
    restore_env("NO_COLOR", hadNC);
});

__kitS.section("FORCE_COLOR applies whatever the fd", () => {
    const setenv = sys.setEnv, unsetenv = sys.unsetEnv;
    setenv("FORCE_COLOR", "2");
    eq(ColorDepth(-1), 8, "FORCE_COLOR applies whatever the fd is");
    unsetenv("FORCE_COLOR");
    eq(ColorDepth(-1), 0, "a nonexistent fd sees no colour on a clean env");
    setenv("FORCE_COLOR", "1");
});
__kitS.end();

if (fails) {
    print("test_term: " + fails + " FAILED of " + n + " assertions");
    throw new Error("test_term failed");
}
print("test_term: " + n + " assertions, 0 failures");

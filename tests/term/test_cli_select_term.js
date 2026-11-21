// covers: dyna:cli.select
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

{
    eq(withIO("\r", () => select("pick", ["one", "two"])).result, "one",
       "Enter takes the highlighted option");
    eq(withIO("\x1b[B\r", () => select("m", ["one", "two"])).result, "two",
       "Down moves and Enter takes");
    eq(withIO("\x1b[B\x1b[B\r", () => select("m", ["one", "two"])).result, "one",
       "Down wraps forward");
    eq(withIO("\x1b[A\r", () => select("m", ["one", "two"])).result, "two",
       "Up wraps backward");
    eq(withIO("\x1b", () => select("m", ["one", "two"])).result, null, "Escape cancels");
    eq(withIO("\x03", () => select("m", ["one", "two"])).result, null, "Ctrl-C cancels");
    eq(withIO("", () => select("m", ["one", "two"])).result, null, "EOF cancels");
    eq(withIO("z\x1b[Bq\r", () => select("m", ["one", "two"])).result, "two",
       "any other key is ignored");
    eq(withIO("\x1b[B\r", () => select("m", ["same", "same"])).result, "same",
       "duplicate options return the string");
    eq(withIO("\x1b[B\r", () => select("m", [""])).result, "",
       "an empty-string option is legal");
    const out = withIO("\r", () => select("pick", ["one", "two"])).out;
    eq(out.split("\n")[0], "pick", "the message heads the menu");
    assert(out.indexOf("> one\x1b[K\n") > 0, "the marker sits on the highlighted row");
    assert(out.indexOf("  two\x1b[K") > 0, "the other rows are unmarked");
    assert(out.indexOf("\x1b[2A") > 0, "the redraw returns over the menu rows");
    throws(() => select("m", "x"), "options must be an array");
    throws(() => select("m", []), "and non-empty");
    throws(() => select("m", ["a", 5]), "of strings only");
    throws(() => select(5, ["a"]), "the message must be a string");
    throws(() => select("m"), "both arguments are required");
}

if (fails) {
    print("test_term: " + fails + " FAILED of " + n + " assertions");
    throw new Error("test_term failed");
}
print("test_term: " + n + " assertions, 0 failures");

// flags: --test-hooks
// covers: dyna:config.Env.load
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_config_env_load_a4_env_bounds");
import { Env } from "dyna:config";
import { memoryUsage } from "dyna:sys";
import { removeQuiet } from "../lib/sysio.js";
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

let n = 0, fails = 0;
function assert(c, msg) {
    n++;
    if (!c) {
        fails++;
        print("FAIL: " + msg);
    }
}

const tmp = sys.getEnv("TMPDIR") || "/tmp";
const base = tmp + "/a4_env_" + sys.pid();

function writeFile(path, bytes) {
    let fd;
    try { fd = posix.open(path, posix.O_WRONLY | posix.O_CREAT | posix.O_TRUNC, 0o600); }
    catch (e) { throw new Error("open failed: " + path); }
    const u8 = new Uint8Array(bytes.length);
    for (let i = 0; i < bytes.length; i++)
        u8[i] = bytes.charCodeAt(i) & 0xff;
    let off = 0;
    while (off < u8.length) {
        const w = posix.write(fd, u8.buffer, off, u8.length - off);
        if (w <= 0)
            break;
        off += w;
    }
    posix.close(fd);
    if (off !== u8.length)
        throw new Error("short write: " + path);
}

__kitS.section("NUL-containing value is refused", () => {
    const p = base + "_nul.env";
    writeFile(p, 'A4_NUL="x\u0000y"\nA4_OK=plain\n');
    let threw = null;
    try { Env.load(p, { assign: false }); } catch (e) { threw = e; }
    assert(threw instanceof TypeError, "NUL-containing value is refused (got " + threw + ")");
    removeQuiet(p);
});

__kitS.section("PATH is available for the expansion test", () => {
    const p = base + "_exp.env";
    const home = sys.getEnv("PATH") || "";
    assert(home.length > 0, "PATH is available for the expansion test");
    const refs = Math.ceil((2 * 1024 * 1024) / Math.max(1, home.length));
    writeFile(p, "A4_EXPAND=" + "$PATH".repeat(refs) + "\n");
    let threw = null;
    try { Env.load(p, { expand: true, assign: false }); } catch (e) { threw = e; }
    assert(threw instanceof RangeError, "expansion over 1 MiB is refused (got " + threw + ")");
    // the refusal fires inside a variable lookup: the name's scratch copy must
    // not leak on that path (2000 refusals grew mallocCount by 8 arena blocks before the fix)
    const loadOnce = () => { try { Env.load(p, { expand: true, assign: false }); } catch (e) {} };
    loadOnce();
    gc();
    const m0 = memoryUsage().mallocCount;
    for (let i = 0; i < 2000; i++) loadOnce();
    gc();
    const grew = memoryUsage().mallocCount - m0;
    assert(grew < 4, "2000 refused expansions leave no allocation blocks behind (mallocCount grew " + grew + ")");
    removeQuiet(p);
    const q = base + "_expq.env";
    writeFile(q, 'A4_EXPAND="' + "$PATH".repeat(refs) + '"\n');
    const loadQ = () => { try { Env.load(q, { expand: true, assign: false }); } catch (e) {} };
    loadQ();
    gc();
    const q0 = memoryUsage().mallocCount;
    for (let i = 0; i < 2000; i++) loadQ();
    gc();
    const grewQ = memoryUsage().mallocCount - q0;
    assert(grewQ < 4, "the double-quoted form leaks nothing either (mallocCount grew " + grewQ + ")");
    removeQuiet(q);
});

__kitS.section("small value loads", () => {
    const p = base + "_small.env";
    writeFile(p, "A4_SMALL=ok\nA4_TWO=$PATH/x\n");
    const o = Env.load(p, { expand: true, assign: false });
    assert(o.A4_SMALL === "ok", "small value loads");
    assert(o.A4_TWO === (sys.getEnv("PATH") || "") + "/x", "small expansion works");
    removeQuiet(p);
});
__kitS.end();

print("test_a4_env_bounds: " + (n - fails) + " passed, " + fails + " failed");
if (fails)
    throw new Error("test_a4_env_bounds: " + fails + " failures");

// covers: dyna:file.openAsBlob
// openAsBlob replaces os.openAsBlob: a web File over a path, read lazily. Oracle: the bytes posix.write put there, stat size.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_file_open_as_blob");
import { openAsBlob, stat, makeTempDir, removeAll } from "dyna:file";
import { pid } from "dyna:sys";
import * as P from "dyna:posix";

let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function eq(a, b, what) { const x = JSON.stringify(a), y = JSON.stringify(b); ok(x === y, what + " (got " + x + ", want " + y + ")"); }
async function rejected(f) { try { await f(); return null; } catch (e) { return e; } }
const TMPD = makeTempDir("blob_");
const DIR = TMPD.toString();
const PATH = DIR + "/blob_" + pid() + ".txt";
function put(path, s) { const fd = P.open(path, P.O_WRONLY | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, s); P.close(fd); }

await __kitS.section("a web File over the path", async () => {
    put(PATH, "héllo blob");
    const b = openAsBlob(PATH);
    ok(b instanceof File && b instanceof Blob, "a global File (and Blob)");
    eq([b.name, b.type, b.size], ["blob_" + pid() + ".txt", "", 11], "name is the last component, type empty, size from stat");
    eq(b.size, stat(PATH).size, "size matches stat");
    eq(await b.text(), "héllo blob", "text()");
    eq([...new Uint8Array(await b.slice(1, 3).arrayBuffer())], [0xc3, 0xa9], "slice reads the byte range");
    eq(await openAsBlob(PATH).bytes().then((u) => u.length), 11, "bytes()");
});

await __kitS.section("errors", async () => {
    for (const p of ["a\0b", PATH + "\0", "\0"]) {
        let e = null;
        try { openAsBlob(p); } catch (x) { e = x; }
        ok(e instanceof TypeError && /NUL/.test(e.message), "NUL in " + JSON.stringify(p) + " is a TypeError: " + e);
    }
    let e = null;
    try { openAsBlob(DIR + "/blob_missing_" + pid()); } catch (x) { e = x; }
    ok(e instanceof Error && /No such file/.test(e.message), "a missing file throws: " + e);
    let t = 0;
    try { openAsBlob({ toString() { t++; throw new SyntaxError("x"); } }); } catch (x) { e = x; }
    ok(e instanceof SyntaxError && t === 1, "a throwing toString propagates once");
    put(PATH, "short");
    const b = openAsBlob(PATH);
    put(PATH, "");
    const r = await rejected(() => b.text());
    ok(r !== null && r.name === "NotReadableError", "a file changed after open rejects with NotReadableError (snapshot rule): " + r);
});


removeAll(TMPD);
print("test_file_open_as_blob: " + n + " checks, " + bad + " failures");
__kitS.end();

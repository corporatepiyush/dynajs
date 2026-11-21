// covers: contract dyna:file.move contract dyna:file.File c:src/modules/file/file-fs.c -- move never replaces a file with a link to itself
// move, async.move and File.moveTo refuse (TypeError) every destination that resolves to the source file; nothing changes on disk. A case-only rename and ordinary moves still work.
// Mutants killed: the same-file check skipped, File.moveTo back on rename(2).
import { suite } from "../lib/kit.js";
import * as file from "dyna:file";
import { Exec } from "dyna:sys";

const t = suite("file-move-same");
const dir = file.makeTempDir("movesame");
let n = 0;
const fresh = () => { const d = String(dir) + "/c" + n++; file.makeDir(d); file.writeFile(d + "/a", "PRECIOUS"); return d + "/"; };
const names = (d) => file.readDir(d).map((e) => e.name + (e.isSymlink ? "@" : "")).sort().join();

const same = {
    "link onto its target": (D) => { file.symlink(D + "a", D + "s"); return [D + "s", D + "a"]; },
    "relative link onto its target": (D) => { file.symlink("a", D + "s"); return [D + "s", D + "a"]; },
    "target onto its link": (D) => { file.symlink(D + "a", D + "s"); return [D + "a", D + "s"]; },
    "link chain onto the middle": (D) => { file.symlink(D + "a", D + "m"); file.symlink(D + "m", D + "s"); return [D + "s", D + "m"]; },
    "two links to one file": (D) => { file.symlink(D + "a", D + "s"); file.symlink(D + "a", D + "u"); return [D + "s", D + "u"]; },
    "hard link": (D) => { Exec("ln", [D + "a", D + "h"]); return [D + "a", D + "h"]; },
    "itself": (D) => [D + "a", D + "a"],
    "itself through a dot segment": (D) => [D + "a", D + "./a"],
};
const forms = {
    move: (from, to) => file.move(from, to),
    "async.move": (from, to) => file.async.move(from, to),
    "File.moveTo": (from, to) => { new file.File(from).moveTo(to); },
};

for (const [form, run] of Object.entries(forms)) {
    t.test(form + " refuses a destination that is the same file", async (a) => {
        for (const [label, make] of Object.entries(same)) {
            const D = fresh();
            const [from, to] = make(D);
            const before = names(D);
            let err = null;
            try { await run(from, to); } catch (e) { err = e; }
            a.ok(err instanceof TypeError && /are the same file/.test(err.message), label + ": " + err);
            a.ok(names(D) === before, label + ": entries " + before + " -> " + names(D));
            a.ok(file.readFile(D + "a") === "PRECIOUS", label + ": content kept");
        }
    });
    t.test(form + " still moves", async (a) => {
        let D = fresh();
        await run(D + "a", D + "b");
        a.ok(names(D) === "b" && file.readFile(D + "b") === "PRECIOUS", "new path: " + names(D));
        D = fresh();
        file.writeFile(D + "b", "old");
        await run(D + "a", D + "b");
        a.ok(names(D) === "b" && file.readFile(D + "b") === "PRECIOUS", "replaces another file: " + names(D));
        D = fresh();
        file.symlink(D + "nowhere", D + "s");
        await run(D + "s", D + "t");
        a.ok(names(D) === "a,t@", "a dangling link moves as a link: " + names(D));
        D = fresh();
        await run(D + "a", D + "A");
        a.ok(names(D) === "A" && file.readFile(D + "A") === "PRECIOUS", "case-only rename: " + names(D));
    });
}

t.test("a case-only rename of a link or a directory is a rename", async (a) => {
    for (const [form, run] of Object.entries(forms)) {
        let D = fresh();
        file.symlink(D + "a", D + "s");
        try { await run(D + "s", D + "S"); } catch (e) { a.ok(false, form + " link: " + e); }
        a.ok(names(D) === "S@,a" && file.readFile(D + "a") === "PRECIOUS", form + " link: " + names(D));
        if (form === "File.moveTo") continue;
        D = fresh();
        file.makeDir(D + "d");
        try { await run(D + "d", D + "D"); } catch (e) { a.ok(false, form + " directory: " + e); }
        a.ok(names(D) === "D,a", form + " directory: " + names(D));
    }
});

t.test("a respelling of the same entry is a rename, not a refusal", async (a) => {
    const sub = String(dir) + "/respell/";
    file.makeDir(sub);
    const pairs = [["\u00e9.txt", "\u00c9.txt"], ["caf\u00e9", "cafe\u0301"], ["low", "LOW"]];
    for (const [from, to] of pairs) {
        for (const form of ["move", "async", "File"]) {
            file.writeFile(sub + from, "KEEP");
            if (form === "move") file.move(sub + from, sub + to);
            else if (form === "async") await file.async.move(sub + from, sub + to);
            else new file.File(sub + from).moveTo(sub + to);
            const left = names(sub);
            a.ok(left === to && file.readFile(sub + to, "utf8") === "KEEP", form + " " + from + " -> " + to + ": " + JSON.stringify(left));
            file.removeAll(sub + to);
        }
    }
});

await t.run();
file.removeAll(dir);

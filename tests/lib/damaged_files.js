// What a program persisted, damaged one file at a time (a path may be a file or a directory) and loaded again.
import { damaged } from "./damage.js";
import * as F from "dyna:file";

// write(path) persists something; read(path) loads and uses it
export async function damagedFiles(t, write, read, { name, effort }) {
    const dir = F.makeTempDir("dyna-damage-"), good = dir + "/good", bad = dir + "/bad";
    t.after(() => F.removeAll(dir));
    await write(good);
    const isDir = F.stat(good).isDir;
    const files = isDir ? F.readDir(good).filter((e) => e.isFile).map((e) => e.name).sort() : [""];
    const at = (root, n) => (n ? root + "/" + n : root);
    const bytes = new Map(files.map((n) => [n, F.readBytes(at(good, n))]));
    for (const target of files) {
        const run = async (u) => {
            if (isDir) {
                F.removeAll(bad);
                F.makeDir(bad);
            }
            for (const n of files) F.writeFile(at(bad, n), n === target ? u : bytes.get(n));
            await read(bad);
        };
        if (bytes.get(target).length) await damaged(t, run, bytes.get(target), { name, effort, label: target ? target + ": " : "", start: false });
    }
    await t.run();
}

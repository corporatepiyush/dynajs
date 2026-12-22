// covers: contract dyna:mmapds.SortedMap -- open refuses a store whose data no longer matches its checksum
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as M from "dyna:mmapds";
import * as F from "dyna:file";

const t = suite("mmapds-open-checksum-worst-case");
const dir = F.makeTempDir("dyna-open-crc-");
t.after(() => F.removeAll(dir));

t.test("one changed byte anywhere in a partition file makes open throw, writable or read-only", async (a) => {
    const path = new F.Path(dir + "/s"), x = new M.SortedMap({ path });
    for (let i = 0; i < 2000; i++) x.set(i, i);
    await x.persist({ full: true });
    x.close();
    const part = F.readDir(String(path)).find((e) => e.name.endsWith(".part")).name, good = F.readBytes(path + "/" + part);
    M.SortedMap.open({ path }).close();
    for (let at = 0; at < good.length; at += Math.max(1, Math.floor(good.length / sanScale(200, 40)))) {
        const bad = good.slice();
        bad[at] ^= 0x5a;
        F.writeFile(path + "/" + part, bad);
        a.throws(() => M.SortedMap.open({ path }), undefined, "byte " + at);
        a.throws(() => M.SortedMap.open({ path, readOnly: true }), undefined, "read-only byte " + at);
    }
    F.writeFile(path + "/" + part, good);
    M.SortedMap.open({ path }).close();
});

await t.run();

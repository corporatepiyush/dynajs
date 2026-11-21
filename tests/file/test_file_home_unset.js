// covers: dyna:file.Path.home dyna:file.dataDir dyna:file.configDir dyna:file.cacheDir
// With HOME unset or empty every per-user location comes from the passwd entry (what sys.homeDir answers), never from "/".
// Mutant: dyn_fs_home answering "/" when HOME is missing.
import { Exec, homeDir } from "dyna:sys";
import { Path, dataDir, configDir, cacheDir, writeFile, makeTempDir, removeAll } from "dyna:file";
import { suite } from "../lib/kit.js";

const t = suite("file-home-unset");
const dir = String(makeTempDir("home"));
const script = dir + "/p.mjs";
writeFile(script, `import { homeDir } from "dyna:sys";
import { Path, dataDir, configDir, cacheDir } from "dyna:file";
console.log(JSON.stringify([homeDir(), String(Path.home()), String(dataDir("x")), String(configDir("x")), String(cacheDir("x"))]));`);
const run = (env) => {
    const r = Exec("./dynajs", [script], { env });
    return JSON.parse(String(r.stdout));
};

for (const [name, env] of [["unset", {}], ["empty", { HOME: "" }]])
    t.test("HOME " + name, (a) => {
        const [home, path, ...dirs] = run(env);
        a.ok(home.length > 1, "passwd home is a real directory: " + home);
        a.eq(path, String(new Path(home)));
        for (const d of dirs) a.ok(d.startsWith(home + "/"), d + " is under " + home);
    });

t.test("HOME set wins", (a) => {
    const [home, path, ...dirs] = run({ HOME: "/nowhere/h" });
    a.eq(home, "/nowhere/h");
    a.eq(path, "/nowhere/h");
    for (const d of dirs) a.ok(d.startsWith("/nowhere/h/"), d);
});

t.after(() => removeAll(dir));
await t.run();

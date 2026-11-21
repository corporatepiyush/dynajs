// covers: dyna:file.glob
// test_file_close_in_getter.js -- glob() keeps a cwd Path that only the option getter produced for as long as it reads it.
import * as file from "dyna:file";
import { suite } from "../lib/kit.js";

const t = suite("test_file_close_in_getter");

t.test("glob: a cwd Path returned fresh by the option getter", (a) => {
    const root = String(file.makeTempDir("glob_hook_"));
    try {
        file.writeFile(root + "/one.txt", "1");
        const junk = [];
        for (let i = 0; i < 16; i++) {
            const r = file.glob("{one,two,three}.txt", { get cwd() { return new file.Path(root); } });
            a.deep(r.map(String), ["one.txt"]);
            junk.push(new file.Path(root + "/" + "x".repeat(i)));
        }
    } finally { file.removeAll(root); }
});

await t.run();

// covers: contract dyna:config.FrontMatter -- a fence has to start its line
import { suite } from "../lib/kit.js";
import { FrontMatter } from "dyna:config";

const t = suite("config-front-matter-fence-worst-case");
t.test("an indented run of dashes does not close or open the front matter", (a) => {
    for (const pad of [" ", "  ", "\t"]) {
        for (const fence of ["---", "+++"]) {
            const closed = FrontMatter.split(fence + "\nk: 1\n" + pad + fence + "\nm: 2\n" + fence + "\nbody");
            a.ok(closed.data.includes("m: 2") && closed.body === "body", JSON.stringify(pad + fence) + " closed early: " + JSON.stringify(closed));
            a.eq(FrontMatter.split(pad + fence + "\nk: 1\n" + fence + "\nbody").data, null, "indented opener " + JSON.stringify(pad + fence));
        }
    }
});

await t.run();

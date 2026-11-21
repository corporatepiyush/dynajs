// Crawl.start converts its seed with user JS; that JS may close the crawler.
import { suite } from "../lib/kit.js";
import { Crawl } from "dyna:scrape";

const t = suite("scrape-crawl-start-reentrant");
const mk = () => new Crawl({ get: async () => ({ status: 200 }) });

t.test("a seed whose toString closes the crawler is refused", (a) => {
    const cr = mk();
    a.throws(() => cr.start({ toString() { cr.close(); return "http://seed.test/"; } }), /closed/);
    a.eq(cr.closed, true);
});

t.test("a seed whose toString throws propagates", (a) => {
    const cr = mk();
    a.throws(() => cr.start({ toString() { throw new Error("seed boom"); } }), /seed boom/);
    a.eq(cr.closed, false);
    cr.close();
});

t.test("a closed crawler still refuses a plain seed", (a) => {
    const cr = mk();
    cr.close();
    a.throws(() => cr.start("http://seed.test/"), /closed/);
});

await t.run();

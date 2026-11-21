// covers: dyna:scrape.Fetcher
// test_scrape_close_in_getter.js -- a CookieJar that only the cookieJar option getter holds is referenced before it is released.
import { Fetcher } from "dyna:scrape";
import { CookieJar } from "dyna:http";
import { suite } from "../lib/kit.js";

const t = suite("test_scrape_close_in_getter");

t.test("Fetcher: a jar returned fresh by the option getter", (a) => {
    for (let i = 0; i < 16; i++) {
        const f = new Fetcher({ agent: "hook/1.0", get cookieJar() { return new CookieJar(); } });
        f.close();
    }
    a.ok(true);
});

await t.run();

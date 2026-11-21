// covers: dyna:http.CookieJar.storeResponse dyna:http.App.upload
// test_http_close_in_getter.js -- close() from a header getter inside storeResponse is refused; upload() keeps a directory Path
// that only an option getter produced until it has copied it.
import { CookieJar, App } from "dyna:http";
import { Path } from "dyna:file";
import { suite } from "../lib/kit.js";
import { trap, onGet, refused } from "../lib/inhook.js";

const t = suite("test_http_close_in_getter");
const URL_A = "http://example.com/";

t.test("storeResponse: close from a header getter or ownKeys trap is refused", (a) => {
    for (const mk of [
        (h) => onGet(h, "Set-Cookie", "k=v; Path=/"),
        (h) => new Proxy({ "Set-Cookie": "k=v; Path=/" }, { ownKeys(o) { h.run(); return Reflect.ownKeys(o); } }),
    ]) {
        const j = new CookieJar();
        const h = trap(() => j.close());
        a.eq(j.storeResponse(URL_A, mk(h)), 1);
        refused(a, h);
        j.close();
    }
});

t.test("upload: a Path returned fresh by the dir getter", (a) => {
    const app = new App();
    for (let i = 0; i < 64; i++)
        app.upload("/u" + i, { get dir() { return new Path("/nonexistent/upload-" + i); }, maxFileSize: 1 }, () => {});
    a.ok(true);
    app.close();
});

await t.run();

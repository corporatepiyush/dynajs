// covers: dyna:scrape.Robots
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:scrape";

await damaged(suite("scrape-robots-damage-worst-case"), (u) => { const r = new M.Robots(u, { agent: "a" }); try { r.allowed?.("/x/y?z"); r.isAllowed?.("https://h/x"); } finally { r.close(); } }, "User-agent: *\nDisallow: /a/*$\nAllow: /a/b\nCrawl-delay: 2\nSitemap: https://h.test/s.xml\n\nUser-agent: a\nDisallow:\n", { name: "Robots" });

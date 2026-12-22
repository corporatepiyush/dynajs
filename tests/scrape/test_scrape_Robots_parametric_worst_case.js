// covers: contract dyna:scrape.Robots -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, WORD, join } from "../lib/grammar.js";
import { Robots, Sitemap } from "dyna:scrape";

const t = suite("scrape-parsers-worst-case-Robots");

// input grammars
const two = (r, max) => String(r.int(max)).padStart(2, "0");
const pct = (r) => r.pick(["%" + two(r, 100), "%C3%A9", "%ED%A0%80", "%F4%90%80%80", "%C0%AF", "%", "%z", "+", "&", "=", ";", TEXT(r, 4), WORD(r)]);
const form = (r) => join(r, r.int(12), () => pct(r), "");
const robots = (r) => join(r, r.int(14), () => r.pick(["User-agent: ", "Disallow: ", "Allow: ", "Sitemap: ", "Crawl-delay: ", "user-AGENT:", "Nope: ", "# "]) + r.pick(["*", "dyna", "/", "/a*", "/a$", "/%", "*.php$", "//", "?q=", "1.5", "-1", "1e99", TEXT(r, 8), "*".repeat(r.int(30))]), r.pick(["\n", "\r\n", "\r"]));
const sitemap = (r) => "<?xml version=\"1.0\"?><" + r.pick(["urlset", "sitemapindex", "x"]) + " xmlns=\"http://www.sitemaps.org/schemas/sitemap/0.9\">" + join(r, r.int(8), () => r.pick(["<url><loc>http://a/" + form(r).replace(/[<&]/g, "") + "</loc></url>", "<sitemap><loc></loc></sitemap>", "<url/>", "<loc>&amp;</loc>", "<url><lastmod>x</lastmod></url>"]), "") + "</" + r.pick(["urlset", "sitemapindex"]) + ">";

parserCase(t, "scrape.Robots", "text", sanScale(10000, 1000), 1000, robots, (v) => new Robots(v).allowed("/a"));

await t.run();

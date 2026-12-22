// covers: contract dyna:xml.xmlParse -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, depth, join } from "../lib/grammar.js";
import * as X from "dyna:xml";

const t = suite("xml-parsers-worst-case-xmlParse");

// input grammars
const attr = (r) => r.pick(["a", "id", "href", "xmlns", "xml:space", "data-x", "é", "onload"]) + r.pick(["=\"" + TEXT(r, 8).replace(/["<&]/g, "") + "\"", "='&amp;'", "=\"&#x41;\"", "=v", ""]);
const tag = (r) => r.pick(["a", "b", "p", "div", "r", "ns:t", "é", "table", "tr", "td", "script", "style", "title", "textarea", "svg", "math", "template", "li", "br", "img", "select", "option", "plaintext", "noscript"]);
const markup = (r, d = 0) => (d > 4 || r.bool(3) ? r.pick([TEXT(r, 10), "&amp;", "&#0;", "&#x110000;", "&nbsp;", "&notin", "<!--" + TEXT(r, 8) + "-->", "<![CDATA[" + TEXT(r, 8) + "]]>", "<?pi d?>", "<br/>", "]]>"]) : ((t) => "<" + t + join(r, r.int(3), () => " " + attr(r), "") + ">" + join(r, r.int(4), () => markup(r, d + 1), "") + "</" + (r.bool(12) ? tag(r) : t) + ">")(tag(r)));
const xml = (r) => (r.bool(300) ? "<a>".repeat(depth(r, 256)) + "</a>".repeat(depth(r, 256)) : r.pick(["", "<?xml version=\"1.0\"?>", "<?xml version=\"1.0\" encoding=\"UTF-16\"?>"]) + r.pick(["", "", "<!DOCTYPE r>", "<!DOCTYPE r [<!ENTITY a \"aaaa\"><!ENTITY b \"&a;&a;&a;&a;\">]>", "<!DOCTYPE r SYSTEM \"file:///x\">"]) + "<r>" + join(r, r.int(5), () => markup(r), "") + r.pick(["&b;", ""]) + "</r>");

parserCase(t, "xml.xmlParse", "text", sanScale(50000, 5000), 1000, xml, (v) => X.xmlParse(v));

await t.run();

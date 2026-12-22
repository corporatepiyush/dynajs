// covers: contract dyna:html.markdownToHTML -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, TEXT, depth, join, u } from "../lib/grammar.js";
import * as M from "dyna:html";

const t = suite("html-parsers-worst-case-markdownToHTML");

// input grammars
const attr = (r) => r.pick(["a", "id", "href", "xmlns", "xml:space", "data-x", "é", "onload"]) + r.pick(["=\"" + TEXT(r, 8).replace(/["<&]/g, "") + "\"", "='&amp;'", "=\"&#x41;\"", "=v", ""]);
const tag = (r) => r.pick(["a", "b", "p", "div", "r", "ns:t", "é", "table", "tr", "td", "script", "style", "title", "textarea", "svg", "math", "template", "li", "br", "img", "select", "option", "plaintext", "noscript"]);
const markup = (r, d = 0) => (d > 4 || r.bool(3) ? r.pick([TEXT(r, 10), "&amp;", "&#0;", "&#x110000;", "&nbsp;", "&notin", "<!--" + TEXT(r, 8) + "-->", "<![CDATA[" + TEXT(r, 8) + "]]>", "<?pi d?>", "<br/>", "]]>"]) : ((t) => "<" + t + join(r, r.int(3), () => " " + attr(r), "") + ">" + join(r, r.int(4), () => markup(r, d + 1), "") + "</" + (r.bool(12) ? tag(r) : t) + ">")(tag(r)));
const html = (r) => (r.bool(300) ? r.pick(["<div>", "<b>", "<table><tr><td>", "<a><p>"]).repeat(depth(r, 512)) : r.pick(["", "<!DOCTYPE html>", "<!doctype x>"]) + join(r, r.int(7), () => r.pick([() => markup(r), () => "<" + tag(r) + " " + attr(r), () => "</" + tag(r) + ">", () => "<b><i></b></i>", () => "<p><div></p>", () => "<!-->", () => "<//>", () => "<a href=x>"])(), ""));
const mdBlock = (r) => r.pick([() => "#".repeat(1 + r.int(8)) + " " + mdInline(r), () => r.pick(["- ", "* ", "1. ", "999999999. ", "- [x] ", "- [ ] ", "> "]).repeat(1 + r.int(3)) + mdInline(r), () => "```" + r.pick(["", "js", "\"><s>"]) + "\n" + TEXT(r) + r.pick(["\n```", ""]),
    () => "    " + TEXT(r), () => "|a|b|\n|" + r.pick([":-", "-:", ":-:", "---"]) + "|-|\n|" + mdInline(r) + "|", () => r.pick(["---", "***", "===", "<div>", "<script>x</script>", "[r]: /u \"t\""]), () => mdInline(r), () => "> ".repeat(depth(r, 100)) + "x", () => "[".repeat(depth(r, 100)) + "a" + "](u)".repeat(depth(r, 100))])();
const mdInline = (r) => join(r, r.int(6), () => r.pick([TEXT(r, 8), "*a*", "**b**", "_c_", "~~d~~", "`e`", "[l](u \"t\")", "![i](javascript:alert(1))", "[x](data:text/html,y)", "<http://a.b>", "<a onx=1>", "&amp;", "\\*", "  \n", "[r]", "*".repeat(r.int(20)), "<!--", "\"><", "http://x.y/?a&b"]), r.pick(["", " "]));
const markdown = (r) => join(r, r.int(8), () => mdBlock(r), r.pick(["\n", "\n\n", "\r\n"]));

parserCase(t, "html.markdownToHTML", "text", sanScale(30000, 3000), 100, markdown, (v) => M.markdownToHTML(v));

await t.run();

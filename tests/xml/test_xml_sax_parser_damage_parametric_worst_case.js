// covers: dyna:xml.SAXParser
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:xml";

const DOC = '<?xml version="1.0"?><!-- c --><r xmlns:x="u" a="1 &amp; 2"><x:b><![CDATA[<raw>]]></x:b><c/>text &#x41; é漢</r>';

await damaged(suite("xml-sax-parser-damage-worst-case"), (u) => { for (const _ of []); const p = new M.SAXParser({}); p.write(u); p.close?.(); }, DOC, { name: "SAXParser" });

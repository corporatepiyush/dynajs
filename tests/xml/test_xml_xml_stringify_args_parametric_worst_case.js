// covers: dyna:xml.xmlStringify
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:xml";

const DOC = '<?xml version="1.0"?><!-- c --><r xmlns:x="u" a="1 &amp; 2"><x:b><![CDATA[<raw>]]></x:b><c/>text &#x41; é漢</r>';

await hostile(suite("xml-xml-stringify-args-worst-case"), M.xmlStringify, () => [M.xmlParse(DOC), { indent: 2 }]);

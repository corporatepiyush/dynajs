// covers: dyna:html.rewriteLinks
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:html";

const PAGE = '<!DOCTYPE html><html><head><title>t &amp; u</title><style>a{}</style></head><body><!-- c --><a href="x.html?a=1&amp;b=2">l</a><img src=y.png alt=\'z\'><ul><li>1<li>2</ul><script>if (a < b) {}</script><table><tr><td>é漢</table></body></html>';

await hostile(suite("html-rewrite-links-args-worst-case"), M.rewriteLinks, () => [M.htmlParse(PAGE), (u) => u]);

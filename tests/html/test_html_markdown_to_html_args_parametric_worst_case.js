// covers: dyna:html.markdownToHTML
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:html";

const MD = "# H1\n\n* a **b** _c_ `d`\n* [e](http://f \"g\") ![h](i.png)\n\n> q\n> > r\n\n```js\ncode < &\n```\n\n| a | b |\n|:-|--:|\n| 1 | 2 |\n\n1. x\n   - y\n<div>raw</div>\n\nfoot[^1]\n\n[^1]: n\n";

await hostile(suite("html-markdown-to-html-args-worst-case"), M.markdownToHTML, () => [MD, {}]);

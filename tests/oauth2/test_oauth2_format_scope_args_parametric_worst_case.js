// covers: dyna:oauth2.formatScope
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-format-scope-args-worst-case"), M.formatScope, () => [["read", "write"]]);

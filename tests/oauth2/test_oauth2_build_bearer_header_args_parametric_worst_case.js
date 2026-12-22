// covers: dyna:oauth2.buildBearerHeader
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-build-bearer-header-args-worst-case"), M.buildBearerHeader, () => ["abc.def"]);

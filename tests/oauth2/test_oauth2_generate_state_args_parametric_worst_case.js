// covers: dyna:oauth2.generateState
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-generate-state-args-worst-case"), M.generateState, () => [32]);

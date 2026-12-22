// covers: dyna:sql.fn
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-fn-args-worst-case"), M.fn, () => ["count", M.id("a")]);

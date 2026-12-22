// covers: dyna:sql.val
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-val-args-worst-case"), M.val, () => [1]);

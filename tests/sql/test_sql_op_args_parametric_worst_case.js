// covers: dyna:sql.op
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-op-args-worst-case"), M.op, () => ["a", "=", 1]);

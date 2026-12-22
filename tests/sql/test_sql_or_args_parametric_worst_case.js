// covers: dyna:sql.or
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-or-args-worst-case"), M.or, () => [M.op("a", "=", 1), M.op("b", "=", 2)]);

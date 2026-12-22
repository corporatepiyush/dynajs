// covers: dyna:sql.not
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-not-args-worst-case"), M.not, () => [M.op("a", "=", 1)]);

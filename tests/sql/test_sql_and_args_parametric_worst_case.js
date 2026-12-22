// covers: dyna:sql.and
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-and-args-worst-case"), M.and, () => [M.op("a", "=", 1), M.op("b", "=", 2)]);

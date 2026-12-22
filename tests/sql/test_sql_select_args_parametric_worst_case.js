// covers: dyna:sql.select
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-select-args-worst-case"), M.select, () => ["a", "b.c"]);

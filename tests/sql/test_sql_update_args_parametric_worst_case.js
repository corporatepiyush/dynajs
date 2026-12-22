// covers: dyna:sql.update
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-update-args-worst-case"), M.update, () => ["t"]);

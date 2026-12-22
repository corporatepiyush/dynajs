// covers: dyna:sql.deleteFrom
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-delete-from-args-worst-case"), M.deleteFrom, () => ["t"]);

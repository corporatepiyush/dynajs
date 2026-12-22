// covers: dyna:sql.migrationChecksum
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-migration-checksum-args-worst-case"), M.migrationChecksum, () => ["CREATE TABLE t(a)", "DROP TABLE t"]);

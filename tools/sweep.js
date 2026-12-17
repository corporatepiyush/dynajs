// Usage: ./dynajs tools/sweep.js [--selftest] [--only CAT,...|RULE,...] [--files a,b|@list] [--out DIR] [--root DIR] [--samples N] [--update-baseline] [--patch FILE [--since YYYY-MM-DD]]
// Env: SWEEP_JOBS (default scales to CPU threads, up to 8), SWEEP_OUT, TMPDIR.
// Loads tools/sweep/{lib,rules,joins,report,patch,drive}.js. Exit 2 on a usage error or a fatal error.
import * as sys from "dyna:sys";
import { sweepMain } from "./sweep/drive.js";

const rc = await sweepMain();
sys.exit(rc);

// Child of test_fault_interpose.js: N (default 3) Exec calls inside the faultalloc window (no window with a second argument "noarm");
// prints what each one did.
import * as sys from "dyna:sys";
import { arm, disarm } from "../lib/faultalloc.js";

const n = +(scriptArgs[1] || 3);
const out = [];
if (/darwin/i.test(String(sys.platform()))) sys.unsetEnv("DYLD_INSERT_LIBRARIES");
if (scriptArgs[2] !== "noarm") arm();
for (let i = 0; i < n; i++) {
    try { out.push(sys.exec("true", []).code); } catch (e) { out.push("E:" + String(e && e.message).slice(0, 40)); }
}
disarm();
print("RESULT " + JSON.stringify(out));

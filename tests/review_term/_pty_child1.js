
import { keypress, prompt } from "dyna:cli";
print("READY");
const k = keypress();
print("K=" + JSON.stringify(k && k.name));
// after keypress the tty must be back to canonical+echo; the observable proof
// is the next LINE read: with echo+canonical on, the tty driver line-buffers
// and the whole line arrives at once.
const s = prompt("P:");
print("S=" + JSON.stringify(s));

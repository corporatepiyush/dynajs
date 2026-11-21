// tests/types/posix: compile-time contract of src/modules/posix/posix.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { waitpid, WaitResult, WNOHANG, signal, SIGINT } from "dyna:posix";

const w: WaitResult = waitpid(1234, WNOHANG);
if (w.code !== null) w.code.toFixed(0);
signal(SIGINT, "ignore");
// @ts-expect-error the handler is a function, null or "ignore"
signal(SIGINT, "default");
// @ts-expect-error code may be null
const c: number = w.code;
void c;

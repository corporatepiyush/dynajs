// timeout: 60
// covers: c:src/modules/sys/sys-spawn.c
// A non-CLOEXEC fd numbered above 1024 must not reach a child, on every spawn path:
//   dyna:sys Exec, Exec with uid/gid (the fork path: on macOS posix_spawn cannot set
//   credentials, so passing our own uid forces it without root) and Spawn.
// Base leaked on the exec fork path on macOS: its close loop stopped at 1024 (and on Linux it
// ignored a failing close_range, and a glibc without posix_spawn_file_actions_addclosefrom_np capped
// its addclose list at 1024 too). Every path now runs dyn_close_fds_from(3) (src/dyna-io.c).
// The test re-runs itself under `ulimit -n 4096` so fd 2000 can be planted.

import { Exec, Spawn, getuid } from "dyna:sys";
import * as sys from "dyna:sys";
import { writeErr, writeOut } from "../lib/sysio.js";
import * as posix from "dyna:posix";

import { pipeRead } from "../lib/pipes.js";
const FD = 2000;
const probe = `if [ -e /dev/fd/${FD} ]; then echo LEAK; else echo CLEAN; fi`;

if (scriptArgs[1] !== "child") {
  const self = scriptArgs[0];
  const r = Exec("/bin/sh", ["-c", `ulimit -n 4096 && exec "$0" "$1" child`, sys.getEnv("DYNAJS_BIN") || "./dynajs", self],
    { timeoutMs: 50000 });
  writeOut(r.stdout);
  writeErr(r.stderr);
  sys.exit(r.code);
}

let pass = 0, fail = 0;
const eq = (a, b, m) => { if (a === b) pass++; else { fail++; print("FAIL: " + m + " -- got " + JSON.stringify(a) + ", want " + JSON.stringify(b)); } };

const [pr, pw] = posix.pipe();
eq(posix.dup2(pr, FD), FD, "fd " + FD + " planted (needs RLIMIT_NOFILE > " + FD + ")");
eq(posix.read(FD, new ArrayBuffer(0), 0, 0), 0, "planted fd is open in the parent");


eq(Exec("/bin/sh", ["-c", probe]).stdout.trim(), "CLEAN", "dyna:sys Exec");
eq(Exec("/bin/sh", ["-c", probe], { uid: getuid() }).stdout.trim(), "CLEAN", "dyna:sys Exec with uid");
{
  const p = new Spawn("/bin/sh", ["-c", probe]);
  let s = "";
  for (;;) {
    const b = new Uint8Array(64);
    const k = await pipeRead(p.stdout, b);
    if (k === 0) break;
    s += String.fromCharCode(...b.subarray(0, k));
  }
  await p.wait();
  eq(s.trim(), "CLEAN", "dyna:sys Spawn");
}
posix.close(FD);
posix.close(pr);
posix.close(pw);

print(`test_spawn_fd_inherit: ${pass} passed, ${fail} failed`);
if (fail) sys.exit(1);

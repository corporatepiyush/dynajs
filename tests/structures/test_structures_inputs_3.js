// covers: contract dyna:structures.* -- signature-driven input sweep of every declared name (slice 3 of 3)
// Signature-driven input sweep of dyna:structures (tests/lib/sigfuzz.js): every name
// dynajs.d.ts declares gets its baseline, the edge values of each parameter in
// turn, wrong types, and hostile coercions that close the receiver mid-call.
// Fails on a call over its time budget, a non-Error throw, a changed built-in
// prototype, a name no call ever got past the argument boundary, or a class
// no instance could be built for (its methods would silently go untested).
// The module is swept in three slices of whole classes (this file and _inputs_2/_inputs_3): one process ran
// 43 s CPU on the ASan+UBSan engine and timed out at the 120 s bound on a loaded machine.
import { inputSweep } from "../lib/sigfuzz.js";

await inputSweep("test_structures_inputs_3", "structures", undefined, [3, 3]);

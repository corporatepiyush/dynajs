// covers: contract dyna:encoding.detectEncoding -- varint, JSON5, canonical JSON, JSONPath, detection and QR under hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer, hostileProxy, detachedView, guarded } from "../lib/worstcase.js";
import * as E from "dyna:encoding";

const t = suite("encoding-formats-worst-case-detectEncoding");

t.test("detectEncoding and QR never crash on bytes or text at the limits", (a) => {
    for (const b of inputs("encoding/detect_bytes", sanScale(5000, 900), (rng) => rng.bytes(rng.int(80)))) {
        returnsOrThrowsError(a, () => E.detectEncoding(b), "detect");
    }
    for (const o of [{ fallback: 1 }, { allowList: [] }, { allowList: "utf-8" }, { allowList: [null] }]) returnsOrThrowsError(a, () => E.detectEncoding(new Uint8Array([200, 1]), o), JSON.stringify(o));
    for (const s of ["", "\0".repeat(2953), "é".repeat(1476), "é".repeat(1477), "\uD800"]) returnsOrThrowsError(a, () => E.qrEncode(s, { ecc: "L" }), "qr " + s.length);
    for (const o of [{ ecc: "X" }, { version: 1.5 }, { mask: "1" }, { version: 1, ecc: "H" }]) returnsOrThrowsError(a, () => E.qrEncode("a".repeat(100), o), JSON.stringify(o));
});

await t.run();

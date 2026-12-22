// covers: contract dyna:serialize.msgPackDecode -- truncated and hostile bytes, depth limits, unencodable values, throwing getters
import "./data_serialize.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, throwingCoercer, hostileProxy, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as S from "dyna:serialize";

const t = suite("serialize-worst-case-msgPackDecode");
const D = load("serialize/serialize");
const DEC = [["msgPackDecode", "mp"], ["cborDecode", "cbor"]];
const doc = () => S.bsonEncode({ a: 1, b: "two", c: [1, 2, { d: new Date(0) }], e: new Uint8Array([1, 2, 3]), f: /x/i, g: 5n, h: null, i: 1.5 });

t.test("a declared length far beyond the input is refused before allocating", (a) => {
    for (const head of [[0xdd, 0xff, 0xff, 0xff, 0xff], [0xdf, 0xff, 0xff, 0xff, 0xff], [0xdb, 0xff, 0xff, 0xff, 0xff], [0xc6, 0x7f, 0xff, 0xff, 0xff]]) {
        a.throws(() => S.msgPackDecode(new Uint8Array(head)), undefined, "msgpack " + head);
    }
    for (const major of [2, 3, 4, 5]) for (const len of [[0x1a, 0xff, 0xff, 0xff, 0xff], [0x1b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff]]) {
        a.throws(() => S.cborDecode(new Uint8Array([(major << 5) | len[0], ...len.slice(1)])), undefined, "cbor major " + major);
    }
});

await t.run();

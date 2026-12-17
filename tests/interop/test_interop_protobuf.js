// covers: integration dyna:protobuf.Proto -- real Google protoc bidirectional wire interop
import { Proto } from "dyna:protobuf";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live Google protoc wire interop";
const PROTOC = sys.Which("protoc") || (file.exists("/opt/homebrew/bin/protoc") ? "/opt/homebrew/bin/protoc" : null);

const PROTO_SOURCE = `syntax = "proto3";
package interop;

enum Status {
  STATUS_UNKNOWN = 0;
  STATUS_ACTIVE = 1;
  STATUS_PAUSED = 2;
}

message Level4 {
  string leaf_text = 1;
  sint64 leaf_num = 2;
}

message Level3 {
  Level4 l4 = 1;
  uint32 code = 2;
}

message Level2 {
  Level3 l3 = 1;
  bool ok = 2;
}

message Level1 {
  Level2 l2 = 1;
  string tag = 2;
}

message FullRecord {
  int32 i32 = 1;
  int64 i64 = 2;
  uint32 u32 = 3;
  uint64 u64 = 4;
  sint32 s32 = 5;
  sint64 s64 = 6;
  fixed32 f32 = 7;
  fixed64 f64 = 8;
  sfixed32 sf32 = 9;
  sfixed64 sf64 = 10;
  float fl = 11;
  double db = 12;
  bool flag = 13;
  string text = 14;
  bytes raw = 15;
  Status status = 16;
  Level1 nested = 17;
  oneof choice {
    string choice_str = 18;
    int32 choice_num = 19;
  }
  map<string, int32> str_map = 20;
  map<int64, string> i64_map = 21;
  repeated int32 packed_nums = 22;
  repeated int32 unpacked_nums = 23 [packed = false];
  repeated string tags = 24;
}

message LargePayload {
  bytes blob = 1;
  repeated int32 items = 2;
}

message CompatV1 {
  int32 id = 1;
  string name = 2;
}

message CompatV2 {
  int32 id = 1;
  string name = 2;
  int32 extra_varint = 10;
  fixed64 extra_fixed64 = 11;
  string extra_str = 12;
  fixed32 extra_fixed32 = 13;
  Level4 extra_msg = 14;
}
`;

const LEVEL4_SCHEMA = {
    fields: [
        { name: "leaf_text", number: 1, type: "string" },
        { name: "leaf_num", number: 2, type: "sint64" },
    ],
};
const LEVEL3_SCHEMA = {
    fields: [
        { name: "l4", number: 1, type: "message", message: LEVEL4_SCHEMA },
        { name: "code", number: 2, type: "uint32" },
    ],
};
const LEVEL2_SCHEMA = {
    fields: [
        { name: "l3", number: 1, type: "message", message: LEVEL3_SCHEMA },
        { name: "ok", number: 2, type: "bool" },
    ],
};
const LEVEL1_SCHEMA = {
    fields: [
        { name: "l2", number: 1, type: "message", message: LEVEL2_SCHEMA },
        { name: "tag", number: 2, type: "string" },
    ],
};

const FULL_SCHEMA = {
    fields: [
        { name: "i32", number: 1, type: "int32" },
        { name: "i64", number: 2, type: "int64" },
        { name: "u32", number: 3, type: "uint32" },
        { name: "u64", number: 4, type: "uint64" },
        { name: "s32", number: 5, type: "sint32" },
        { name: "s64", number: 6, type: "sint64" },
        { name: "f32", number: 7, type: "fixed32" },
        { name: "f64", number: 8, type: "fixed64" },
        { name: "sf32", number: 9, type: "sfixed32" },
        { name: "sf64", number: 10, type: "sfixed64" },
        { name: "fl", number: 11, type: "float" },
        { name: "db", number: 12, type: "double" },
        { name: "flag", number: 13, type: "bool" },
        { name: "text", number: 14, type: "string" },
        { name: "raw", number: 15, type: "bytes" },
        { name: "status", number: 16, type: "enum" },
        { name: "nested", number: 17, type: "message", message: LEVEL1_SCHEMA },
        { name: "choice_str", number: 18, type: "string", oneof: "choice" },
        { name: "choice_num", number: 19, type: "int32", oneof: "choice" },
        { name: "str_map", number: 20, type: "message", map: true, keyType: "string", valueType: "int32" },
        { name: "i64_map", number: 21, type: "message", map: true, keyType: "int64", valueType: "string" },
        { name: "packed_nums", number: 22, type: "int32", repeated: true },
        { name: "unpacked_nums", number: 23, type: "int32", repeated: true, packed: false },
        { name: "tags", number: 24, type: "string", repeated: true },
    ],
};

const LARGE_SCHEMA = {
    fields: [
        { name: "blob", number: 1, type: "bytes" },
        { name: "items", number: 2, type: "int32", repeated: true },
    ],
};

const COMPAT_V1_SCHEMA = {
    fields: [
        { name: "id", number: 1, type: "int32" },
        { name: "name", number: 2, type: "string" },
    ],
};

function protocDecode(msgType, wireBytes, timeoutMs = 15000) {
    return sys.Exec(
        PROTOC,
        [`--proto_path=${tmpDir.toString()}`, `--decode=${msgType}`, protoPath],
        { input: wireBytes, encoding: "utf8", timeoutMs },
    );
}

function protocEncode(msgType, text, timeoutMs = 15000) {
    return sys.Exec(
        PROTOC,
        [`--proto_path=${tmpDir.toString()}`, `--encode=${msgType}`, protoPath],
        { input: text, encoding: "bytes", timeoutMs },
    );
}

const t = suite("interop_protobuf");
let tmpDir = null;
let protoPath = null;

t.before(() => {
    if (!LIVE || !PROTOC) return;
    tmpDir = file.makeTempDir("dyna-interop-proto-");
    protoPath = tmpDir.join("interop.proto").toString();
    file.writeFile(protoPath, PROTO_SOURCE);
});

t.after(() => {
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("All proto3 scalar, composite, 4-level nested, oneof, maps, packed/unpacked: DynaJS -> protoc -> DynaJS", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!PROTOC) a.skip("protoc binary not found on PATH");

    const msgA = {
        i32: -2147483648,
        i64: -1234567890123,
        u32: 4000000000,
        u64: 9007199254740991,
        s32: -500000,
        s64: -987654321098,
        f32: 305419896,
        f64: 123456789012345,
        sf32: -123456789,
        sf64: -5555555555555,
        fl: -2.25,
        db: 3.141592653589793,
        flag: true,
        text: "héllo-🚀-日本語",
        raw: new Uint8Array([0x00, 0x01, 0x41, 0x7f, 0x80, 0xff]),
        status: 2,
        nested: {
            tag: "lvl1",
            l2: {
                ok: true,
                l3: {
                    code: 4242,
                    l4: {
                        leaf_text: "deep-leaf-4",
                        leaf_num: -777777777,
                    },
                },
            },
        },
        choice_str: "picked-string-variant",
        str_map: { alpha: -10, beta: 42 },
        i64_map: { "100000000000": "big-pos", "-500": "neg-key" },
        packed_nums: [-5, 0, 42, 100000],
        unpacked_nums: [7, -8, 999],
        tags: ["one", "two-é"],
    };

    const wireA = Proto.encode(msgA, FULL_SCHEMA);
    const decA = protocDecode("interop.FullRecord", wireA);
    a.eq(decA.code, 0, `protoc --decode FullRecord failed: ${decA.stderr}`);
    a.ok(decA.stdout.includes("i32: -2147483648"), "i32");
    a.ok(decA.stdout.includes("i64: -1234567890123"), "i64");
    a.ok(decA.stdout.includes("u32: 4000000000"), "u32");
    a.ok(decA.stdout.includes("u64: 9007199254740991"), "u64");
    a.ok(decA.stdout.includes("s32: -500000"), "s32");
    a.ok(decA.stdout.includes("s64: -987654321098"), "s64");
    a.ok(decA.stdout.includes("f32: 305419896"), "f32");
    a.ok(decA.stdout.includes("f64: 123456789012345"), "f64");
    a.ok(decA.stdout.includes("sf32: -123456789"), "sf32");
    a.ok(decA.stdout.includes("sf64: -5555555555555"), "sf64");
    a.ok(decA.stdout.includes("fl: -2.25"), "fl");
    a.ok(decA.stdout.includes("flag: true"), "flag");
    a.ok(decA.stdout.includes("status: STATUS_PAUSED"), "status enum");
    a.ok(decA.stdout.includes('leaf_text: "deep-leaf-4"'), "4-level nested leaf_text");
    a.ok(decA.stdout.includes("leaf_num: -777777777"), "4-level nested leaf_num");
    a.ok(decA.stdout.includes('choice_str: "picked-string-variant"'), "oneof string variant");

    // Re-encode protoc's canonical text format back to wire bytes -> DynaJS Proto.decode
    const encBack = protocEncode("interop.FullRecord", decA.stdout);
    a.eq(encBack.code, 0, `protoc --encode FullRecord failed: ${new TextDecoder().decode(encBack.stderr)}`);
    const rt = Proto.decode(encBack.stdout, FULL_SCHEMA);
    a.eq(rt.i32, msgA.i32);
    a.eq(rt.i64, msgA.i64);
    a.eq(rt.u32, msgA.u32);
    a.eq(rt.u64, msgA.u64);
    a.eq(rt.s32, msgA.s32);
    a.eq(rt.s64, msgA.s64);
    a.eq(rt.f32, msgA.f32);
    a.eq(rt.f64, msgA.f64);
    a.eq(rt.sf32, msgA.sf32);
    a.eq(rt.sf64, msgA.sf64);
    a.eq(rt.fl, msgA.fl);
    a.eq(rt.db, msgA.db);
    a.eq(rt.flag, true);
    a.eq(rt.text, msgA.text);
    a.deep(Array.from(rt.raw), Array.from(msgA.raw));
    a.eq(rt.status, 2);
    a.deep(rt.nested, msgA.nested);
    a.eq(rt.choice_str, "picked-string-variant");
    a.eq(rt.choice_num, undefined);
    a.deep(rt.str_map, msgA.str_map);
    a.deep(rt.i64_map, msgA.i64_map);
    a.deep(rt.packed_nums, msgA.packed_nums);
    a.deep(rt.unpacked_nums, msgA.unpacked_nums);
    a.deep(rt.tags, msgA.tags);

    // Switch oneof active variant to choice_num
    const wireB = Proto.encode({ choice_num: 98765 }, FULL_SCHEMA);
    const decB = protocDecode("interop.FullRecord", wireB);
    a.eq(decB.code, 0, `protoc --decode oneof num failed: ${decB.stderr}`);
    a.eq(decB.stdout.trim(), "choice_num: 98765");
    const encB = protocEncode("interop.FullRecord", "choice_num: -4321\n");
    a.eq(encB.code, 0);
    const rtB = Proto.decode(encB.stdout, FULL_SCHEMA);
    a.eq(rtB.choice_num, -4321);
    a.eq(rtB.choice_str, undefined);
});

t.test("Large payload: 256 KiB bytes + 1,000-element repeated int32 round-trip through protoc", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!PROTOC) a.skip("protoc binary not found on PATH");

    const blob = new Uint8Array(256 * 1024);
    for (let i = 0; i < blob.length; i++) {
        blob[i] = (i * 73 + (i >> 8)) & 0xff;
    }
    const items = new Array(1000);
    for (let i = 0; i < 1000; i++) {
        items[i] = (i % 2 === 0 ? 1 : -1) * (i * 13 + 7);
    }

    const wire = Proto.encode({ blob, items }, LARGE_SCHEMA);
    const dec = protocDecode("interop.LargePayload", wire, 30000);
    a.eq(dec.code, 0, `protoc --decode LargePayload failed: ${dec.stderr}`);
    a.ok(dec.stdout.length > 256 * 1024, "protoc decoded large payload text");

    const enc = protocEncode("interop.LargePayload", dec.stdout, 30000);
    a.eq(enc.code, 0, `protoc --encode LargePayload failed: ${new TextDecoder().decode(enc.stderr)}`);

    const rt = Proto.decode(enc.stdout, LARGE_SCHEMA);
    a.eq(rt.blob.length, blob.length, "256 KiB blob length");
    let firstDiff = -1;
    for (let i = 0; i < blob.length; i++) {
        if (rt.blob[i] !== blob[i]) {
            firstDiff = i;
            break;
        }
    }
    a.eq(firstDiff, -1, "256 KiB blob matches byte-for-byte");
    a.eq(rt.items.length, 1000, "1,000 repeated elements");
    a.deep(rt.items, items, "all 1,000 repeated int32 values match");
});

t.test("Unknown fields / wire compatibility: protoc v2 message decoded cleanly by DynaJS v1 schema", (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!PROTOC) a.skip("protoc binary not found on PATH");

    const v2Text = [
        "id: 4242",
        'name: "v1-known-field"',
        "extra_varint: 999999",
        "extra_fixed64: 18446744073709551615",
        'extra_str: "unknown-string-payload-ignored-by-v1"',
        "extra_fixed32: 3735928559",
        "extra_msg {",
        '  leaf_text: "nested-unknown"',
        "  leaf_num: -123456789",
        "}",
    ].join("\n");

    const encV2 = protocEncode("interop.CompatV2", v2Text);
    a.eq(encV2.code, 0, `protoc --encode CompatV2 failed: ${new TextDecoder().decode(encV2.stderr)}`);
    a.ok(encV2.stdout.length > 40, "v2 wire bytes include extra fields");

    const decodedV1 = Proto.decode(encV2.stdout, COMPAT_V1_SCHEMA);
    a.eq(decodedV1.id, 4242, "v1 id preserved");
    a.eq(decodedV1.name, "v1-known-field", "v1 name preserved");
    a.eq(decodedV1.extra_varint, undefined, "unknown varint not leaked");
    a.eq(decodedV1.extra_str, undefined, "unknown string not leaked");
});

await t.run();

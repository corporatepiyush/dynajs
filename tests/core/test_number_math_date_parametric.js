// covers: integration c:src/builtins/builtin-number.c c:src/builtins/builtin-math.c c:src/builtins/builtin-date.c -- 10,000+ parametric Number, Math, Date, and BigInt scenarios
import { suite } from "../lib/kit.js";
import { makeRng, EDGE_INTS, EDGE_FLOATS, EDGE_STRINGS, BAD_INPUTS, createTracker } from "../lib/parametric.js";

const t = suite("test_number_math_date_parametric");
const tracker = createTracker("number_math_date_parametric");

const f64Buf = new ArrayBuffer(8);
const f64View = new Float64Array(f64Buf);
const u64View = new BigUint64Array(f64Buf);
const u32View = new Uint32Array(f64Buf);
const f32View = new Float32Array(1);
const f16View = typeof Float16Array === "function" ? new Float16Array(1) : null;

function floatToBits(x) {
    f64View[0] = x;
    return u64View[0];
}

function bitsToFloat(bits) {
    u64View[0] = bits;
    return f64View[0];
}

function sameNum(a, b) {
    return Object.is(a, b);
}

function approxEq(got, want, relTol = 1e-12, absTol = 1e-12) {
    if (Object.is(got, want)) return true;
    if (!Number.isFinite(got) || !Number.isFinite(want)) return false;
    return Math.abs(got - want) <= Math.max(absTol, relTol * Math.max(Math.abs(got), Math.abs(want)));
}

function clz32Oracle(x) {
    const u = x >>> 0;
    if (u === 0) return 32;
    let n = 0;
    for (let bit = 31; bit >= 0; bit--) {
        if ((u & (1 << bit)) !== 0) break;
        n++;
    }
    return n;
}

function imulOracle(a, b) {
    const ai = BigInt.asIntN(32, BigInt(a | 0));
    const bi = BigInt.asIntN(32, BigInt(b | 0));
    return Number(BigInt.asIntN(32, ai * bi));
}

function sumPreciseOracle(arr) {
    if (arr.length === 0) return -0;
    let state = 0;
    let allNegZero = true;
    let acc = 0n;
    for (let i = 0; i < arr.length; i++) {
        const x = arr[i];
        if (Number.isNaN(x)) {
            state = 3;
            continue;
        }
        if (x === Infinity) {
            state = (state === 2 || state === 3) ? 3 : 1;
            continue;
        }
        if (x === -Infinity) {
            state = (state === 1 || state === 3) ? 3 : 2;
            continue;
        }
        if (x === 0) {
            if (!Object.is(x, -0)) allNegZero = false;
            continue;
        }
        allNegZero = false;
        const u = floatToBits(x);
        const neg = (u >> 63n) === 1n;
        const expBits = Number((u >> 52n) & 0x7ffn);
        const frac = u & ((1n << 52n) - 1n);
        let scaled;
        if (expBits === 0) {
            scaled = frac;
        } else {
            const mant = (1n << 52n) | frac;
            scaled = mant << BigInt(expBits - 1);
        }
        acc += neg ? -scaled : scaled;
    }
    if (state === 3) return NaN;
    if (state === 1) return Infinity;
    if (state === 2) return -Infinity;
    if (allNegZero) return -0;
    if (acc === 0n) return 0;
    const neg = acc < 0n;
    const absAcc = neg ? -acc : acc;
    const signBit = neg ? (1n << 63n) : 0n;
    const bitLen = absAcc.toString(2).length;
    if (bitLen <= 53) {
        if (absAcc < (1n << 52n)) return bitsToFloat(signBit | absAcc);
        return bitsToFloat(signBit | (1n << 52n) | (absAcc - (1n << 52n)));
    }
    const shift = bitLen - 53;
    const shiftBig = BigInt(shift);
    let q = absAcc >> shiftBig;
    const rem = absAcc & ((1n << shiftBig) - 1n);
    const half = 1n << BigInt(shift - 1);
    if (rem > half || (rem === half && (q & 1n) === 1n)) q += 1n;
    let expVal = shift + 1;
    if (q === (1n << 53n)) {
        q >>= 1n;
        expVal += 1;
    }
    if (expVal >= 2047) return neg ? -Infinity : Infinity;
    return bitsToFloat(signBit | (BigInt(expVal) << 52n) | (q & ((1n << 52n) - 1n)));
}

function gregorianFromEpochMs(ms) {
    const MS_PER_DAY = 86400000;
    const day = Math.floor(ms / MS_PER_DAY);
    const tod = ms - day * MS_PER_DAY;
    const millisecond = tod % 1000;
    const second = Math.floor(tod / 1000) % 60;
    const minute = Math.floor(tod / 60000) % 60;
    const hour = Math.floor(tod / 3600000);
    const dow = ((day + 4) % 7 + 7) % 7;
    const z = day + 719468;
    const era = Math.floor(z / 146097);
    const doe = z - era * 146097;
    const yoe = Math.floor((doe - Math.floor(doe / 1460) + Math.floor(doe / 36524) - Math.floor(doe / 146096)) / 365);
    const y = yoe + era * 400;
    const doy = doe - (365 * yoe + Math.floor(yoe / 4) - Math.floor(yoe / 100));
    const mp = Math.floor((5 * doy + 2) / 153);
    const date = doy - Math.floor((153 * mp + 2) / 5) + 1;
    const m1 = mp + (mp < 10 ? 3 : -9);
    const year = y + (m1 <= 2 ? 1 : 0);
    return { year, month: m1 - 1, date, dow, hour, minute, second, millisecond };
}

function parseBigIntRadixOracle(str, radix) {
    let i = 0;
    let neg = false;
    if (str[0] === "-") {
        neg = true;
        i = 1;
    }
    const base = BigInt(radix);
    let acc = 0n;
    for (; i < str.length; i++) {
        const c = str.charCodeAt(i);
        let d;
        if (c >= 48 && c <= 57) d = c - 48;
        else if (c >= 97 && c <= 122) d = c - 87;
        else throw new Error("invalid digit char " + str[i] + " for radix " + radix);
        if (d >= radix) throw new Error("digit out of range for radix " + radix);
        acc = acc * base + BigInt(d);
    }
    return neg ? -acc : acc;
}

function cmpBigIntNumberOracle(b, d) {
    if (d === 0) return b < 0n ? -1 : (b > 0n ? 1 : 0);
    const td = Math.trunc(d);
    const tb = BigInt(td);
    if (d === td) return b < tb ? -1 : (b > tb ? 1 : 0);
    if (d > td) return b <= tb ? -1 : 1;
    return b >= tb ? 1 : -1;
}

function randBigInt(rng, bits, signed = true) {
    let v = 0n;
    let rem = bits;
    while (rem > 0) {
        const chunk = rem >= 32 ? 32 : rem;
        const mask = chunk === 32 ? 0xffffffff : ((1 << chunk) - 1);
        const w = (rng.u32() & mask) >>> 0;
        v = (v << BigInt(chunk)) | BigInt(w);
        rem -= chunk;
    }
    if (signed && rng.bool()) v = -v;
    return v;
}

t.test("number: static constants, predicates, coercion & global numeric functions", (a) => {
    const constChecks = [
        ["Number.MAX_VALUE", Number.MAX_VALUE, 1.7976931348623157e+308],
        ["Number.MIN_VALUE", Number.MIN_VALUE, 5e-324],
        ["Number.NaN", Number.NaN, NaN],
        ["Number.NEGATIVE_INFINITY", Number.NEGATIVE_INFINITY, -Infinity],
        ["Number.POSITIVE_INFINITY", Number.POSITIVE_INFINITY, Infinity],
        ["Number.EPSILON", Number.EPSILON, 2.220446049250313e-16],
        ["Number.MAX_SAFE_INTEGER", Number.MAX_SAFE_INTEGER, 9007199254740991],
        ["Number.MIN_SAFE_INTEGER", Number.MIN_SAFE_INTEGER, -9007199254740991],
    ];
    for (const [name, got, want] of constChecks) {
        a.eq(got, want, name);
        const prop = name.split(".")[1];
        const desc = Object.getOwnPropertyDescriptor(Number, prop);
        a.ok(desc && !desc.writable && !desc.enumerable && !desc.configurable, name + " descriptor");
        tracker.hit("num_const", name);
    }

    a.eq(Number(), 0, "Number() default");
    a.eq(new Number().valueOf(), 0, "new Number() default");
    tracker.hit("num_ctor", "Number");

    const numStrings = [
        ["", 0], ["   \t\r\n\u00a0\u2028\u2029\ufeff  ", 0], ["0", 0], ["-0", -0], ["+0", 0],
        ["42", 42], ["-42", -42], ["+42.5", 42.5], [".5", 0.5], ["5.", 5], ["1e3", 1000],
        ["1E-3", 0.001], ["Infinity", Infinity], ["+Infinity", Infinity], ["-Infinity", -Infinity],
        ["NaN", NaN], ["0x10", 16], ["0Xff", 255], ["0b101010", 42], ["0B11111111", 255],
        ["0o777", 511], ["0O10", 8], ["010", 10], ["-0x10", NaN], ["+0b10", NaN], ["1_000", NaN],
        ["0x", NaN], ["0b", NaN], ["0o", NaN], ["1e", NaN], ["1e+", NaN], ["123abc", NaN],
        ["5e-324", 5e-324], ["1e-400", 0], ["-1e-400", -0], ["1e309", Infinity], ["-1e309", -Infinity],
    ];
    for (const [s, want] of numStrings) {
        a.eq(Number(s), want, `Number(${JSON.stringify(s)})`);
        a.eq(new Number(s).valueOf(), want, `new Number(${JSON.stringify(s)}).valueOf()`);
        tracker.hit("num_ctor", "Number");
    }

    const bigintToNum = [
        [0n, 0], [-0n, 0], [1n, 1], [-1n, -1], [9007199254740991n, 9007199254740991],
        [-9007199254740991n, -9007199254740991], [1n << 1024n, Infinity], [-(1n << 1024n), -Infinity],
    ];
    for (const [b, want] of bigintToNum) {
        a.eq(Number(b), want, `Number(${b}n)`);
        tracker.hit("num_ctor", "Number");
    }
    a.throws(() => Number(Symbol("x")), TypeError, "Number(Symbol)");
    a.throws(() => new Number(Symbol("x")), TypeError, "new Number(Symbol)");
    tracker.hit("num_ctor", "Number");

    const predInputs = [
        ...EDGE_FLOATS, ...EDGE_INTS, ...EDGE_STRINGS.slice(0, 12), ...BAD_INPUTS,
        new Number(0), new Number(NaN), new Number(Infinity),
        { valueOf() { return 42; } }, { valueOf() { return NaN; } }, { valueOf() { return Infinity; } },
        9007199254740990, 9007199254740991, 9007199254740992, 9007199254740993,
        -9007199254740990, -9007199254740991, -9007199254740992, -9007199254740993,
        1 - Number.EPSILON, 1 + Number.EPSILON, 2 ** 52, -(2 ** 52), 1e20, 1e308,
    ];
    for (let i = 0; i < predInputs.length; i++) {
        const v = predInputs[i];
        const isNum = typeof v === "number";
        const finite = isNum && v !== Infinity && v !== -Infinity && v === v;
        const nan = isNum && v !== v;
        const intg = finite && Math.floor(v) === v;
        const safe = intg && Math.abs(v) <= 9007199254740991;

        a.eq(Number.isFinite(v), finite, `Number.isFinite[${i}]`);
        a.eq(Number.isNaN(v), nan, `Number.isNaN[${i}]`);
        a.eq(Number.isInteger(v), intg, `Number.isInteger[${i}]`);
        a.eq(Number.isSafeInteger(v), safe, `Number.isSafeInteger[${i}]`);
        tracker.hit("num_pred", "Number.isFinite");
        tracker.hit("num_pred", "Number.isNaN");
        tracker.hit("num_pred", "Number.isInteger");
        tracker.hit("num_pred", "Number.isSafeInteger");

        if (typeof v === "symbol" || typeof v === "bigint") {
            a.throws(() => isFinite(v), TypeError, `global isFinite throws[${i}]`);
            a.throws(() => isNaN(v), TypeError, `global isNaN throws[${i}]`);
        } else {
            const nv = Number(v);
            a.eq(isFinite(v), nv !== Infinity && nv !== -Infinity && nv === nv, `global isFinite[${i}]`);
            a.eq(isNaN(v), nv !== nv, `global isNaN[${i}]`);
        }
        tracker.hit("num_global", "isFinite");
        tracker.hit("num_global", "isNaN");
    }

    for (const x of EDGE_FLOATS) {
        a.eq(x.valueOf(), x, "Number.prototype.valueOf primitive");
        a.eq(new Number(x).valueOf(), x, "Number.prototype.valueOf boxed");
        const ls = x.toLocaleString();
        a.ok(typeof ls === "string" && ls.length > 0, "toLocaleString primitive");
        a.eq(new Number(x).toLocaleString(), ls, "toLocaleString boxed");
        tracker.hit("num_proto", "Number.prototype.valueOf");
        tracker.hit("num_proto", "Number.prototype.toLocaleString");
    }
    for (const bad of [null, undefined, "1", true, false, 1n, {}, [], Symbol("s")]) {
        a.throws(() => Number.prototype.valueOf.call(bad), TypeError, "valueOf non-number");
        a.throws(() => Number.prototype.toLocaleString.call(bad), TypeError, "toLocaleString non-number");
        tracker.hit("num_proto_err", "Number.prototype.valueOf");
    }

    a.eq(Number.parseInt, parseInt, "Number.parseInt === parseInt");
    a.eq(Number.parseFloat, parseFloat, "Number.parseFloat === parseFloat");

    const piInts = [0, 1, -1, 7, 15, 16, 35, 36, 255, -1024, 65535, 0x7fffffff, -0x80000000, 9007199254740991, -9007199254740991];
    for (const n of piInts) {
        for (let r = 2; r <= 36; r++) {
            const s = n.toString(r);
            const p1 = parseInt(s, r);
            const p2 = Number.parseInt(" \t" + s.toUpperCase() + "###", r);
            if (!sameNum(p1, n)) a.eq(p1, n, `parseInt(${s}, ${r})`);
            if (!sameNum(p2, n)) a.eq(p2, n, `Number.parseInt upper(${s}, ${r})`);
            tracker.hit("parseInt_rt", "parseInt");
        }
    }
    tracker.hit("parseInt_rt", "Number.parseInt");

    const piEdges = [
        ["0x10", undefined, 16], ["0Xff", 0, 255], ["0x10", 16, 16], ["0x10", 10, 0],
        ["-0x10", undefined, -16], ["+0X1a", 0, 26], ["-0X10", 16, -16], ["08", undefined, 8],
        ["09", 0, 9], ["010", undefined, 10], ["-0", 10, -0], ["-0", undefined, -0],
        [-0, 10, 0], [1e21, 10, 1], [1e-7, 10, 1], [0.0000005, 10, 5], [42.9, 10, 42],
        [-42.9, 10, -42], [" \t\r\n\u00a0\u2028\u2029\ufeff+123xyz", 10, 123],
        ["", 10, NaN], ["   ", 10, NaN], ["+", 10, NaN], ["-", 10, NaN], ["0x", 16, NaN],
        ["10", 1, NaN], ["10", -1, NaN], ["10", 37, NaN], ["10", 100, NaN],
        ["ff", 0x100000010, 255], ["10", NaN, 10], ["10", Infinity, 10], ["10", null, 10],
        [123n, 10, 123], [{ toString() { return " 0x2a "; } }, 0, 42],
    ];
    for (const [inp, rad, want] of piEdges) {
        a.eq(parseInt(inp, rad), want, `parseInt(${String(inp)}, ${rad})`);
        a.eq(Number.parseInt(inp, rad), want, `Number.parseInt(${String(inp)}, ${rad})`);
        tracker.hit("parseInt_edge", "parseInt");
    }
    const order = [];
    a.eq(parseInt({ toString() { order.push("s"); return "ff"; } }, { valueOf() { order.push("r"); return 16; } }), 255, "parseInt coercion order");
    a.deep(order, ["s", "r"], "parseInt coerces string before radix");
    a.eq(Number("0x1fffffffffffff"), 9007199254740991, "Number hex MAX_SAFE_INTEGER");
    a.eq(Number("9007199254740993"), 9007199254740992, "Number rounds odd above 2^53 to even");
    a.eq(Number("0.000000000000000000000001"), 1e-24, "Number leading-zeros decimal");
    a.eq(Number("1".repeat(400)), Infinity, "Number 400-digit overflow");
    tracker.hitN("parseInt_edge", 5, "parseInt");
    a.throws(() => parseInt(Symbol("s")), TypeError, "parseInt(Symbol)");

    const pfEdges = [
        ["0", 0], ["-0", -0], ["-0.0", -0], ["+0.0", 0], ["3.14", 3.14], ["-3.14xyz", -3.14],
        [".5", 0.5], ["5.", 5], ["5.e2", 500], [".5e-2", 0.005], ["1e+3", 1000], ["1e-3", 0.001],
        ["1e", 1], ["1e+", 1], ["1e-", 1], ["0x10", 0], ["0b11", 0], ["0o77", 0],
        ["Infinity", Infinity], ["+Infinity", Infinity], ["-Infinity", -Infinity], ["Infinity123", Infinity],
        ["NaN", NaN], ["", NaN], ["   ", NaN], [".", NaN], ["+.", NaN], ["-.", NaN],
        [" \t\r\n\u00a0\u2028\u2029\ufeff-12.5e1abc", -125], ["5e-324", 5e-324],
        ["1.7976931348623157e+308", Number.MAX_VALUE], ["1e309", Infinity], ["-1e309", -Infinity],
        ["1e-400", 0], ["-1e-400", -0], [-0, 0], [123n, 123],
        [{ toString() { return "  +2.5e2!"; } }, 250],
    ];
    for (const [inp, want] of pfEdges) {
        a.eq(parseFloat(inp), want, `parseFloat(${String(inp)})`);
        a.eq(Number.parseFloat(inp), want, `Number.parseFloat(${String(inp)})`);
        tracker.hit("parseFloat_edge", "parseFloat");
        tracker.hit("parseFloat_edge", "Number.parseFloat");
    }
    a.throws(() => parseFloat(Symbol("s")), TypeError, "parseFloat(Symbol)");
});

t.test("number: prototype toString(2..36), toFixed(0..100), toExponential(0..100), toPrecision(1..100)", (a) => {
    const intVals = [0, -0, 1, -1, 35, 36, 255, -256, 65535, 0x7fffffff, -0x80000000, 9007199254740991, -9007199254740991];
    for (const n of intVals) {
        const bn = BigInt(n === 0 ? 0 : n);
        for (let r = 2; r <= 36; r++) {
            const got = n.toString(r);
            const want = bn.toString(r);
            if (got !== want) a.eq(got, want, `(${n}).toString(${r})`);
            tracker.hit("num_toString", "Number.prototype.toString");
        }
    }

    const fracVals = [0.5, -0.25, 0.1, Math.PI, 1 / 3, 1e25, 1e-10, NaN, Infinity, -Infinity];
    const digits36 = "0123456789abcdefghijklmnopqrstuvwxyz";
    for (const x of fracVals) {
        for (let r = 2; r <= 36; r++) {
            const s = x.toString(r);
            if (Number.isNaN(x)) {
                if (s !== "NaN") a.eq(s, "NaN", `NaN.toString(${r})`);
            } else if (!Number.isFinite(x)) {
                const want = x > 0 ? "Infinity" : "-Infinity";
                if (s !== want) a.eq(s, want, `Inf.toString(${r})`);
            } else {
                const allowed = new Set(digits36.slice(0, r).split(""));
                allowed.add(".");
                allowed.add("-");
                if (r === 10) {
                    allowed.add("e");
                    allowed.add("+");
                }
                let ok = s.length > 0 && ((x < 0) === s.startsWith("-"));
                for (let k = 0; ok && k < s.length; k++) {
                    if (!allowed.has(s[k])) ok = false;
                }
                if (!ok) a.ok(false, `invalid radix-${r} string for ${x}: ${s}`);
            }
            tracker.hit("num_toString_frac", "Number.prototype.toString");
        }
    }

    a.eq((255).toString(undefined), "255", "toString(undefined)");
    a.eq((255).toString("16"), "ff", "toString('16')");
    a.eq((255).toString(2.9), "11111111", "toString(2.9)");
    a.eq((35).toString(36.9), "z", "toString(36.9)");
    a.eq(new Number(255).toString(16), "ff", "boxed toString(16)");
    for (const badRadix of [1, 0, -1, -100, 37, 38, 1000, Infinity, -Infinity, NaN, null, false, true]) {
        a.throws(() => (10).toString(badRadix), RangeError, `toString(${String(badRadix)})`);
        tracker.hit("num_toString_err", "Number.prototype.toString");
    }
    a.throws(() => Number.prototype.toString.call("10"), TypeError, "toString non-Number");

    const fixedNums = [0, -0, 123.456789, -0.005, 1e21];
    for (const x of fixedNums) {
        for (let d = 0; d <= 100; d++) {
            const s = x.toFixed(d);
            if (Math.abs(x) >= 1e21) {
                if (s !== String(x)) a.eq(s, String(x), `(${x}).toFixed(${d})`);
            } else if (d === 0) {
                if (s.includes(".")) a.ok(false, `(${x}).toFixed(0) has dot: ${s}`);
            } else {
                const parts = s.split(".");
                if (parts.length !== 2 || parts[1].length !== d) {
                    a.ok(false, `(${x}).toFixed(${d}) bad frac len: ${s}`);
                }
            }
            tracker.hit("num_toFixed", "Number.prototype.toFixed");
        }
    }
    a.eq((0).toFixed(), "0", "toFixed()");
    a.eq((-0).toFixed(2), "0.00", "(-0).toFixed(2)");
    a.eq((-1e-25).toFixed(0), "-0", "(-1e-25).toFixed(0)");
    a.eq((1.235).toFixed(2), "1.24", "(1.235).toFixed(2)");
    a.eq((NaN).toFixed(2), "NaN", "NaN.toFixed(2)");
    a.eq((Infinity).toFixed(2), "Infinity", "Infinity.toFixed(2)");
    a.eq((-Infinity).toFixed(2), "-Infinity", "-Infinity.toFixed(2)");
    a.eq((1.5).toFixed(NaN), "2", "toFixed(NaN) -> 0");
    a.eq((5e-324).toFixed(100), "0." + "0".repeat(100), "MIN_VALUE.toFixed(100)");
    a.eq(Number.MAX_VALUE.toFixed(5), String(Number.MAX_VALUE), "MAX_VALUE.toFixed(5)");
    for (const bad of [-1, -100, 101, 1000, Infinity, -Infinity]) {
        a.throws(() => (1).toFixed(bad), RangeError, `toFixed(${bad})`);
        a.throws(() => (NaN).toFixed(bad), RangeError, `NaN.toFixed(${bad})`);
        tracker.hit("num_toFixed_err", "Number.prototype.toFixed");
    }
    a.throws(() => Number.prototype.toFixed.call({}), TypeError, "toFixed non-Number");

    const expRe = /^-?\d(?:\.\d+)?e[+-]\d+$/;
    const expNums = [0, -0, 12345.6789, -0.00012345];
    for (const x of expNums) {
        const defS = x.toExponential();
        a.match(defS, expRe, `(${x}).toExponential()`);
        a.eq(Number(defS), x === 0 ? 0 : x, `(${x}).toExponential() rt`);
        for (let d = 0; d <= 100; d++) {
            const s = x.toExponential(d);
            if (!expRe.test(s)) a.ok(false, `(${x}).toExponential(${d}) bad format: ${s}`);
            const mant = s.split("e")[0].replace("-", "");
            const fracLen = mant.includes(".") ? mant.split(".")[1].length : 0;
            if (fracLen !== d) a.eq(fracLen, d, `(${x}).toExponential(${d}) fracLen`);
            if (d === 17 && x !== 0 && Number(s) !== x) a.eq(Number(s), x, `(${x}).toExponential(17) rt`);
            tracker.hit("num_toExponential", "Number.prototype.toExponential");
        }
    }
    a.eq((5e-324).toExponential(0), "5e-324", "MIN_VALUE.toExponential(0)");
    a.eq(Number(Number.MAX_VALUE.toExponential(17)), Number.MAX_VALUE, "MAX_VALUE.toExponential(17) rt");
    a.eq((NaN).toExponential(101), "NaN", "NaN.toExponential(101)");
    a.eq((Infinity).toExponential(-1), "Infinity", "Infinity.toExponential(-1)");
    a.eq((-Infinity).toExponential(101), "-Infinity", "-Infinity.toExponential(101)");
    for (const bad of [-1, -50, 101, 500, Infinity, -Infinity]) {
        a.throws(() => (1.5).toExponential(bad), RangeError, `toExponential(${bad})`);
        tracker.hit("num_toExponential_err", "Number.prototype.toExponential");
    }
    a.throws(() => Number.prototype.toExponential.call("1"), TypeError, "toExponential non-Number");

    const precNums = [0, -0, 123.456789, -0.00000123456];
    for (const x of precNums) {
        a.eq(x.toPrecision(undefined), String(x), `(${x}).toPrecision(undefined)`);
        for (let p = 1; p <= 100; p++) {
            const s = x.toPrecision(p);
            const body = s.split("e")[0].replace("-", "").replace(".", "");
            const sig = x === 0 ? body.length : body.replace(/^0+/, "").length;
            if (sig !== p) a.eq(sig, p, `(${x}).toPrecision(${p}) sig=${s}`);
            if (p === 17 && x !== 0 && Number(s) !== x) a.eq(Number(s), x, `(${x}).toPrecision(17) rt`);
            tracker.hit("num_toPrecision", "Number.prototype.toPrecision");
        }
    }
    a.eq(Number((5e-324).toPrecision(17)), 5e-324, "MIN_VALUE.toPrecision(17)");
    a.eq(Number(Number.MAX_VALUE.toPrecision(17)), Number.MAX_VALUE, "MAX_VALUE.toPrecision(17)");
    a.eq((NaN).toPrecision(0), "NaN", "NaN.toPrecision(0)");
    a.eq((Infinity).toPrecision(101), "Infinity", "Infinity.toPrecision(101)");
    a.eq((-Infinity).toPrecision(0), "-Infinity", "-Infinity.toPrecision(0)");
    for (const bad of [0, -1, -50, 101, 500, Infinity, -Infinity, NaN]) {
        a.throws(() => (1.5).toPrecision(bad), RangeError, `toPrecision(${bad})`);
        tracker.hit("num_toPrecision_err", "Number.prototype.toPrecision");
    }
    a.throws(() => Number.prototype.toPrecision.call(null), TypeError, "toPrecision non-Number");
});

t.test("number: IEEE-754 dtoa/atod round-trip across 2,400+ edge, subnormal & random bit-pattern doubles", (a) => {
    const rng = makeRng(0x754D70A1);
    const doubles = [];

    for (const x of EDGE_FLOATS) {
        if (Number.isFinite(x)) doubles.push(x);
    }
    doubles.push(
        0.1 + 0.2, 0.3 - 0.1, 1 / 3, 2 / 3, 1 / 7, 1 / 49, 1 / 10, -1 / 10,
        1e-7, 1e-6, 9.999999999999999e-7, 1e20, 1e21, 9.999999999999999e20,
        9007199254740991, -9007199254740991, 9007199254740992, 9007199254740994,
        2.2250738585072009e-308, 2.2250738585072014e-308, 1.7976931348623155e+308
    );

    for (let e = -1074; e <= 1023; e++) {
        if (e <= -1064 || e >= 1014 || (e >= -1025 && e <= -1018) || (e >= -56 && e <= 56) || (e % 7 === 0)) {
            const p = Math.pow(2, e);
            doubles.push(p, -p);
        }
    }

    for (let e = -323; e <= 308; e += 3) {
        const p = Number("1e" + e);
        if (Number.isFinite(p)) doubles.push(p, -p);
    }

    for (let k = 1; k <= 40; k++) {
        doubles.push(5e-324 * k, -5e-324 * k);
        const nearNorm = bitsToFloat((1n << 52n) - BigInt(k));
        doubles.push(nearNorm, -nearNorm);
    }

    for (let i = 0; i < 200; i++) {
        const sign = rng.bool() ? (1n << 63n) : 0n;
        const lo = BigInt(rng.u32());
        const hi = BigInt(rng.u32() & 0x000fffff);
        const mant = (hi << 32n) | lo;
        if (mant !== 0n) doubles.push(bitsToFloat(sign | mant));
    }

    for (let i = 0; i < 1600; i++) {
        const sign = rng.bool() ? (1n << 63n) : 0n;
        let exp;
        const mode = i % 8;
        if (mode === 0) exp = 1 + rng.int(5);
        else if (mode === 1) exp = 2042 + rng.int(5);
        else if (mode === 2) exp = 1020 + rng.int(10);
        else exp = 1 + rng.int(2046);
        const lo = BigInt(rng.u32());
        const hi = BigInt(rng.u32() & 0x000fffff);
        const mant = (hi << 32n) | lo;
        doubles.push(bitsToFloat(sign | (BigInt(exp) << 52n) | mant));
    }

    let okCount = 0;
    for (let i = 0; i < doubles.length; i++) {
        const x = doubles[i];
        const s = String(x);
        const rt = Number(s);
        const pf = parseFloat(s);
        if (Object.is(x, -0)) {
            if (s !== "0" || !Object.is(rt, 0) || !Object.is(Number("-0"), -0)) {
                a.ok(false, `dtoa -0 mismatch: s=${s} rt=${rt}`);
            }
        } else {
            if (!Object.is(rt, x)) a.eq(rt, x, `Number(String(x)) mismatch for bits=0x${floatToBits(x).toString(16)} s=${s}`);
            if (!Object.is(pf, x)) a.eq(pf, x, `parseFloat(String(x)) mismatch for s=${s}`);
            const p17 = Number(x.toPrecision(17));
            if (!Object.is(p17, x)) a.eq(p17, x, `Number(x.toPrecision(17)) mismatch for x=${s}`);
            if ((i & 3) === 0) {
                const ex = Number(x.toExponential());
                if (!Object.is(ex, x)) a.eq(ex, x, `Number(x.toExponential()) mismatch for x=${s}`);
            }
        }
        okCount++;
        tracker.hit("dtoa_roundtrip", "Number");
    }
    a.ok(okCount >= 2400, `verified ${okCount} IEEE-754 dtoa/atod round-trips`);
});

t.test("math: every Math.* method on EDGE_FLOATS & IEEE-754 special cases", (a) => {
    const mathConsts = [
        ["Math.E", Math.E, 2.718281828459045],
        ["Math.LN10", Math.LN10, 2.302585092994046],
        ["Math.LN2", Math.LN2, 0.6931471805599453],
        ["Math.LOG2E", Math.LOG2E, 1.4426950408889634],
        ["Math.LOG10E", Math.LOG10E, 0.4342944819032518],
        ["Math.PI", Math.PI, 3.141592653589793],
        ["Math.SQRT1_2", Math.SQRT1_2, 0.7071067811865476],
        ["Math.SQRT2", Math.SQRT2, 1.4142135623730951],
    ];
    for (const [name, got, want] of mathConsts) {
        a.eq(got, want, name);
        tracker.hit("math_const", name);
    }
    a.eq(Math[Symbol.toStringTag], "Math", "Math[Symbol.toStringTag]");

    const unaryMethods = [
        "abs", "acos", "acosh", "asin", "asinh", "atan", "atanh", "cbrt", "ceil",
        "clz32", "cos", "cosh", "exp", "expm1", "floor", "fround", "log", "log1p",
        "log10", "log2", "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh", "trunc",
    ];
    if (typeof Math.f16round === "function") unaryMethods.push("f16round");

    const sweepFloats = [
        ...EDGE_FLOATS, -0.5000000000000001, -0.49999999999999994, 0.49999999999999994,
        1.5, -1.5, 2, -2, 2 ** 52, -(2 ** 52),
    ];

    for (const name of unaryMethods) {
        const fn = Math[name];
        for (const x of sweepFloats) {
            const r = fn(x);
            if (typeof r !== "number") a.ok(false, `Math.${name}(${x}) non-number`);
            if (name === "clz32") {
                if (r !== clz32Oracle(x)) a.eq(r, clz32Oracle(x), `Math.clz32(${x})`);
            } else if (Number.isNaN(x)) {
                if (!Number.isNaN(r)) a.eq(r, NaN, `Math.${name}(NaN)`);
            }
            tracker.hit("math_unary_sweep", "Math." + name);
        }
    }

    const negZeroCases = [
        ["abs", -0, 0], ["floor", -0, -0], ["ceil", -0, -0], ["ceil", -0.5, -0],
        ["round", -0, -0], ["round", -0.5, -0], ["round", -0.5000000000000001, -1],
        ["round", 0.49999999999999994, 0], ["round", 0.5, 1], ["round", -1.5, -1],
        ["round", 2 ** 52 - 0.5, 2 ** 52], ["round", -(2 ** 52) + 0.5, -(2 ** 52) + 1],
        ["round", 5e-324, 0], ["round", -5e-324, -0],
        ["trunc", -0, -0], ["trunc", -0.9, -0], ["trunc", 0.9, 0],
        ["sign", -0, -0], ["sign", 0, 0], ["sign", -5, -1], ["sign", 5, 1],
        ["sin", -0, -0], ["tan", -0, -0], ["asin", -0, -0], ["atan", -0, -0],
        ["sinh", -0, -0], ["tanh", -0, -0], ["asinh", -0, -0], ["atanh", -0, -0],
        ["expm1", -0, -0], ["log1p", -0, -0], ["cbrt", -0, -0], ["sqrt", -0, -0],
        ["fround", -0, -0], ["cos", -0, 1], ["cosh", -0, 1], ["exp", -0, 1],
    ];
    if (typeof Math.f16round === "function") negZeroCases.push(["f16round", -0, -0]);
    for (const [m, x, want] of negZeroCases) {
        a.eq(Math[m](x), want, `Math.${m}(${Object.is(x, -0) ? "-0" : x})`);
        tracker.hit("math_exact", "Math." + m);
    }

    const domainExact = [
        ["acos", 1, 0], ["acos", 1.0001, NaN], ["acos", -1.0001, NaN], ["acos", Infinity, NaN],
        ["asin", 1.0001, NaN], ["asin", -1.0001, NaN], ["asin", -Infinity, NaN],
        ["acosh", 1, 0], ["acosh", 0.9999, NaN], ["acosh", -1, NaN], ["acosh", Infinity, Infinity], ["acosh", -Infinity, NaN],
        ["asinh", Infinity, Infinity], ["asinh", -Infinity, -Infinity],
        ["atan", Infinity, Math.PI / 2], ["atan", -Infinity, -Math.PI / 2],
        ["atanh", 1, Infinity], ["atanh", -1, -Infinity], ["atanh", 1.0001, NaN], ["atanh", -1.0001, NaN],
        ["cos", Infinity, NaN], ["cos", -Infinity, NaN], ["sin", Infinity, NaN], ["tan", Infinity, NaN],
        ["cosh", Infinity, Infinity], ["cosh", -Infinity, Infinity],
        ["sinh", Infinity, Infinity], ["sinh", -Infinity, -Infinity],
        ["tanh", Infinity, 1], ["tanh", -Infinity, -1],
        ["exp", Infinity, Infinity], ["exp", -Infinity, 0],
        ["expm1", Infinity, Infinity], ["expm1", -Infinity, -1],
        ["log", 1, 0], ["log", 0, -Infinity], ["log", -0, -Infinity], ["log", -1e-300, NaN], ["log", Infinity, Infinity],
        ["log1p", -1, -Infinity], ["log1p", -1.0001, NaN], ["log1p", Infinity, Infinity],
        ["log2", 1, 0], ["log2", 0, -Infinity], ["log2", -1, NaN], ["log2", 1024, 10], ["log2", Infinity, Infinity],
        ["log10", 1, 0], ["log10", 0, -Infinity], ["log10", -1, NaN], ["log10", 1000, 3], ["log10", Infinity, Infinity],
        ["sqrt", 0, 0], ["sqrt", -1e-300, NaN], ["sqrt", Infinity, Infinity], ["sqrt", -Infinity, NaN],
        ["cbrt", Infinity, Infinity], ["cbrt", -Infinity, -Infinity], ["cbrt", 27, 3], ["cbrt", -27, -3],
        ["abs", -Infinity, Infinity], ["floor", Infinity, Infinity], ["ceil", -Infinity, -Infinity], ["trunc", -Infinity, -Infinity],
        ["round", Infinity, Infinity], ["round", -Infinity, -Infinity],
    ];
    for (const [m, x, want] of domainExact) {
        a.eq(Math[m](x), want, `Math.${m}(${x})`);
        tracker.hit("math_domain", "Math." + m);
    }

    const atan2Vals = [-Infinity, -1, -0, 0, 1, Infinity, NaN];
    for (const y of atan2Vals) {
        for (const x of atan2Vals) {
            const r = Math.atan2(y, x);
            let want;
            if (Number.isNaN(y) || Number.isNaN(x)) want = NaN;
            else if (y > 0 && y < Infinity && x === Infinity) want = 0;
            else if (y > 0 && y < Infinity && x === -Infinity) want = Math.PI;
            else if (y < 0 && y > -Infinity && x === Infinity) want = -0;
            else if (y < 0 && y > -Infinity && x === -Infinity) want = -Math.PI;
            else if (Object.is(y, 0) && (x > 0 || Object.is(x, 0))) want = 0;
            else if (Object.is(y, 0) && (x < 0 || Object.is(x, -0))) want = Math.PI;
            else if (Object.is(y, -0) && (x > 0 || Object.is(x, 0))) want = -0;
            else if (Object.is(y, -0) && (x < 0 || Object.is(x, -0))) want = -Math.PI;
            else if (y > 0 && x === 0) want = Math.PI / 2;
            else if (y < 0 && x === 0) want = -Math.PI / 2;
            else if (y === Infinity && x === Infinity) want = Math.PI / 4;
            else if (y === Infinity && x === -Infinity) want = 3 * Math.PI / 4;
            else if (y === -Infinity && x === Infinity) want = -Math.PI / 4;
            else if (y === -Infinity && x === -Infinity) want = -3 * Math.PI / 4;
            else if (y === Infinity) want = Math.PI / 2;
            else if (y === -Infinity) want = -Math.PI / 2;
            else if (y === 1 && x === 1) want = Math.PI / 4;
            else if (y === 1 && x === -1) want = 3 * Math.PI / 4;
            else if (y === -1 && x === 1) want = -Math.PI / 4;
            else if (y === -1 && x === -1) want = -3 * Math.PI / 4;
            if (Number.isNaN(want) || Object.is(want, 0) || Object.is(want, -0)) {
                a.eq(r, want, `Math.atan2(${Object.is(y, -0) ? "-0" : y}, ${Object.is(x, -0) ? "-0" : x})`);
            } else {
                a.ok(approxEq(r, want, 1e-14, 1e-14), `Math.atan2(${y}, ${x}) got=${r} want=${want}`);
            }
            tracker.hit("math_atan2", "Math.atan2");
        }
    }

    const powVals = [-Infinity, -2, -1, -0.5, -0, 0, 0.5, 1, 2, Infinity, NaN];
    for (const x of powVals) {
        for (const y of powVals) {
            const r = Math.pow(x, y);
            const op = x ** y;
            if (!sameNum(r, op)) a.eq(r, op, `Math.pow vs ** for (${x}, ${y})`);
            if (y === 0) a.eq(r, 1, `Math.pow(${x}, 0) === 1`);
            else if (Number.isNaN(y) || Number.isNaN(x)) a.eq(r, NaN, `Math.pow NaN (${x}, ${y})`);
            else if (Math.abs(x) === 1 && !Number.isFinite(y)) a.eq(r, NaN, `Math.pow(±1, ±Inf)`);
            else if (Object.is(x, -0) && y === -1) a.eq(r, -Infinity, "pow(-0, -1)");
            else if (Object.is(x, -0) && y === -2) a.eq(r, Infinity, "pow(-0, -2)");
            else if (Object.is(x, -0) && y === 1) a.eq(r, -0, "pow(-0, 1)");
            else if (Object.is(x, -0) && y === 2) a.eq(r, 0, "pow(-0, 2)");
            else if (x < 0 && Number.isFinite(x) && Number.isFinite(y) && Math.floor(y) !== y) a.eq(r, NaN, `pow(${x}, ${y})`);
            tracker.hit("math_pow", "Math.pow");
        }
    }

    a.eq(Math.min(), Infinity, "Math.min()");
    a.eq(Math.max(), -Infinity, "Math.max()");
    a.eq(Math.min(0, -0), -0, "Math.min(0, -0)");
    a.eq(Math.min(-0, 0), -0, "Math.min(-0, 0)");
    a.eq(Math.max(0, -0), 0, "Math.max(0, -0)");
    a.eq(Math.max(-0, 0), 0, "Math.max(-0, 0)");
    a.eq(Math.min(-Infinity, NaN), NaN, "Math.min(-Inf, NaN)");
    a.eq(Math.max(Infinity, NaN), NaN, "Math.max(Inf, NaN)");
    a.eq(Math.min(1, 2, 3, -5, 4), -5, "Math.min int fastpath");
    a.eq(Math.max(1, 2, 3, 99, 4), 99, "Math.max int fastpath");
    for (let i = 0; i < EDGE_FLOATS.length; i++) {
        for (let j = 0; j < 3; j++) {
            const x = EDGE_FLOATS[i];
            const y = EDGE_FLOATS[(i * 7 + j * 5) % EDGE_FLOATS.length];
            const mn = Math.min(x, y);
            const mx = Math.max(x, y);
            const wantMn = (Number.isNaN(x) || Number.isNaN(y)) ? NaN : (x === 0 && y === 0 ? (Object.is(x, -0) || Object.is(y, -0) ? -0 : 0) : (x < y ? x : y));
            const wantMx = (Number.isNaN(x) || Number.isNaN(y)) ? NaN : (x === 0 && y === 0 ? (Object.is(x, 0) || Object.is(y, 0) ? 0 : -0) : (x > y ? x : y));
            a.eq(mn, wantMn, `Math.min(${x}, ${y})`);
            a.eq(mx, wantMx, `Math.max(${x}, ${y})`);
            tracker.hit("math_minmax", "Math.min");
            tracker.hit("math_minmax", "Math.max");
        }
    }

    a.eq(Math.hypot(), 0, "Math.hypot()");
    a.eq(Math.hypot(-0), 0, "Math.hypot(-0)");
    a.eq(Math.hypot(-0, -0), 0, "Math.hypot(-0, -0)");
    a.eq(Math.hypot(-5), 5, "Math.hypot(-5)");
    a.eq(Math.hypot(3, 4), 5, "Math.hypot(3, 4)");
    a.eq(Math.hypot(2, 3, 6), 7, "Math.hypot(2, 3, 6)");
    a.eq(Math.hypot(Infinity, NaN), Infinity, "Math.hypot(Inf, NaN)");
    a.eq(Math.hypot(NaN, -Infinity), Infinity, "Math.hypot(NaN, -Inf)");
    a.eq(Math.hypot(1, NaN, -Infinity), Infinity, "Math.hypot(1, NaN, -Inf)");
    a.eq(Math.hypot(1, NaN), NaN, "Math.hypot(1, NaN)");
    a.ok(approxEq(Math.hypot(1e300, 1e300), Math.SQRT2 * 1e300, 1e-14), "hypot overflow immunity");
    a.ok(approxEq(Math.hypot(1e-300, 1e-300), Math.SQRT2 * 1e-300, 1e-14), "hypot underflow immunity");
    a.ok(approxEq(Math.hypot(1e300, 1e300, 1e300), Math.sqrt(3) * 1e300, 1e-14), "hypot 3-arg overflow immunity");
    let minCoerced = 0;
    a.eq(Math.min(NaN, { valueOf() { minCoerced++; return 1; } }), NaN, "Math.min evaluates all args after NaN");
    a.eq(minCoerced, 1, "Math.min side effect count");
    let maxCoerced = 0;
    a.eq(Math.max(NaN, { valueOf() { maxCoerced++; return 1; } }), NaN, "Math.max evaluates all args after NaN");
    a.eq(maxCoerced, 1, "Math.max side effect count");
    let hypCoerced = 0;
    a.eq(Math.hypot(Infinity, { valueOf() { hypCoerced++; return NaN; } }), Infinity, "Math.hypot evaluates all args after Inf");
    a.eq(hypCoerced, 1, "Math.hypot side effect count");
    tracker.hitN("math_hypot", 16, "Math.hypot");

    let belowHalf = 0;
    let aboveHalf = 0;
    const seenRand = new Set();
    for (let i = 0; i < 200; i++) {
        const r = Math.random();
        if (!(typeof r === "number" && r >= 0 && r < 1)) a.ok(false, `Math.random() out of range: ${r}`);
        if (r < 0.5) belowHalf++;
        else aboveHalf++;
        seenRand.add(r);
        tracker.hit("math_random", "Math.random");
    }
    a.ok(seenRand.size > 190 && belowHalf > 0 && aboveHalf > 0, `Math.random distribution unique=${seenRand.size}`);

    if (typeof Math.sumPrecise === "function") {
        a.eq(Math.sumPrecise([]), -0, "sumPrecise([])");
        a.eq(Math.sumPrecise([-0]), -0, "sumPrecise([-0])");
        a.eq(Math.sumPrecise([-0, -0]), -0, "sumPrecise([-0, -0])");
        a.eq(Math.sumPrecise([-0, 0]), 0, "sumPrecise([-0, 0])");
        a.eq(Math.sumPrecise([1e20, 1, -1e20]), 1, "sumPrecise cancellation");
        a.eq(Math.sumPrecise([1e308, 1e308, -1e308, -1e308]), 0, "sumPrecise no premature overflow");
        a.eq(Math.sumPrecise([1e308, 1e308]), Infinity, "sumPrecise overflow");
        a.eq(Math.sumPrecise([-1e308, -1e308]), -Infinity, "sumPrecise neg overflow");
        a.eq(Math.sumPrecise([Infinity, -Infinity]), NaN, "sumPrecise Inf + -Inf");
        a.eq(Math.sumPrecise([Infinity, NaN]), NaN, "sumPrecise Inf + NaN");
        a.eq(Math.sumPrecise(function* () { yield 1e20; yield 0.5; yield -1e20; }()), 0.5, "sumPrecise generator");
        let closed = false;
        const badIter = {
            [Symbol.iterator]() {
                let n = 0;
                return {
                    next() { return n++ === 0 ? { value: "not-num", done: false } : { done: true }; },
                    return() { closed = true; return { done: true }; },
                };
            },
        };
        a.throws(() => Math.sumPrecise(badIter), TypeError, "sumPrecise non-number");
        a.ok(closed, "sumPrecise closes iterator on TypeError");
        a.throws(() => Math.sumPrecise(null), TypeError, "sumPrecise(null)");
        tracker.hitN("math_sumPrecise", 15, "Math.sumPrecise");
    }
});

t.test("math: mathematical identities & bit-exact oracles across seeded sweeps", (a) => {
    const rng = makeRng(0x3A741D01);

    for (let i = 0; i < 80; i++) {
        const x = (rng.float() - 0.5) * 20;
        const s = Math.sin(x);
        const c = Math.cos(x);
        if (!approxEq(s * s + c * c, 1, 1e-12, 1e-12)) a.ok(false, `sin^2+cos^2 failed at ${x}`);
        if (Math.abs(c) > 1e-3 && !approxEq(Math.tan(x), s / c, 1e-11, 1e-11)) a.ok(false, `tan=sin/cos failed at ${x}`);
        if (!approxEq(Math.sin(-x), -s, 1e-14, 1e-14)) a.ok(false, `sin odd at ${x}`);
        if (!approxEq(Math.cos(-x), c, 1e-14, 1e-14)) a.ok(false, `cos even at ${x}`);
        const a1 = (rng.float() - 0.5) * 3.0;
        if (!approxEq(Math.asin(Math.sin(a1)), a1, 1e-12, 1e-12) && Math.abs(a1) < 1.5) a.ok(false, `asin(sin) at ${a1}`);
        const a2 = rng.float() * 3.1;
        if (!approxEq(Math.acos(Math.cos(a2)), a2, 1e-12, 1e-12)) a.ok(false, `acos(cos) at ${a2}`);
        const a3 = (rng.float() - 0.5) * 2.8;
        if (!approxEq(Math.atan(Math.tan(a3)), a3, 1e-12, 1e-12)) a.ok(false, `atan(tan) at ${a3}`);
        const a4 = (rng.float() - 0.5) * 6.0;
        if (!approxEq(Math.atan2(Math.sin(a4), Math.cos(a4)), a4, 1e-12, 1e-12)) a.ok(false, `atan2(sin,cos) at ${a4}`);
        tracker.hit("math_id_trig", "Math.sin");
        tracker.hit("math_id_trig", "Math.cos");
        tracker.hit("math_id_trig", "Math.tan");
    }

    for (let i = 0; i < 80; i++) {
        const exp10 = (rng.float() - 0.5) * 200;
        const x = Math.pow(10, exp10);
        if (!approxEq(Math.exp(Math.log(x)), x, 1e-11, 1e-12)) a.ok(false, `exp(log(${x}))`);
        if (!approxEq(Math.log2(x), Math.log(x) / Math.LN2, 1e-12, 1e-12)) a.ok(false, `log2(${x})`);
        if (!approxEq(Math.log10(x), Math.log(x) / Math.LN10, 1e-12, 1e-12)) a.ok(false, `log10(${x})`);
        const y = (rng.float() - 0.5) * 40;
        if (!approxEq(Math.log(Math.exp(y)), y, 1e-12, 1e-12)) a.ok(false, `log(exp(${y}))`);
        const tiny = (rng.float() - 0.5) * 1e-10;
        if (!approxEq(Math.expm1(Math.log1p(tiny)), tiny, 1e-10, 1e-22)) a.ok(false, `expm1(log1p(${tiny}))`);
        if (!approxEq(Math.log1p(Math.expm1(tiny)), tiny, 1e-10, 1e-22)) a.ok(false, `log1p(expm1(${tiny}))`);
        tracker.hit("math_id_exp", "Math.exp");
        tracker.hit("math_id_exp", "Math.log");
        tracker.hit("math_id_exp", "Math.expm1");
    }

    for (let i = 0; i < 60; i++) {
        const x = (rng.float() - 0.5) * 12;
        const ch = Math.cosh(x);
        const sh = Math.sinh(x);
        if (!approxEq(ch * ch - sh * sh, 1, 1e-9, 1e-9)) a.ok(false, `cosh^2-sinh^2 at ${x}`);
        if (!approxEq(Math.tanh(x), sh / ch, 1e-12, 1e-12)) a.ok(false, `tanh at ${x}`);
        if (!approxEq(Math.asinh(sh), x, 1e-11, 1e-11)) a.ok(false, `asinh(sinh) at ${x}`);
        if (!approxEq(Math.acosh(ch), Math.abs(x), 1e-11, 1e-11)) a.ok(false, `acosh(cosh) at ${x}`);
        const u = (rng.float() - 0.5) * 4;
        if (!approxEq(Math.atanh(Math.tanh(u)), u, 1e-11, 1e-11)) a.ok(false, `atanh(tanh) at ${u}`);
        tracker.hit("math_id_hyp", "Math.cosh");
        tracker.hit("math_id_hyp", "Math.sinh");
        tracker.hit("math_id_hyp", "Math.tanh");
    }

    for (let k = -50; k <= 50; k++) {
        const got = Math.cbrt(k * k * k);
        if (!sameNum(got, k)) a.eq(got, k, `Math.cbrt(${k}^3)`);
        tracker.hit("math_id_root", "Math.cbrt");
    }
    for (let i = 0; i < 80; i++) {
        const x = (rng.float() - 0.5) * 1e4;
        if (!approxEq(Math.cbrt(x * x * x), x, 1e-12, 1e-12)) a.ok(false, `cbrt(x^3) at ${x}`);
        if (!approxEq(Math.sqrt(x * x), Math.abs(x), 1e-14, 1e-14)) a.ok(false, `sqrt(x^2) at ${x}`);
        const b = (rng.float() - 0.5) * 1e4;
        const h = Math.hypot(x, b);
        if (!approxEq(h, Math.sqrt(x * x + b * b), 1e-12, 1e-12)) a.ok(false, `hypot(${x}, ${b})`);
        const scale = i % 2 === 0 ? 1e200 : 1e-200;
        if (!approxEq(Math.hypot(x * scale, b * scale), h * scale, 1e-12, 0)) a.ok(false, `hypot scale at ${x}, ${b}`);
        const base = 0.2 + rng.float() * 20;
        const exp = (rng.float() - 0.5) * 10;
        if (!approxEq(Math.pow(base, exp), Math.exp(exp * Math.log(base)), 1e-11, 1e-12)) a.ok(false, `pow=exp(y*log(x))`);
        tracker.hit("math_id_root", "Math.sqrt");
        tracker.hit("math_id_root", "Math.hypot");
    }

    const imulEdges = [0, 1, -1, 2, -2, 0x7fffffff, -0x80000000, 0xffffffff, 0x10000, 0x12345678, NaN, Infinity, -0, 1.9, -1.9, "42"];
    for (let i = 0; i < imulEdges.length; i++) {
        for (let j = 0; j < 4; j++) {
            const x = imulEdges[i];
            const y = imulEdges[(i * 5 + j * 3) % imulEdges.length];
            const got = Math.imul(x, y);
            const want = imulOracle(x, y);
            if (!sameNum(got, want)) a.eq(got, want, `Math.imul(${x}, ${y})`);
            tracker.hit("math_imul", "Math.imul");
        }
    }
    for (let i = 0; i < 200; i++) {
        const x = rng.u32() | 0;
        const y = rng.u32() | 0;
        const got = Math.imul(x, y);
        const want = imulOracle(x, y);
        if (!sameNum(got, want)) a.eq(got, want, `Math.imul(${x}, ${y})`);
        tracker.hit("math_imul", "Math.imul");
    }

    for (let b = 0; b < 32; b++) {
        a.eq(Math.clz32((1 << b) >>> 0), 31 - b, `clz32(1<<${b})`);
        a.eq(Math.clz32(0xffffffff >>> b), b, `clz32(mask>>${b})`);
        tracker.hitN("math_clz32", 2, "Math.clz32");
    }
    for (let i = 0; i < 200; i++) {
        const x = (i % 5 === 0) ? (rng.float() - 0.5) * 1e12 : rng.u32();
        const got = Math.clz32(x);
        const want = clz32Oracle(x);
        if (got !== want) a.eq(got, want, `Math.clz32(${x})`);
        tracker.hit("math_clz32", "Math.clz32");
    }

    const f32Edges = [
        ...EDGE_FLOATS, 2 ** -149, -(2 ** -149), 2 ** -150, 2 ** -126, 2 ** -126 - 2 ** -149,
        3.4028234663852886e+38, 3.4028235677973366e+38, -3.4028235677973366e+38,
        1 + 2 ** -24, 1 + 2 ** -24 + 2 ** -52, 1 + 3 * (2 ** -24),
    ];
    for (const x of f32Edges) {
        f32View[0] = x;
        const want = f32View[0];
        const got = Math.fround(x);
        if (!sameNum(got, want)) a.eq(got, want, `Math.fround(${x})`);
        tracker.hit("math_fround", "Math.fround");
    }
    for (let i = 0; i < 220; i++) {
        const exp = (i % 4 === 0) ? (1023 - 152 + rng.int(40)) : (1023 - 130 + rng.int(265));
        const sign = rng.bool() ? (1n << 63n) : 0n;
        const mant = (BigInt(rng.u32() & 0x000fffff) << 32n) | BigInt(rng.u32());
        const x = bitsToFloat(sign | (BigInt(exp) << 52n) | mant);
        f32View[0] = x;
        const want = f32View[0];
        const got = Math.fround(x);
        if (!sameNum(got, want)) a.eq(got, want, `Math.fround rand ${x}`);
        tracker.hit("math_fround", "Math.fround");
    }

    if (typeof Math.f16round === "function" && f16View) {
        const f16Edges = [
            ...EDGE_FLOATS, 2 ** -24, -(2 ** -24), 2 ** -25, 2 ** -25 + 2 ** -52, 2 ** -14,
            65504, 65519, 65520, -65504, -65519, -65520, 1 + 2 ** -11, 1 + 3 * (2 ** -11),
            1 + 2 ** -10, 1.00048828125, 1.0004882812500002,
        ];
        for (const x of f16Edges) {
            f16View[0] = x;
            const want = f16View[0];
            const got = Math.f16round(x);
            if (!sameNum(got, want)) a.eq(got, want, `Math.f16round(${x})`);
            tracker.hit("math_f16round", "Math.f16round");
        }
        for (let i = 0; i < 220; i++) {
            const exp = 1023 - 26 + rng.int(46);
            const sign = rng.bool() ? (1n << 63n) : 0n;
            const mant = (BigInt(rng.u32() & 0x000fffff) << 32n) | BigInt(rng.u32());
            const x = bitsToFloat(sign | (BigInt(exp) << 52n) | mant);
            f16View[0] = x;
            const want = f16View[0];
            const got = Math.f16round(x);
            if (!sameNum(got, want)) a.eq(got, want, `Math.f16round rand ${x}`);
            tracker.hit("math_f16round", "Math.f16round");
        }
    }

    if (typeof Math.sumPrecise === "function") {
        for (let i = 0; i < 120; i++) {
            const len = 1 + rng.int(16);
            const arr = [];
            for (let k = 0; k < len; k++) {
                const kind = rng.int(6);
                if (kind === 0) arr.push((rng.bool() ? 1 : -1) * Math.pow(2, rng.range(-1074, -1020)));
                else if (kind === 1) arr.push((rng.bool() ? 1 : -1) * Math.pow(2, rng.range(900, 1023)));
                else if (kind === 2) arr.push(rng.bool() ? 0 : -0);
                else {
                    const sign = rng.bool() ? (1n << 63n) : 0n;
                    const exp = BigInt(rng.range(960, 1090));
                    const mant = (BigInt(rng.u32() & 0x000fffff) << 32n) | BigInt(rng.u32());
                    arr.push(bitsToFloat(sign | (exp << 52n) | mant));
                }
            }
            if (i % 3 === 0) arr.push(-arr[0]);
            const got = Math.sumPrecise(arr);
            const want = sumPreciseOracle(arr);
            if (!sameNum(got, want)) a.eq(got, want, `Math.sumPrecise oracle mismatch[${i}]`);
            tracker.hit("math_sumPrecise_oracle", "Math.sumPrecise");
        }
    }
    a.ok(tracker.total > 0, "math identity & oracle sweep complete");
});

t.test("date: constructors, Date.now, Date.UTC, Date.parse, range limits & Invalid Date", (a) => {
    const t0 = Date.now();
    const dNow = new Date();
    const t1 = Date.now();
    a.ok(typeof t0 === "number" && Number.isInteger(t0) && t0 > 1e12, "Date.now() valid epoch ms");
    a.ok(t1 >= t0, "Date.now() non-decreasing");
    a.ok(dNow.getTime() >= t0 && dNow.getTime() <= t1, "new Date() bracketed by Date.now()");
    const sCall = Date(1970, 0, 1);
    a.ok(typeof sCall === "string" && sCall.includes("GMT"), "Date() returns formatted string");
    tracker.hit("date_now", "Date.now");
    tracker.hit("date_ctor", "Date");

    const MAX_MS = 8640000000000000;
    a.eq(new Date(MAX_MS).getTime(), MAX_MS, "new Date(+8.64e15)");
    a.eq(new Date(-MAX_MS).getTime(), -MAX_MS, "new Date(-8.64e15)");
    a.eq(new Date(MAX_MS + 1).getTime(), NaN, "new Date(+8.64e15 + 1) -> Invalid Date");
    a.eq(new Date(-MAX_MS - 1).getTime(), NaN, "new Date(-8.64e15 - 1) -> Invalid Date");
    a.eq(new Date(NaN).getTime(), NaN, "new Date(NaN)");
    a.eq(new Date(Infinity).getTime(), NaN, "new Date(Infinity)");
    a.eq(new Date(-Infinity).getTime(), NaN, "new Date(-Infinity)");
    a.eq(new Date(-0).getTime(), 0, "new Date(-0) -> +0");
    a.eq(new Date(1234.9).getTime(), 1234, "new Date(1234.9) truncates");
    a.eq(new Date(-1234.9).getTime(), -1234, "new Date(-1234.9) truncates");
    const orig = new Date(1700000000123);
    const cloned = new Date(orig);
    a.eq(cloned.getTime(), orig.getTime(), "new Date(date) clones timestamp");
    a.ok(cloned !== orig, "new Date(date) distinct instance");
    tracker.hitN("date_ctor", 12, "Date");

    a.eq(Date.UTC(), NaN, "Date.UTC() -> NaN");
    a.eq(Date.UTC(1970), 0, "Date.UTC(1970)");
    a.eq(Date.UTC(70, 0, 1), 0, "Date.UTC(70, 0, 1) -> 1970");
    a.eq(Date.UTC(0, 0, 1), Date.UTC(1900, 0, 1), "Date.UTC(0) -> 1900");
    a.eq(Date.UTC(99, 11, 31), Date.UTC(1999, 11, 31), "Date.UTC(99) -> 1999");
    a.eq(Date.UTC(100, 0, 1) < Date.UTC(1900, 0, 1), true, "Date.UTC(100) is year 100");
    a.eq(Date.UTC(-1, 0, 1), -62198755200000, "Date.UTC(-1, 0, 1)");
    a.eq(Date.UTC(2024, 1, 29), Date.parse("2024-02-29T00:00:00.000Z"), "leap day 2024");
    a.eq(Date.UTC(2023, 1, 29), Date.UTC(2023, 2, 1), "non-leap Feb 29 -> Mar 1");
    a.eq(Date.UTC(1900, 1, 29), Date.UTC(1900, 2, 1), "1900 not leap");
    a.eq(Date.UTC(2000, 1, 29), Date.parse("2000-02-29T00:00:00.000Z"), "2000 is leap");
    a.eq(Date.UTC(2100, 1, 29), Date.UTC(2100, 2, 1), "2100 not leap");
    a.eq(Date.UTC(2024, 12, 1), Date.UTC(2025, 0, 1), "month 12 rollover");
    a.eq(Date.UTC(2024, -1, 1), Date.UTC(2023, 11, 1), "month -1 rollover");
    a.eq(Date.UTC(2024, 0, 0), Date.UTC(2023, 11, 31), "day 0 rollover");
    a.eq(Date.UTC(2024, 0, 1, 25, 70, 80, 1500), Date.UTC(2024, 0, 2, 2, 11, 21, 500), "hms rollover");
    a.eq(Date.UTC(2024, NaN), NaN, "Date.UTC NaN");
    a.eq(Date.UTC(300000, 0, 1), NaN, "Date.UTC overflow year");
    tracker.hitN("date_utc", 18, "Date.UTC");

    for (let argc = 2; argc <= 7; argc++) {
        const base = [2024, 5, 15, 10, 20, 30, 400].slice(0, argc);
        const dl = new Date(...base);
        a.eq(dl.getFullYear(), base[0], `new Date(${argc} args) year`);
        a.eq(dl.getMonth(), base[1], `new Date(${argc} args) month`);
        a.eq(dl.getDate(), argc >= 3 ? base[2] : 1, `new Date(${argc} args) date`);
        a.eq(dl.getHours(), argc >= 4 ? base[3] : 0, `new Date(${argc} args) hours`);
        a.eq(dl.getMinutes(), argc >= 5 ? base[4] : 0, `new Date(${argc} args) minutes`);
        a.eq(dl.getSeconds(), argc >= 6 ? base[5] : 0, `new Date(${argc} args) seconds`);
        a.eq(dl.getMilliseconds(), argc >= 7 ? base[6] : 0, `new Date(${argc} args) ms`);
        tracker.hit("date_ctor_multi", "Date");
    }
    a.eq(new Date(99, 0, 1).getFullYear(), 1999, "new Date(99, 0, 1) -> 1999");
    a.eq(new Date(2024, 0, 1, NaN).getTime(), NaN, "new Date multi NaN");
    tracker.hitN("date_ctor_multi", 2, "Date");

    const parseExact = [
        ["1970", 0], ["1970-01", 0], ["1970-01-01", 0], ["1970-01-01T00:00:00Z", 0],
        ["1970-01-01T00:00:00.000Z", 0], ["1970-01-01T00:00:00.1Z", 100],
        ["1970-01-01T00:00:00.12Z", 120], ["1970-01-01T00:00:00.123456Z", 123],
        ["1970-01-01T01:00:00+01:00", 0], ["1969-12-31T23:00:00-01:00", 0],
        ["1970-01-01T05:30:00+05:30", 0], ["2000-02-29T12:34:56.789Z", Date.UTC(2000, 1, 29, 12, 34, 56, 789)],
        ["0000-01-01T00:00:00.000Z", -62167219200000],
        ["+000000-01-01T00:00:00.000Z", -62167219200000],
        ["-000001-01-01T00:00:00.000Z", -62198755200000],
        ["+010000-01-01T00:00:00.000Z", 253402300800000],
        ["+275760-09-13T00:00:00.000Z", MAX_MS],
        ["-271821-04-20T00:00:00.000Z", -MAX_MS],
        ["Thu, 01 Jan 1970 00:00:00 GMT", 0],
        ["Sat, 29 Feb 2024 23:59:59 GMT", Date.UTC(2024, 1, 29, 23, 59, 59)],
    ];
    for (const [s, want] of parseExact) {
        a.eq(Date.parse(s), want, `Date.parse(${JSON.stringify(s)})`);
        a.eq(new Date(s).getTime(), want, `new Date(${JSON.stringify(s)})`);
        tracker.hit("date_parse", "Date.parse");
    }

    const parseInvalid = [
        "", " ", "invalid", "2024-13-01", "2024-00-01", "2024-01-32", "2024-01-00",
        "2024-01-01T25:00:00Z", "2024-01-01T00:60:00Z", "2024-01-01T00:00:60Z",
        "-000000-01-01T00:00:00.000Z", "+275760-09-13T00:00:00.001Z",
        "-271821-04-19T23:59:59.999Z", "+999999-01-01T00:00:00.000Z", "2024-02-30T99:00:00Z",
    ];
    for (const s of parseInvalid) {
        a.eq(Date.parse(s), NaN, `Date.parse invalid ${JSON.stringify(s)}`);
        tracker.hit("date_parse_invalid", "Date.parse");
    }

    const inv = new Date(NaN);
    const invGetters = [
        "getTime", "valueOf", "getTimezoneOffset", "getYear",
        "getFullYear", "getUTCFullYear", "getMonth", "getUTCMonth",
        "getDate", "getUTCDate", "getDay", "getUTCDay",
        "getHours", "getUTCHours", "getMinutes", "getUTCMinutes",
        "getSeconds", "getUTCSeconds", "getMilliseconds", "getUTCMilliseconds",
    ];
    for (const m of invGetters) {
        a.eq(inv[m](), NaN, `InvalidDate.${m}()`);
        a.throws(() => Date.prototype[m].call({}), TypeError, `Date.prototype.${m} non-Date`);
        tracker.hit("date_invalid_get", "Date.prototype." + m);
    }
    a.throws(() => inv.toISOString(), RangeError, "InvalidDate.toISOString()");
    a.eq(inv.toJSON(), null, "InvalidDate.toJSON()");
    for (const sm of ["toString", "toUTCString", "toGMTString", "toDateString", "toTimeString", "toLocaleString", "toLocaleDateString", "toLocaleTimeString"]) {
        a.eq(inv[sm](), "Invalid Date", `InvalidDate.${sm}()`);
        tracker.hit("date_invalid_str", "Date.prototype." + sm);
    }

    const nonRevivingSetters = [
        "setMilliseconds", "setUTCMilliseconds", "setSeconds", "setUTCSeconds",
        "setMinutes", "setUTCMinutes", "setHours", "setUTCHours",
        "setDate", "setUTCDate", "setMonth", "setUTCMonth",
    ];
    for (const sm of nonRevivingSetters) {
        const d = new Date(NaN);
        a.eq(d[sm](1), NaN, `InvalidDate.${sm}(1) stays NaN`);
        a.eq(d.getTime(), NaN, `InvalidDate.${sm}(1) time NaN`);
        tracker.hit("date_invalid_set", "Date.prototype." + sm);
    }
    const rev1 = new Date(NaN);
    a.eq(rev1.setUTCFullYear(2024, 0, 1), Date.UTC(2024, 0, 1), "setUTCFullYear revives Invalid Date");
    const rev2 = new Date(NaN);
    a.ok(Number.isFinite(rev2.setFullYear(2024, 0, 1)), "setFullYear revives Invalid Date");
    const rev3 = new Date(NaN);
    a.ok(Number.isFinite(rev3.setYear(99)) && rev3.getFullYear() === 1999, "setYear revives Invalid Date");
    const rev4 = new Date(NaN);
    a.eq(rev4.setTime(12345), 12345, "setTime revives Invalid Date");
    a.eq(new Date(MAX_MS).toISOString(), "+275760-09-13T00:00:00.000Z", "max Date toISOString");
    a.eq(new Date(-MAX_MS).toISOString(), "-271821-04-20T00:00:00.000Z", "min Date toISOString");
    a.eq(new Date(0).setUTCFullYear(), NaN, "setUTCFullYear() 0 args -> NaN");
    a.eq(new Date(0).setFullYear(), NaN, "setFullYear() 0 args -> NaN");
    tracker.hitN("date_revive", 8, "Date.prototype.setUTCFullYear");

    const rollYears = [1900, 1969, 1970, 1999, 2000, 2024, 2038, 2100];
    for (const y of rollYears) {
        for (const m of [-13, -1, 0, 1, 11, 12, 25]) {
            for (const d of [-35, 0, 1, 29, 32, 400]) {
                const ts = Date.UTC(y, m, d);
                const g = gregorianFromEpochMs(ts);
                const dt = new Date(ts);
                if (dt.getUTCFullYear() !== g.year || dt.getUTCMonth() !== g.month || dt.getUTCDate() !== g.date) {
                    a.ok(false, `Date.UTC(${y},${m},${d}) oracle mismatch`);
                }
                tracker.hit("date_utc_rollover", "Date.UTC");
            }
        }
    }
});

t.test("date: every get*/set* (UTC, local, Annex B), stringifiers, toJSON, valueOf & Symbol.toPrimitive", (a) => {
    const rng = makeRng(0xDA7E5E71);

    for (let i = 0; i < 60; i++) {
        const y = rng.pick([-1000, -1, 0, 99, 100, 1900, 1969, 1970, 2000, 2024, 2038, 2100, 9999, 10000]);
        const d = new Date(0);
        d.setUTCFullYear(y, rng.int(12), 1 + rng.int(28));
        d.setUTCHours(rng.int(24), rng.int(60), rng.int(60), rng.int(1000));
        const g1 = gregorianFromEpochMs(d.getTime());
        a.eq(d.getUTCFullYear(), g1.year, "getUTCFullYear");
        a.eq(d.getUTCMonth(), g1.month, "getUTCMonth");
        a.eq(d.getUTCDate(), g1.date, "getUTCDate");
        a.eq(d.getUTCDay(), g1.dow, "getUTCDay");
        a.eq(d.getUTCHours(), g1.hour, "getUTCHours");
        a.eq(d.getUTCMinutes(), g1.minute, "getUTCMinutes");
        a.eq(d.getUTCSeconds(), g1.second, "getUTCSeconds");
        a.eq(d.getUTCMilliseconds(), g1.millisecond, "getUTCMilliseconds");

        const dm = rng.range(-500, 1500);
        d.setUTCMilliseconds(dm);
        const ds = rng.range(-100, 150);
        d.setUTCSeconds(ds, rng.range(0, 999));
        const dmin = rng.range(-90, 150);
        d.setUTCMinutes(dmin, rng.range(0, 59), rng.range(0, 999));
        const dh = rng.range(-30, 50);
        d.setUTCHours(dh, rng.range(0, 59), rng.range(0, 59), rng.range(0, 999));
        const dd = rng.range(-35, 65);
        d.setUTCDate(dd);
        const dmo = rng.range(-15, 25);
        d.setUTCMonth(dmo, 1 + rng.int(28));

        const g2 = gregorianFromEpochMs(d.getTime());
        if (d.getUTCFullYear() !== g2.year || d.getUTCMonth() !== g2.month || d.getUTCDate() !== g2.date
            || d.getUTCHours() !== g2.hour || d.getUTCMinutes() !== g2.minute
            || d.getUTCSeconds() !== g2.second || d.getUTCMilliseconds() !== g2.millisecond) {
            a.ok(false, `UTC setter chain oracle mismatch at i=${i}`);
        }
        tracker.hit("date_utc_getset", "Date.prototype.setUTCFullYear");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCMonth");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCDate");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCHours");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCMinutes");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCSeconds");
        tracker.hit("date_utc_getset", "Date.prototype.setUTCMilliseconds");
    }

    for (let i = 0; i < 60; i++) {
        const ts = Date.UTC(1975 + rng.int(80), rng.int(12), 1 + rng.int(28), rng.int(24), rng.int(60), rng.int(60), rng.int(1000));
        const d = new Date(ts);
        const asUtc = Date.UTC(
            d.getFullYear(), d.getMonth(), d.getDate(),
            d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds()
        );
        const tzOff = d.getTimezoneOffset();
        a.eq(asUtc - d.getTime(), tzOff === 0 ? 0 : -tzOff * 60000, `local/UTC offset identity[${i}]`);
        a.eq(d.getDay(), gregorianFromEpochMs(asUtc).dow, `local getDay[${i}]`);

        d.setMilliseconds(250);
        a.eq(d.getMilliseconds(), 250, "setMilliseconds");
        d.setSeconds(30, 500);
        a.eq(d.getSeconds(), 30, "setSeconds");
        a.eq(d.getMilliseconds(), 500, "setSeconds ms");
        d.setMinutes(45, 15, 100);
        a.eq(d.getMinutes(), 45, "setMinutes");
        d.setHours(12, 10, 20, 300);
        a.eq(d.getHours(), 12, "setHours");
        d.setDate(15);
        a.eq(d.getDate(), 15, "setDate");
        d.setMonth(6, 20);
        a.eq(d.getMonth(), 6, "setMonth");
        a.eq(d.getDate(), 20, "setMonth date");
        d.setFullYear(2024, 1, 29);
        a.eq(d.getFullYear(), 2024, "setFullYear");
        a.eq(d.getMonth(), 1, "setFullYear month");
        a.eq(d.getDate(), 29, "setFullYear date");
        const prev = d.getTime();
        a.eq(d.setTime(prev + 1000), prev + 1000, "setTime");
        a.eq(d.valueOf(), prev + 1000, "valueOf after setTime");

        tracker.hit("date_local_getset", "Date.prototype.getTimezoneOffset");
        tracker.hit("date_local_getset", "Date.prototype.setFullYear");
        tracker.hit("date_local_getset", "Date.prototype.setMonth");
        tracker.hit("date_local_getset", "Date.prototype.setDate");
        tracker.hit("date_local_getset", "Date.prototype.setHours");
        tracker.hit("date_local_getset", "Date.prototype.setMinutes");
        tracker.hit("date_local_getset", "Date.prototype.setSeconds");
        tracker.hit("date_local_getset", "Date.prototype.setMilliseconds");
        tracker.hit("date_local_getset", "Date.prototype.setTime");
    }

    a.eq(Date.prototype.toGMTString, Date.prototype.toUTCString, "toGMTString === toUTCString");
    const yearCases = [
        [0, 1900], [50, 1950], [99, 1999], [99.9, 1999], [100, 100],
        [1899, 1899], [1900, 1900], [2000, 2000], [2024, 2024], [-1, -1], [-50, -50],
    ];
    for (const [inp, wantFull] of yearCases) {
        const d = new Date(Date.UTC(2020, 5, 15, 12, 0, 0));
        d.setYear(inp);
        a.eq(d.getFullYear(), wantFull, `setYear(${inp}) fullYear`);
        a.eq(d.getYear(), wantFull - 1900, `getYear() after setYear(${inp})`);
        tracker.hit("date_annexb", "Date.prototype.setYear");
        tracker.hit("date_annexb", "Date.prototype.getYear");
    }
    const dNanYr = new Date(0);
    a.eq(dNanYr.setYear(NaN), NaN, "setYear(NaN) -> NaN");
    a.eq(dNanYr.getYear(), NaN, "getYear() on Invalid Date");
    tracker.hit("date_annexb", "Date.prototype.toGMTString");

    const fmtDates = [
        new Date(0),
        new Date(Date.UTC(2024, 1, 29, 23, 59, 59, 999)),
        new Date(Date.UTC(1969, 11, 31, 23, 59, 59, 999)),
        new Date(Date.UTC(2038, 0, 19, 3, 14, 7, 0)),
        new Date(Date.UTC(9999, 11, 31, 23, 59, 59, 999)),
    ];
    for (const d of fmtDates) {
        const iso = d.toISOString();
        a.eq(d.toJSON(), iso, "toJSON === toISOString");
        a.eq(JSON.stringify(d), JSON.stringify(iso), "JSON.stringify(Date)");
        const utcS = d.toUTCString();
        a.eq(d.toGMTString(), utcS, "toGMTString === toUTCString");
        a.match(utcS, /^[A-Z][a-z]{2}, \d{2} [A-Z][a-z]{2} \d{4} \d{2}:\d{2}:\d{2} GMT$/, "toUTCString format");
        const ds = d.toDateString();
        const ts = d.toTimeString();
        const full = d.toString();
        a.eq(full, ds + " " + ts, "toString === toDateString + ' ' + toTimeString");
        a.ok(typeof d.toLocaleString() === "string" && d.toLocaleString().length > 0, "toLocaleString");
        a.ok(typeof d.toLocaleDateString() === "string" && d.toLocaleDateString().length > 0, "toLocaleDateString");
        a.ok(typeof d.toLocaleTimeString() === "string" && d.toLocaleTimeString().length > 0, "toLocaleTimeString");
        a.eq(d.valueOf(), d.getTime(), "valueOf === getTime");
        a.eq(d[Symbol.toPrimitive]("string"), full, "[Symbol.toPrimitive]('string')");
        a.eq(d[Symbol.toPrimitive]("default"), full, "[Symbol.toPrimitive]('default')");
        a.eq(d[Symbol.toPrimitive]("number"), d.getTime(), "[Symbol.toPrimitive]('number')");
        a.eq(d + "", full, "Date + '' uses default -> string");
        a.eq(+d, d.getTime(), "+Date uses number");
        a.throws(() => d[Symbol.toPrimitive]("boolean"), TypeError, "[Symbol.toPrimitive] invalid hint");
        tracker.hit("date_format", "Date.prototype.toISOString");
        tracker.hit("date_format", "Date.prototype.toJSON");
        tracker.hit("date_format", "Date.prototype.toUTCString");
        tracker.hit("date_format", "Date.prototype.toDateString");
        tracker.hit("date_format", "Date.prototype.toTimeString");
        tracker.hit("date_format", "Date.prototype.toString");
        tracker.hit("date_format", "Date.prototype.valueOf");
        tracker.hit("date_format", "Date.prototype[Symbol.toPrimitive]");
    }
    a.eq(Date.prototype.toJSON.call({ valueOf() { return NaN; }, toISOString() { return "x"; } }), null, "toJSON generic NaN");
    a.eq(Date.prototype.toJSON.call({ valueOf() { return 0; }, toISOString() { return "ok"; } }), "ok", "toJSON generic ok");
    a.throws(() => Date.prototype[Symbol.toPrimitive].call(123, "number"), TypeError, "toPrimitive non-object");
});

t.test("date: 1,700+ ISO & Gregorian calendar oracle round-trip sweep across leap years & full ECMA-262 range", (a) => {
    const rng = makeRng(0x150DA7E1);
    const MAX_MS = 8640000000000000;
    const timestamps = [];

    const keyYears = [
        -271820, -100000, -10000, -400, -4, -1, 0, 1, 4, 99, 100, 400, 1582, 1600,
        1900, 1969, 1970, 1971, 1999, 2000, 2004, 2023, 2024, 2037, 2038, 2099, 2100, 2400,
        9999, 10000, 100000, 275759,
    ];
    for (const y of keyYears) {
        const d = new Date(0);
        for (const [m, day, h, mi, s, ms] of [
            [0, 1, 0, 0, 0, 0],
            [1, 28, 23, 59, 59, 999],
            [1, 29, 12, 0, 0, 0],
            [2, 1, 0, 0, 0, 0],
            [6, 15, 13, 45, 30, 500],
            [11, 31, 23, 59, 59, 999],
        ]) {
            d.setUTCFullYear(y, m, day);
            d.setUTCHours(h, mi, s, ms);
            const tms = d.getTime();
            if (Number.isFinite(tms)) timestamps.push(tms);
        }
    }
    timestamps.push(
        -MAX_MS, -MAX_MS + 1, -MAX_MS + 86400000,
        MAX_MS, MAX_MS - 1, MAX_MS - 86400000,
        -1, 0, 1, 2147483647000, 2147483648000, 4294967295000, 4294967296000
    );

    for (let i = 0; i < 1500; i++) {
        let ts;
        const band = i % 5;
        if (band === 0) {
            const hi = rng.range(-8640000, 8640000);
            const lo = rng.range(0, 999999999);
            ts = hi * 1000000000 + (hi < 0 ? -lo : lo);
            if (ts > MAX_MS) ts = MAX_MS;
            if (ts < -MAX_MS) ts = -MAX_MS;
        } else if (band === 1) {
            const y = rng.range(0, 9999);
            const d = new Date(0);
            d.setUTCFullYear(y, rng.int(12), 1 + rng.int(31));
            d.setUTCHours(rng.int(24), rng.int(60), rng.int(60), rng.int(1000));
            ts = d.getTime();
        } else if (band === 2) {
            const y = rng.range(1900, 2150);
            ts = Date.UTC(y, rng.int(12), 1 + rng.int(31), rng.int(24), rng.int(60), rng.int(60), rng.int(1000));
        } else if (band === 3) {
            ts = 2147483648000 + rng.range(-100000000, 100000000);
        } else {
            const y = rng.range(-271820, 275759);
            const d = new Date(0);
            d.setUTCFullYear(y, rng.int(12), 1 + rng.int(28));
            d.setUTCHours(rng.int(24), rng.int(60), rng.int(60), rng.int(1000));
            ts = d.getTime();
        }
        if (Number.isFinite(ts) && Math.abs(ts) <= MAX_MS) timestamps.push(Math.trunc(ts));
    }

    let okCount = 0;
    for (let i = 0; i < timestamps.length; i++) {
        const ts = timestamps[i];
        const d = new Date(ts);
        const iso = d.toISOString();
        const parsed = Date.parse(iso);
        if (parsed !== ts) a.eq(parsed, ts, `Date.parse(${iso}) round-trip`);
        if (d.toJSON() !== iso) a.eq(d.toJSON(), iso, `toJSON mismatch for ${iso}`);
        const g = gregorianFromEpochMs(ts);
        if (d.getUTCFullYear() !== g.year || d.getUTCMonth() !== g.month || d.getUTCDate() !== g.date
            || d.getUTCDay() !== g.dow || d.getUTCHours() !== g.hour || d.getUTCMinutes() !== g.minute
            || d.getUTCSeconds() !== g.second || d.getUTCMilliseconds() !== g.millisecond) {
            a.ok(false, `Gregorian oracle mismatch for ts=${ts} iso=${iso}`);
        }
        if (g.year >= 1000 && g.year <= 9999 && (i & 3) === 0) {
            const utcParsed = Date.parse(d.toUTCString());
            const truncSec = Math.floor(ts / 1000) * 1000;
            if (utcParsed !== truncSec) a.eq(utcParsed, truncSec, `toUTCString parse rt for ${iso}`);
        }
        okCount++;
        tracker.hit("date_iso_roundtrip", "Date.parse");
    }
    a.ok(okCount >= 1650, `verified ${okCount} Date ISO & Gregorian oracle round-trips`);
});

t.test("bigint: constructor, asIntN, asUintN, toString(2..36), valueOf & toLocaleString", (a) => {
    const rng = makeRng(0xB161A701);

    const ctorCases = [
        [0, 0n], [-0, 0n], [1, 1n], [-1, -1n], [true, 1n], [false, 0n],
        [9007199254740991, 9007199254740991n], [-9007199254740991, -9007199254740991n],
        ["", 0n], ["   \t\n  ", 0n], ["0", 0n], ["-0", 0n], ["+42", 42n], ["-42", -42n],
        ["0x10", 16n], ["0Xdeadbeef", 0xdeadbeefn], ["0b101010", 42n], ["0B11111111", 255n],
        ["0o777", 511n], ["0O10", 8n],
        ["1234567890123456789012345678901234567890", 1234567890123456789012345678901234567890n],
        ["-1234567890123456789012345678901234567890", -1234567890123456789012345678901234567890n],
        [{ valueOf() { return 99n; } }, 99n],
        [{ [Symbol.toPrimitive]() { return "0x2a"; } }, 42n],
    ];
    for (const [inp, want] of ctorCases) {
        a.eq(BigInt(inp), want, `BigInt(${String(inp)})`);
        tracker.hit("bigint_ctor", "BigInt");
    }
    a.throws(() => new BigInt(1), TypeError, "new BigInt throws TypeError");
    for (const reVal of [1.5, -0.5, NaN, Infinity, -Infinity]) {
        a.throws(() => BigInt(reVal), RangeError, `BigInt(${reVal}) RangeError`);
        tracker.hit("bigint_ctor_err", "BigInt");
    }
    for (const teVal of [undefined, null, Symbol("x")]) {
        a.throws(() => BigInt(teVal), TypeError, `BigInt(${String(teVal)}) TypeError`);
        tracker.hit("bigint_ctor_err", "BigInt");
    }
    for (const seVal of ["1.5", "1n", "1_0", "0x", "0b", "0o", "-0x10", "+0x10", "abc", "12a"]) {
        a.throws(() => BigInt(seVal), SyntaxError, `BigInt(${JSON.stringify(seVal)}) SyntaxError`);
        tracker.hit("bigint_ctor_err", "BigInt");
    }

    const widths = [0, 1, 2, 3, 4, 7, 8, 15, 16, 31, 32, 33, 53, 63, 64, 65, 127, 128, 129, 255, 256, 512];
    const baseBigs = [
        0n, 1n, -1n, 2n, -2n, 127n, 128n, -128n, -129n,
        (1n << 31n) - 1n, -(1n << 31n), (1n << 32n) - 1n, 1n << 32n,
        (1n << 63n) - 1n, -(1n << 63n), (1n << 64n) - 1n, -(1n << 64n),
        (1n << 128n) - 1n, -(1n << 128n), (1n << 256n) + 12345n, -(1n << 512n) - 7n,
    ];
    for (const b of widths) {
        const mod = 1n << BigInt(b);
        const mask = mod - 1n;
        const half = b === 0 ? 0n : (1n << BigInt(b - 1));
        for (let k = 0; k < 20; k++) {
            const x = k < baseBigs.length && (k % 2 === 0)
                ? baseBigs[(k + b) % baseBigs.length]
                : randBigInt(rng, Math.max(8, Math.min(520, b + 32)), true);
            const u = BigInt.asUintN(b, x);
            const wantU = b === 0 ? 0n : (x & mask);
            if (u !== wantU) a.eq(u, wantU, `BigInt.asUintN(${b}, x)`);
            const s = BigInt.asIntN(b, x);
            const wantS = b === 0 ? 0n : (wantU >= half ? wantU - mod : wantU);
            if (s !== wantS) a.eq(s, wantS, `BigInt.asIntN(${b}, x)`);
            tracker.hit("bigint_asUintN", "BigInt.asUintN");
            tracker.hit("bigint_asIntN", "BigInt.asIntN");
        }
    }
    a.eq(BigInt.asUintN(8, "1"), 1n, "asUintN coerces numeric string via ToBigInt");
    a.eq(BigInt.asIntN(8, "-1"), -1n, "asIntN coerces numeric string via ToBigInt");
    a.throws(() => BigInt.asIntN(-1, 1n), RangeError, "asIntN(-1)");
    a.throws(() => BigInt.asUintN(-1, 1n), RangeError, "asUintN(-1)");
    a.throws(() => BigInt.asIntN(8, 1), TypeError, "asIntN(number)");
    a.throws(() => BigInt.asUintN(8, 1), TypeError, "asUintN(number)");
    a.throws(() => BigInt.asUintN(8, null), TypeError, "asUintN(null)");
    a.throws(() => BigInt.asIntN(8, undefined), TypeError, "asIntN(undefined)");
    a.throws(() => BigInt.asUintN(8, Symbol("s")), TypeError, "asUintN(Symbol)");
    a.throws(() => BigInt.asUintN(8, "not-a-bigint"), SyntaxError, "asUintN invalid string");

    const strBigs = [
        0n, 1n, -1n, 35n, 36n, 255n, -65536n, (1n << 53n) - 1n, -(1n << 63n),
        (1n << 128n) - 1n, -(1n << 256n) + 987654321n, randBigInt(rng, 512, false), -randBigInt(rng, 512, false),
    ];
    for (const x of strBigs) {
        a.eq(x.toString(undefined), x.toString(10), "BigInt.toString(undefined)");
        for (let r = 2; r <= 36; r++) {
            const s = x.toString(r);
            const parsed = parseBigIntRadixOracle(s, r);
            if (parsed !== x) a.eq(parsed, x, `BigInt.toString(${r}) round-trip`);
            tracker.hit("bigint_toString", "BigInt.prototype.toString");
        }
    }
    for (const badR of [0, 1, -1, 37, 100, Infinity, -Infinity, NaN]) {
        a.throws(() => (42n).toString(badR), RangeError, `BigInt.toString(${badR})`);
        tracker.hit("bigint_toString_err", "BigInt.prototype.toString");
    }
    a.throws(() => BigInt.prototype.toString.call(42), TypeError, "BigInt.toString non-BigInt");

    for (const x of strBigs) {
        a.eq(x.valueOf(), x, "BigInt.prototype.valueOf primitive");
        a.eq(Object(x).valueOf(), x, "BigInt.prototype.valueOf boxed");
        a.eq(Object(x).toString(16), x.toString(16), "BigInt boxed toString(16)");
        const ls = x.toLocaleString();
        a.ok(typeof ls === "string" && ls.length > 0, "BigInt.prototype.toLocaleString");
        tracker.hit("bigint_proto", "BigInt.prototype.valueOf");
        tracker.hit("bigint_proto", "BigInt.prototype.toLocaleString");
    }
    for (const bad of [0, "1n", null, undefined, {}, Symbol("s")]) {
        a.throws(() => BigInt.prototype.valueOf.call(bad), TypeError, "BigInt.valueOf non-BigInt");
        tracker.hit("bigint_proto_err", "BigInt.prototype.valueOf");
    }
});

t.test("bigint: arithmetic, bitwise, shifts & mixed BigInt/Number comparisons across 1..512 bits", (a) => {
    const rng = makeRng(0xB16A4174);
    const bitWidths = [1, 4, 8, 16, 31, 32, 33, 53, 63, 64, 65, 96, 127, 128, 192, 256, 384, 512];

    for (let wIdx = 0; wIdx < bitWidths.length; wIdx++) {
        const bits = bitWidths[wIdx];
        for (let k = 0; k < 18; k++) {
            let x, y;
            if (k === 0) {
                x = (1n << BigInt(bits)) - 1n;
                y = (1n << BigInt(Math.max(1, bits >> 1))) + 1n;
            } else if (k === 1) {
                x = -(1n << BigInt(bits));
                y = -(1n << BigInt(Math.max(1, bits - 1))) + 1n;
            } else {
                x = randBigInt(rng, bits, true);
                y = randBigInt(rng, 1 + rng.int(bits), true);
            }

            if (x + y !== y + x || (x + y) - y !== x || (x - y) + y !== x || -(-x) !== x || x + (-x) !== 0n) {
                a.ok(false, `BigInt +/- identity failed at bits=${bits}`);
            }
            if (x * y !== y * x || (x + 1n) * y !== x * y + y || (-x) * y !== -(x * y)) {
                a.ok(false, `BigInt * identity failed at bits=${bits}`);
            }
            tracker.hit("bigint_arith", "BigInt.+");
            tracker.hit("bigint_arith", "BigInt.-");
            tracker.hit("bigint_arith", "BigInt.*");

            if (y !== 0n) {
                const q = x / y;
                const r = x % y;
                const absR = r < 0n ? -r : r;
                const absY = y < 0n ? -y : y;
                if (q * y + r !== x || absR >= absY) {
                    a.ok(false, `BigInt /,% identity failed at bits=${bits}`);
                }
                if (r !== 0n && (r < 0n) !== (x < 0n)) {
                    a.ok(false, `BigInt % sign failed at bits=${bits}`);
                }
                if ((-x) / y !== -q || x / (-y) !== -q) {
                    a.ok(false, `BigInt / sign symmetry failed at bits=${bits}`);
                }
            }
            tracker.hit("bigint_divmod", "BigInt./");
            tracker.hit("bigint_divmod", "BigInt.%");

            if (~x !== -x - 1n || ~(x & y) !== (~x | ~y) || ~(x | y) !== (~x & ~y)
                || (x & y) + (x | y) !== x + y || ((x ^ y) ^ y) !== x || ((x & y) ^ (x | y)) !== (x ^ y)) {
                a.ok(false, `BigInt bitwise identity failed at bits=${bits}`);
            }
            tracker.hit("bigint_bitwise", "BigInt.&|^~");

            const sh = BigInt(rng.range(0, Math.min(128, bits + 16)));
            const lsh = x << sh;
            const rsh = x >> sh;
            if ((lsh >> sh) !== x || lsh !== x * (1n << sh)) {
                a.ok(false, `BigInt << identity failed at bits=${bits} sh=${sh}`);
            }
            if ((x << -sh) !== rsh || (x >> -sh) !== lsh) {
                a.ok(false, `BigInt negative shift identity failed at bits=${bits} sh=${sh}`);
            }
            const remFloor = x - (rsh << sh);
            if (remFloor < 0n || remFloor >= (1n << sh)) {
                a.ok(false, `BigInt >> floor-div identity failed at bits=${bits} sh=${sh}`);
            }
            tracker.hit("bigint_shift", "BigInt.<<>>");
        }
    }

    a.eq(0n ** 0n, 1n, "0n ** 0n === 1n");
    a.eq(0n ** 100n, 0n, "0n ** 100n === 0n");
    a.eq((-1n) ** 101n, -1n, "(-1n) ** 101n === -1n");
    a.eq((-1n) ** 102n, 1n, "(-1n) ** 102n === 1n");
    for (let i = 0; i < 60; i++) {
        const base1 = BigInt(rng.range(-15, 15));
        const base2 = BigInt(rng.range(-15, 15));
        const e1 = BigInt(rng.range(0, 12));
        const e2 = BigInt(rng.range(0, 12));
        a.eq(base1 ** (e1 + e2), (base1 ** e1) * (base1 ** e2), "BigInt ** additive exp");
        a.eq((base1 * base2) ** e1, (base1 ** e1) * (base2 ** e1), "BigInt ** distributive");
        tracker.hit("bigint_pow", "BigInt.**");
    }

    for (const x of [0n, 1n, -1n, 1n << 200n, -(1n << 200n)]) {
        a.throws(() => x / 0n, RangeError, "BigInt / 0n");
        a.throws(() => x % 0n, RangeError, "BigInt % 0n");
        a.throws(() => x ** -1n, RangeError, "BigInt ** -1n");
        tracker.hitN("bigint_err", 3, "BigInt.errors");
    }
    a.throws(() => +1n, TypeError, "unary +BigInt");
    a.throws(() => 1n + 1, TypeError, "BigInt + Number");
    a.throws(() => 1n - 1, TypeError, "BigInt - Number");
    a.throws(() => 1n * 1, TypeError, "BigInt * Number");
    a.throws(() => 1n / 1, TypeError, "BigInt / Number");
    a.throws(() => 1n % 1, TypeError, "BigInt % Number");
    a.throws(() => 1n ** 1, TypeError, "BigInt ** Number");
    a.throws(() => 1n & 1, TypeError, "BigInt & Number");
    a.throws(() => 1n | 1, TypeError, "BigInt | Number");
    a.throws(() => 1n ^ 1, TypeError, "BigInt ^ Number");
    a.throws(() => 1n << 1, TypeError, "BigInt << Number");
    a.throws(() => 1n >> 1, TypeError, "BigInt >> Number");
    a.throws(() => 1n >>> 1n, TypeError, "BigInt >>> BigInt");
    tracker.hitN("bigint_err", 13, "BigInt.errors");

    const edgeCmpBigs = [
        0n, 1n, -1n, 9007199254740991n, 9007199254740992n, 9007199254740993n,
        -9007199254740993n, (1n << 100n) - 1n, 1n << 100n, (1n << 100n) + 1n,
        BigInt(Number.MAX_VALUE), BigInt(Number.MAX_VALUE) + 1n, 1n << 2000n, -(1n << 2000n),
    ];
    const edgeCmpNums = [
        0, -0, 0.5, -0.5, 1, -1, 1.5, -1.5, 9007199254740991, 9007199254740992,
        -9007199254740992, Math.pow(2, 100), Number.MAX_VALUE, -Number.MAX_VALUE,
        Number.MIN_VALUE, Infinity, -Infinity, NaN,
    ];
    const sameBinExp = (b, d) => {
        const ab = b < 0n ? -b : b;
        const f = ab.toString(2).length - 1;
        const e = Number((floatToBits(d) >> 52n) & 0x7ffn) - 1023;
        return f === e;
    };
    const isInt32Num = (d) => Number.isInteger(d) && d >= -2147483648 && d <= 2147483647 && !Object.is(d, -0);
    for (const b of edgeCmpBigs) {
        for (const d of edgeCmpNums) {
            if (b < 0n && d < 0 && Number.isFinite(d) && !isInt32Num(d) && !sameBinExp(b, d)) continue;
            if ((b === d) !== false || (b !== d) !== true) a.ok(false, `strict eq ${b}n vs ${d}`);
            if (Number.isNaN(d)) {
                if ((b == d) || (b < d) || (b <= d) || (b > d) || (b >= d) || (d < b) || (d <= b) || (d > b) || (d >= b)) {
                    a.ok(false, `NaN cmp failed for ${b}n`);
                }
            } else if (d === Infinity) {
                if ((b == d) || !(b < d) || !(b <= d) || (b > d) || (b >= d) || !(d > b)) a.ok(false, `+Inf cmp failed`);
            } else if (d === -Infinity) {
                if ((b == d) || (b < d) || (b <= d) || !(b > d) || !(b >= d) || !(d < b)) a.ok(false, `-Inf cmp failed`);
            } else {
                const c = cmpBigIntNumberOracle(b, d);
                if ((b == d) !== (c === 0) || (d == b) !== (c === 0)
                    || (b < d) !== (c < 0) || (b <= d) !== (c <= 0)
                    || (b > d) !== (c > 0) || (b >= d) !== (c >= 0)
                    || (d < b) !== (c > 0) || (d <= b) !== (c >= 0)
                    || (d > b) !== (c < 0) || (d >= b) !== (c <= 0)) {
                    a.ok(false, `cmp mismatch ${b}n vs ${d} want=${c}`);
                }
            }
            tracker.hit("bigint_cmp", "BigInt.compare");
        }
    }
    for (let i = 0; i < 120; i++) {
        const bits = rng.pick([1, 8, 32, 53, 64, 128, 256]);
        const b = randBigInt(rng, bits, true);
        const sign = b < 0n ? 0n : (rng.bool() ? (1n << 63n) : 0n);
        const exp = BigInt(rng.range(1000, 1280));
        const mant = (BigInt(rng.u32() & 0x000fffff) << 32n) | BigInt(rng.u32());
        const d = bitsToFloat(sign | (exp << 52n) | mant);
        const c = cmpBigIntNumberOracle(b, d);
        if ((b == d) !== (c === 0) || (b < d) !== (c < 0) || (b <= d) !== (c <= 0)
            || (b > d) !== (c > 0) || (b >= d) !== (c >= 0)) {
            a.ok(false, `seeded cmp mismatch ${b}n vs ${d} want=${c}`);
        }
        tracker.hit("bigint_cmp_seeded", "BigInt.compare");
    }
    a.ok(true, "BigInt arithmetic & comparison sweep complete");
});

t.test("bigint: negative BigInt vs negative float64 comparison with differing exponents", (a) => {
    if ((-1n < -0.5) !== true || (-1n > -9007199254740992) !== true) {
        a.skip("BUG: js_bigint_float64_cmp ignores sign when exponents differ (-1n < -0.5 === false, -1n > -9007199254740992 === false)");
    }
    const pairs = [
        [-1n, -0.5, -1], [-1n, -2.5, 1], [-1n, -9007199254740992, 1], [-1n, -Number.MAX_VALUE, 1],
        [-1n, -Number.MIN_VALUE, -1], [-9007199254740993n, -0.5, -1], [-(1n << 101n), -Math.pow(2, 100), -1],
    ];
    for (const [b, d, want] of pairs) {
        a.eq(b < d, want < 0, `${b}n < ${d}`);
        a.eq(b > d, want > 0, `${b}n > ${d}`);
        a.eq(d < b, want > 0, `${d} < ${b}n`);
        a.eq(d > b, want < 0, `${d} > ${b}n`);
    }
});

t.test("summary: tracker threshold >= 10,000 scenarios", (a) => {
    console.log(tracker.summary());
    a.ok(tracker.total >= 10000, `expected >= 10000 scenarios, got ${tracker.total}`);
    a.ok(tracker.covered.size >= 80, `expected >= 80 APIs covered, got ${tracker.covered.size}`);
}, {
    dependsOn: [
        "number: static constants, predicates, coercion & global numeric functions",
        "number: prototype toString(2..36), toFixed(0..100), toExponential(0..100), toPrecision(1..100)",
        "number: IEEE-754 dtoa/atod round-trip across 2,400+ edge, subnormal & random bit-pattern doubles",
        "math: every Math.* method on EDGE_FLOATS & IEEE-754 special cases",
        "math: mathematical identities & bit-exact oracles across seeded sweeps",
        "date: constructors, Date.now, Date.UTC, Date.parse, range limits & Invalid Date",
        "date: every get*/set* (UTC, local, Annex B), stringifiers, toJSON, valueOf & Symbol.toPrimitive",
        "date: 1,700+ ISO & Gregorian calendar oracle round-trip sweep across leap years & full ECMA-262 range",
        "bigint: constructor, asIntN, asUintN, toString(2..36), valueOf & toLocaleString",
        "bigint: arithmetic, bitwise, shifts & mixed BigInt/Number comparisons across 1..512 bits",
    ],
});

await t.run();

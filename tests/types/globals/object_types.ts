// tests/types/globals: compile-time contract of the Object statics in src/types/globals.d.ts (tsc --strict --noEmit against dynajs.d.ts); @ts-expect-error lines must stay errors.
export {};

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

interface User { name: string; age: number; email?: string; address: { city: string; zip: number }; tags: string[] }
declare const user: User;
declare const dict: Record<string, number>;

const picked = Object.pick(["name", "age"], user);
assert<Eq<typeof picked, Pick<User, "name" | "age">>>();
const pickedAbsent = Object.pick(["name", "nope"], user);
assert<Eq<typeof pickedAbsent, Pick<User, "name">>>();
const pickedDict = Object.pick(["a"], dict);
assert<Eq<typeof pickedDict, { a: number }>>();
// @ts-expect-error pick takes the key list first, then the object
Object.pick(user, ["name"]);
// @ts-expect-error null/undefined is a TypeError at run time
Object.pick(["a"], null);

const omitted = Object.omit(["age", "tags"], user);
assert<Eq<typeof omitted, Omit<User, "age" | "tags">>>();
// @ts-expect-error a removed key is gone from the result
omitted.age;

const dropped = Object.dissoc("age", user);
assert<Eq<typeof dropped, Omit<User, "age">>>();
// @ts-expect-error dissoc is (key, obj): the old (obj, key) order is wrong
Object.dissoc(user, "age");

const assoced = Object.assoc("age", "old", user);
assert<Eq<typeof assoced["age"], string>>();
assert<Eq<typeof assoced["name"], string>>();

const pairs = Object.toPairs({ a: 1, b: "x" });
assert<Eq<typeof pairs, (["a", number] | ["b", string])[]>>();
const numPairs = Object.toPairs({ 1: "a", b: 2 });
assert<Eq<typeof numPairs, (["1", string] | ["b", number])[]>>();
const strPairs = Object.toPairs("ab");
assert<Eq<typeof strPairs, [string, string][]>>();
const arrPairs = Object.toPairs([true, false]);
assert<Eq<typeof arrPairs, [string, boolean][]>>();
const built = Object.fromPairs([["a", 1], ["b", 2]]);
assert<Eq<typeof built, Record<string, number>>>();

const name = Object.prop("name", user);
assert<Eq<typeof name, string>>();
const unknownKey = Object.prop("anything", user);
assert<Eq<typeof unknownKey, unknown>>();
const email = Object.propOr("none", "email", user);
assert<Eq<typeof email, string>>();
const ages = Object.props(["age", "name"], user);
assert<Eq<typeof ages, (string | number)[]>>();

const city = Object.path(["address", "city"], user);
assert<Eq<typeof city, string | undefined>>();
const zipOr = Object.pathOr(0, ["address", "zip"], user);
assert<Eq<typeof zipOr, number>>();
const firstTag = Object.path(["tags", 0], user);
assert<Eq<typeof firstTag, string | undefined>>();
const dynPath: string[] = ["address", "city"];
const dyn = Object.path(dynPath, user);
assert<Eq<typeof dyn, unknown>>();
const viaGet = Object.get(user, ["address", "zip"]);
assert<Eq<typeof viaGet, number | undefined>>();
const dotted = Object.get(user, "address.zip");
assert<Eq<typeof dotted, number | undefined>>();
const dottedIdx = Object.get(user, "tags.0");
assert<Eq<typeof dottedIdx, string | undefined>>();
const wideStr: string = "address.zip";
assert<Eq<ReturnType<typeof Object.keysIn>, string[]>>();
const wide = Object.get(user, wideStr);
assert<Eq<typeof wide, unknown>>();
assert<Eq<typeof Object.path<User, "address.city">, (path: "address.city", obj: User) => string | undefined>>();
const strPath = Object.pathOr("none", "address.city", user);
assert<Eq<typeof strPath, string>>();
Object.hasPath("a.b", user);
Object.assocPath("a.b", 1, {});
Object.dissocPath("a.b", user);
Object.modifyPath("a.b", (x) => x, user);
Object.pathEq(1, "a.b", user);
Object.pathSatisfies((v) => v === 1, "a.b", user);
Object.paths(["a.b", ["a", 0]], user);
Object.path(["a"], null);
Object.path(["a"], 5);
Object.path([Symbol.iterator], user);
Object.path([0, "a", Symbol.iterator], user);

const same: User = Object.set(user, "address.city", "Pune");
void same;
const nilSet: null = Object.set(null, "a", 1);
void nilSet;

const mr = Object.mergeRight({ a: 1, b: "x" }, { b: 2, c: true });
assert<Eq<typeof mr["b"], number>>();
assert<Eq<typeof mr["a"], number>>();
assert<Eq<typeof mr["c"], boolean>>();
const ml = Object.mergeLeft({ a: 1, b: "x" }, { b: 2, c: true });
assert<Eq<typeof ml["b"], string>>();
assert<Eq<typeof ml["c"], boolean>>();
const mdMap = Object.mergeDeepRight({ a: new Map<string, number>() }, { a: { z: 1 } });
assert<Eq<typeof mdMap["a"], { z: number }>>();
const mdDate = Object.mergeDeepRight({ a: { z: 1 } }, { a: new Date(0) });
assert<Eq<typeof mdDate["a"], Date>>();
const md = Object.mergeDeepRight({ a: { x: 1, y: "s" }, list: [1] }, { a: { x: "now" }, list: ["z"] });
assert<Eq<typeof md["a"]["x"], string>>();
assert<Eq<typeof md["a"]["y"], string>>();
assert<Eq<typeof md["list"], string[]>>();
// @ts-expect-error null is a TypeError at run time
Object.mergeRight(null, {});

const ev = Object.evolve({ age: (n: number) => String(n), address: { zip: (z: number) => z > 0 } }, user);
assert<Eq<typeof ev["age"], string>>();
assert<Eq<typeof ev["name"], string>>();
assert<Eq<typeof ev["address"]["zip"], boolean>>();
assert<Eq<typeof ev["address"]["city"], string>>();
// @ts-expect-error the transform of age takes the age (number), not a string
Object.evolve({ age: (n: string) => n }, user);

const mapped = Object.mapObjIndexed((v, k, o) => `${k}${v}${Object.size(o)}`, { a: 1, b: 2 });
assert<Eq<typeof mapped, { a: string; b: string }>>();
const mappedArr = Object.mapObjIndexed((v) => String(v), [1, 2]);
assert<Eq<typeof mappedArr, { [index: string]: string }>>();
const each = Object.forEachObjIndexed(() => {}, { a: 1 });
assert<Eq<typeof each, { a: number }>>();
const keyed = Object.mapKeys((k) => k.toUpperCase(), dict);
assert<Eq<typeof keyed, Record<string, number>>>();
const withFn = Object.mergeWith((a, b) => a + b, { a: 1, b: 1 }, { a: 2, c: 3 });
assert<Eq<typeof withFn["a"], number>>();
assert<Eq<typeof withFn["c"], number>>();
const modified = Object.modify("age", (n) => n > 18, user);
assert<Eq<typeof modified["age"], boolean>>();
const all = Object.pickAll(["name", "ghost"], user);
assert<Eq<typeof all, { name: string; ghost: undefined }>>();
const proj = Object.project(["name"], [user, user]);
assert<Eq<typeof proj, Pick<User, "name">[]>>();
const renamed = Object.renameKeys({ name: "fullName" } as const, user);
assert<Eq<typeof renamed["fullName"], string>>();
assert<Eq<typeof renamed["age"], number>>();
const dflt = Object.defaults(user, { age: 0, extra: true });
assert<Eq<typeof dflt["extra"], boolean>>();
assert<Eq<typeof dflt["age"], number>>();
assert<Eq<typeof dflt["name"], string>>();
// @ts-expect-error obj comes first: the defaults are the second argument
Object.defaults(null, { a: 1 });
const picker = Object.pickBy((v, k) => k.length > 1 && v !== undefined, user);
assert<Eq<typeof picker, Partial<User>>>();

Object.where({ age: (a) => a > 1 }, user);
Object.where({ ghost: (v) => v === undefined }, user);
Object.where({ age: (a) => a > 1, ghost: (v) => v === undefined }, user);
Object.whereAny({ ghost: (v) => v === undefined }, user);
Object.whereEq({ name: "x" }, user);
Object.whereEq({ age: "old", ghost: 1 }, user);
Object.whereEq(5, user);
Object.propSatisfies((v) => v > 1, "age", user);
Object.propSatisfies((v) => v === undefined, "ghost", user);
Object.pathSatisfies((z) => z === 1, ["address", "zip"], user);
// @ts-expect-error the where predicate for age receives a number
Object.where({ age: (a: string) => a.length > 1 }, user);
// @ts-expect-error a nil spec is a TypeError
Object.whereEq(null, user);

Object.propIs(Number, "age", user);
Object.propIs(BigInt, "age", user);
Object.propIs(Symbol, "age", user);
Object.propIs(class Marker {}, "age", user);
// @ts-expect-error a plain object is not a type tag (TypeError at run time)
Object.propIs({}, "age", user);

const isObj: unknown = user;
if (Object.isObject(isObj)) {
    assert<Eq<typeof isObj, PlainObject>>();
}
const maybe: string | null | undefined = Math.random() > 2 ? null : "x";
if (Object.isNotNil(maybe)) assert<Eq<typeof maybe, string>>();
declare const fallback: number;
const def = Object.defaultTo(fallback, maybe);
assert<Eq<typeof def, string | number>>();
function args() { return Object.isArguments(arguments); }
void args;

const grouped = Object.groupBy(new Set([1, 2, 3]), (n) => (n % 2 ? "odd" : "even"));
assert<Eq<typeof grouped, Partial<Record<"odd" | "even", number[]>>>>();

Object.size("string is boxed");
Object.keysIn(5);
Object.has("a", null);
Object.hasPath(["a"], undefined);
Object.propEq({ deep: [1] }, "tags", user);
// @ts-expect-error null/undefined is a TypeError at run time
Object.size(undefined);
// @ts-expect-error null/undefined is a TypeError at run time
Object.keysIn(null);

const ap = Object.assocPath(["a", "b"], 1, { z: 1 });
assert<Eq<typeof ap["z"], number>>();
const apArr = Object.assocPath([0], 1, [1, 2]);
assert<Eq<typeof apArr, number[]>>();
const apNil = Object.assocPath(["a"], 1, null);
assert<Eq<typeof apNil, PlainObject>>();
const dp = Object.dissocPath(["a"], null);
assert<Eq<typeof dp, null>>();

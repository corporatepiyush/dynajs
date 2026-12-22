// tests/types/lexparse: compile-time contract of src/modules/lexparse/lexparse.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Lexer, Parser } from "dyna:lexparse";
import { SyntaxTree } from "dyna:mmapds";

const lx = new Lexer([{ name: "id", pattern: "[a-z]+" }, { name: "ws", pattern: " +", skip: true, ignoreCase: true }], { maxStates: 100 });
const names: string[] = lx.names;
const n: number = lx.stateCount + lx.classCount + lx.ruleCount;
const err: 65535 = Lexer.ERROR;
const toks = lx.tokenize("a b", { strict: false });
const kinds: Uint16Array = toks.kinds;
const starts: Uint32Array = toks.starts;
const ends: Uint32Array = toks.ends;
const count: number = toks.count + toks.errors;
lx.tokenize(new Uint8Array(2));
lx.tokenize(new ArrayBuffer(2));
// @ts-expect-error a rule needs a name and a pattern
new Lexer([{ name: "x" }]);
// @ts-expect-error input is bytes or a string
lx.tokenize(5);
// @ts-expect-error unknown option keys are TypeError
lx.tokenize("a", { loose: true });

const p = new Parser("s <- id*", lx, { start: "s", maxDepth: 10, maxSteps: 1000, maxNodes: 1000 });
const res = p.parse("a b");
const tree: SyntaxTree = res.tree;
const size: number = tree.size + res.tokens.count;
const rules: string[] = p.rules;
const back: Lexer = p.lexer;
// @ts-expect-error the grammar is a string
new Parser(1, lx);
// @ts-expect-error a Lexer is required
new Parser("s <- id", {});
// @ts-expect-error unknown option keys are TypeError
new Parser("s <- id", lx, { depth: 1 });

const st = SyntaxTree.fromParents({ columns: { parent: new Uint32Array([0xffffffff]), kind: new Uint16Array([0]) }, kinds: ["a"] });
const k: string = st.kindName(0);
void [names, n, err, kinds, starts, ends, count, size, rules, back, k];

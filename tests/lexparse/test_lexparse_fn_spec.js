// covers: contract dyna:mmapds.SyntaxTree -- function-level spec for SyntaxTree: build, queries, disk open/persist roundtrip and adversarial checks
import { SyntaxTree } from "dyna:mmapds";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:mmapds");

let tmpDir = null;
let fileSeq = 0;
function tmpPath(name) {
    return new Path(`${tmpDir}/${name}_${++fileSeq}.mds`);
}

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-syntaxtree-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

m.cls("SyntaxTree", (c) => {
    c.fn("core", (t) => {
        t.it("builds fromParents and answers structural, subtree, ancestor, join, and persist/open queries", async (a) => {
            // 0: Program (root)
            //   1: Func (role: decl)
            //     2: Block
            //       3: Ident (value: 42)
            //     4: Ident (role: param, value: 7)
            const p = tmpPath("syntaxtree");
            const st = SyntaxTree.fromParents({
                columns: {
                    parent: new Uint32Array([0xFFFFFFFF, 0, 1, 2, 1]),
                    kind: new Uint16Array([0, 1, 2, 3, 3]),
                    role: new Uint8Array([0, 1, 0, 0, 2]),
                    tok: new Uint32Array([0, 0, 2, 3, 1]),
                    tokEnd: new Uint32Array([5, 5, 4, 4, 2]),
                    value: new Uint32Array([0, 0, 0, 42, 7]),
                },
                kinds: ["Program", "Func", "Block", "Ident"],
                roles: ["none", "decl", "param"],
                path: p,
            });

            a.expect(st.size).toBe(5);
            a.expect(st.roots).toBe(1);
            a.expect(st.kinds).toEqual(["Program", "Func", "Block", "Ident"]);
            a.expect(st.roles).toEqual(["none", "decl", "param"]);
            a.expect(st.mmapStats().partitionSize).toBeGreaterThan(0);

            a.expect(st.kind(0)).toBe(0);
            a.expect(st.kindName(1)).toBe("Func");
            a.expect(st.parent(0)).toBe(-1);
            a.expect(st.parent(1)).toBe(0);
            a.expect(st.end(0)).toBe(5);
            a.expect(st.depth(3)).toBe(3);
            a.expect(st.role(1)).toBe(1);
            a.expect(st.value(3)).toBe(42);
            a.expect(st.orig(3)).toBe(3);
            a.expect(st.span(3)).toEqual([3, 4]);
            a.expect(st.column("kind").length).toBe(5);
            a.expect(Array.from(st.children())).toEqual([0]);
            a.expect(Array.from(st.children(1))).toEqual([2, 4]);
            a.expect(Array.from(st.ofKind("Ident"))).toEqual([3, 4]);
            a.expect(st.ancestorOfKind(3, "Func")).toBe(1);
            a.expect(st.isAncestor(1, 3)).toBe(true);
            a.expect(st.isAncestor(3, 1)).toBe(false);
            a.expect(Array.from(await st.findInSubtree(0, { kind: "Ident", value: 42 }))).toEqual([3]);
            a.expect(Array.from(st.childrenOfKind(1, "Ident"))).toEqual([4]);
            a.expect(st.childByRole(1, "param")).toBe(4);
            a.expect(st.nearestAncestorAny(3, ["Func", "Program"])).toBe(1);
            a.expect(Array.from(await st.subtreesJoin("Func", "Ident"))).toEqual([1, 3, 1, 4]);

            const cp = await st.clone();
            a.expect(await cp.equals(st)).toBe(true);
            await st.persist();
            a.expect(await st.verify()).toBe(true);
            st.close();

            const re = SyntaxTree.open({ path: p, readOnly: true });
            a.expect(await re.equals(cp)).toBe(true);
            a.expect(await re.verify()).toBe(true);
            re.close();
            cp.close();
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => SyntaxTree.fromParents({ columns: x, kinds: ["A"] }));
            verify.prototypeIntegrity(a, () => {
                const t0 = SyntaxTree.fromParents({ columns: { parent: new Uint32Array([0xFFFFFFFF]), kind: new Uint16Array([0]) }, kinds: ["Root"] });
                t0.close();
            });
        });
    });
});

m.run();

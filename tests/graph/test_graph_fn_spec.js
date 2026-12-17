// covers: contract dyna:graph.* -- function-level spec for Graph methods, graph CSR namespace, differential path checks, roundtrips, and adversarial checks
import { Graph, graph } from "dyna:graph";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:graph");

let tmpDir = null;
let fileSeq = 0;
function tmpPath(name) {
    return new Path(`${tmpDir}/${name}_${++fileSeq}.dyng`);
}

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-graph-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

function buildSampleDAG() {
    // 0 -> 1 (w=2), 0 -> 2 (w=5), 1 -> 2 (w=1), 1 -> 3 (w=4), 2 -> 3 (w=1)
    const g = new Graph({ directed: true, weighted: true });
    g.addEdge(0, 1, 2, 1)
        .addEdge(0, 2, 5, 2)
        .addEdge(1, 2, 1, 1)
        .addEdge(1, 3, 4, 2)
        .addEdge(2, 3, 1, 1);
    return g;
}

function buildUndirectedCommunity() {
    // Two triangles (0-1-2) and (3-4-5) connected by bridge (2-3)
    const g = new Graph({ directed: false, weighted: false });
    g.addEdge(0, 1).addEdge(1, 2).addEdge(2, 0);
    g.addEdge(3, 4).addEdge(4, 5).addEdge(5, 3);
    g.addEdge(2, 3);
    return g;
}

// ============================================================================
// Graph class methods
// ============================================================================
m.cls("Graph", (c) => {
    c.fn("fromEdges", (t) => {
        t.it("constructs directed/weighted/typed graphs matching addEdge", (a) => {
            const g = Graph.fromEdges(
                new Int32Array([0, 0, 1]),
                new Int32Array([1, 2, 2]),
                {
                    directed: true,
                    weighted: true,
                    weights: new Float64Array([1.5, 4.0, 2.0]),
                    types: new Uint8Array([0, 1, 2]),
                    nodes: 5,
                }
            );
            a.expect(g.nodeCount).toBe(5);
            a.expect(g.edgeCount).toBe(3);
            a.expect(g.hasEdge(0, 1)).toBe(true);
            a.expect(g.hasEdge(1, 0)).toBe(false);
            a.expect(g.dijkstra(0, 2)).toBeCloseTo(3.5, 9);
        });

        t.it("rejects mismatched lengths, bad types, and hostile args", (a) => {
            a.expect(() => Graph.fromEdges(new Int32Array([0, 1]), new Int32Array([1]))).toThrow(TypeError);
            a.expect(() => Graph.fromEdges(new Int32Array([0]), new Int32Array([1]), { types: new Uint8Array([32]) })).toThrow(RangeError);
            verify.hostileArgs(a, (x) => Graph.fromEdges(x, new Int32Array([0])));
        });
    });

    c.fn("addNode", (t) => {
        t.it("allocates sequential node ids and updates nodeCount", (a) => {
            const g = new Graph();
            a.expect(g.addNode()).toBe(0);
            a.expect(g.addNode()).toBe(1);
            a.expect(g.nodeCount).toBe(2);
            a.expect(g.edgeCount).toBe(0);
        });
    });

    c.fn("addEdge", (t) => {
        t.it("supports directed, undirected, weighted, and typed edges", (a) => {
            const g = new Graph({ directed: false, weighted: true });
            g.addEdge(0, 2, 3.5, 4);
            a.expect(g.nodeCount).toBe(3);
            a.expect(g.edgeCount).toBe(1);
            a.expect(g.hasEdge(0, 2)).toBe(true);
            a.expect(g.hasEdge(2, 0)).toBe(true);
            a.expect(g.hasEdge(0, 1)).toBe(false);
            a.expect(() => g.addEdge(0, 1, 1, 32)).toThrow(RangeError);
        });
    });

    c.fn("neighbors", (t) => {
        t.it("returns outgoing neighbors and writes into preallocated Int32Array via neighborsInto", (a) => {
            const g = buildSampleDAG();
            a.expect(g.neighbors(0)).toEqual([1, 2]);
            const out = new Int32Array(4);
            const deg = g.neighborsInto(0, out);
            a.expect(deg).toBe(2);
            a.expect(Array.from(out.subarray(0, deg))).toEqual([1, 2]);
            a.expect(() => g.neighborsInto(0, new Int32Array(1))).toThrow(RangeError);
        });
    });

    c.fn("transpose", (t) => {
        t.it("reverses directed edges preserving weights/types and inNeighbors/inNeighborsInto/degrees", (a) => {
            const g = buildSampleDAG();
            const rev = g.transpose();
            a.expect(rev.nodeCount).toBe(g.nodeCount);
            a.expect(rev.edgeCount).toBe(g.edgeCount);
            a.expect(rev.hasEdge(1, 0)).toBe(true);
            a.expect(rev.hasEdge(0, 1)).toBe(false);
            a.expect(g.inNeighbors(3).sort((x, y) => x - y)).toEqual([1, 2]);

            const buf = new Int32Array(4);
            const inDeg = g.inNeighborsInto(3, buf);
            a.expect(inDeg).toBe(2);
            a.expect(Array.from(buf.subarray(0, inDeg)).sort((x, y) => x - y)).toEqual([1, 2]);

            const degs = g.degrees();
            a.expect(Array.from(degs.out)).toEqual([2, 2, 1, 0]);
            a.expect(Array.from(degs.in)).toEqual([0, 1, 2, 2]);
        });
    });

    c.fn("subgraph", (t) => {
        t.it("extracts induced subgraph with optional type filtering and relabeling", (a) => {
            const g = buildSampleDAG();
            const sub = g.subgraph([1, 2, 3], { relabel: true });
            a.expect(sub.nodeCount).toBe(3);
            a.expect(sub.edgeCount).toBe(3);
            a.expect(sub.hasEdge(0, 1)).toBe(true); // 1 -> 2
            a.expect(sub.hasEdge(1, 2)).toBe(true); // 2 -> 3

            const typedSub = g.subgraph([0, 1, 2, 3], { types: 1 << 1 });
            a.expect(typedSub.hasEdge(0, 1)).toBe(true);
            a.expect(typedSub.hasEdge(0, 2)).toBe(false);
        });
    });

    c.fn("condensation", (t) => {
        t.it("builds SCC condensation DAG with componentOf and sizes", (a) => {
            const g = new Graph({ directed: true });
            g.addEdge(0, 1).addEdge(1, 0).addEdge(1, 2).addEdge(2, 3).addEdge(3, 2);
            const res = g.condensation();
            a.expect(res.dag.nodeCount).toBe(2);
            a.expect(res.dag.edgeCount).toBe(1);
            a.expect(res.componentOf[0]).toBe(res.componentOf[1]);
            a.expect(res.componentOf[2]).toBe(res.componentOf[3]);
            a.expect(res.componentOf[0]).not.toBe(res.componentOf[2]);
            a.expect(Array.from(res.sizes)).toEqual([2, 2]);
        });
    });

    c.fn("dominators", (t) => {
        t.it("computes Lengauer-Tarjan immediate dominators", (a) => {
            const g = buildSampleDAG();
            const idom = g.dominators(0);
            a.expect(Array.from(idom)).toEqual([-1, 0, 0, 0]);
        });
    });

    c.fn("bridges", (t) => {
        t.it("finds bridges and articulationPoints on undirected views", (a) => {
            const g = buildUndirectedCommunity();
            a.expect(Array.from(g.bridges())).toEqual([2, 3]);
            a.expect(Array.from(g.articulationPoints())).toEqual([2, 3]);
        });
    });

    c.fn("findCycle", (t) => {
        t.it("detects cycles in cyclic graphs and returns empty on DAGs, plus simpleCycles", (a) => {
            const dag = buildSampleDAG();
            a.expect(dag.findCycle().length).toBe(0);
            a.expect(dag.simpleCycles()).toEqual([]);

            const cyc = new Graph({ directed: true });
            cyc.addEdge(0, 1).addEdge(1, 2).addEdge(2, 0).addEdge(1, 3);
            const c0 = Array.from(cyc.findCycle());
            a.expect(c0.length).toBeGreaterThanOrEqual(3);
            const sc = cyc.simpleCycles({ maxLen: 5, limit: 10 });
            a.expect(sc.length).toBe(1);
            a.expect(sc[0].length).toBe(3);
        });
    });

    c.fn("kShortestPaths", (t) => {
        t.it("returns up to k loopless shortest paths in non-decreasing distance order", (a) => {
            const g = buildSampleDAG();
            const paths = g.kShortestPaths(0, 3, 4);
            // 0->1->2->3 (2+1+1=4), 0->1->3 (2+4=6), 0->2->3 (5+1=6)
            a.expect(paths.length).toBe(3);
            a.expect(paths[0]).toEqual({ dist: 4, path: [0, 1, 2, 3] });
            a.expect(paths[1].dist).toBe(6);
            a.expect(paths[2].dist).toBe(6);
        });
    });

    c.fn("reachable", (t) => {
        t.it("computes multi-source bounded-hop reachability forward and reverse", (a) => {
            const g = buildSampleDAG();
            a.expect(Array.from(g.reachable(0, { maxHops: 1 })).sort((x, y) => x - y)).toEqual([0, 1, 2]);
            a.expect(Array.from(g.reachable(3, { reverse: true, maxHops: 1 })).sort((x, y) => x - y)).toEqual([1, 2, 3]);
        });
    });

    c.fn("propagate", (t) => {
        t.it("runs SpMV feature propagation for sum, mean, min, max", (a) => {
            const g = new Graph({ directed: true });
            g.addEdge(0, 1).addEdge(0, 2).addEdge(1, 2);
            const f = new Float64Array([10, 20, 30]);
            const resSum = g.propagate(f, { op: "sum", steps: 1 });
            a.expect(Array.from(resSum)).toEqual([0, 10, 30]);
            const resMin = g.propagate(f, { op: "min", steps: 1 });
            const resMax = g.propagate(f, { op: "max", steps: 1 });
            const resMean = g.propagate(f, { op: "mean", steps: 1, damping: 0.5, normalize: "row" });
            a.expect(Array.from(resMin)).toEqual([10, 10, 10]);
            a.expect(Array.from(resMax)).toEqual([10, 10, 20]);
            a.expect(Array.from(resMean)).toBeAllClose([5, 15, 22.5], 1e-9, 1e-9);
        });
    });

    c.fn("fixpoint", (t) => {
        t.it("solves lattice dataflow fixpoints for or/and/min/max", (a) => {
            const g = new Graph({ directed: true });
            g.addEdge(0, 1).addEdge(1, 2).addEdge(2, 3);
            const init = new Uint32Array([0b0001, 0b0010, 0b0100, 0b1000]);
            const res = g.fixpoint(init, { op: "or" });
            a.expect(res.converged).toBe(true);
            a.expect(res.values[3]).toBe(0b1111);
            a.expect(res.values[0]).toBe(0b0001);
        });
    });

    c.fn("exportCSR", (t) => {
        t.it("exports CSR arrays matching adjacency, weights, and types", (a) => {
            const g = buildSampleDAG();
            const csr = g.exportCSR();
            a.expect(csr.directed).toBe(true);
            a.expect(csr.offsets.length).toBe(g.nodeCount + 1);
            a.expect(csr.edges.length).toBe(g.edgeCount);
            a.expect(csr.weights.length).toBe(g.edgeCount);
            a.expect(csr.types.length).toBe(g.edgeCount);
        });
    });

    c.fn("bfs", (t) => {
        t.it("supports array form, type filtering, and early-exit visitor", (a) => {
            const g = buildSampleDAG();
            a.expect(g.bfs(0)).toEqual([0, 1, 2, 3]);
            a.expect(g.bfs(0, { types: 1 << 1 })).toEqual([0, 1, 2, 3]);
            const seen = [];
            const cnt = g.bfs(0, { visit: (u) => { seen.push(u); return u === 1; } });
            a.expect(cnt).toBe(2);
            a.expect(seen).toEqual([0, 1]);
        });
    });

    c.fn("dfs", (t) => {
        t.it("supports array form, type filtering, and early-exit visitor", (a) => {
            const g = buildSampleDAG();
            const order = g.dfs(0);
            a.expect(order[0]).toBe(0);
            a.expect(order.length).toBe(4);
            const seen = [];
            const cnt = g.dfs(0, { visit: (u) => { seen.push(u); return seen.length === 2; } });
            a.expect(cnt).toBe(2);
        });
    });

    c.fn("shortestPathDifferential", (t) => {
        t.property("dijkstra, bellmanFord, shortestPathTree, shortestPath, and floydWarshall agree on random non-negative graphs", {
            seed: 4242,
            trials: 30,
        }, [
            gen.int(2, 10),
            gen.array(gen.tuple(gen.int(0, 9), gen.int(0, 9), gen.int(0, 25)), { min: 1, max: 25 }),
        ], (a, n, rawEdges) => {
            const g = new Graph({ directed: true, weighted: true });
            for (let i = 0; i < n; i++) g.addNode();
            for (const [u0, v0, w] of rawEdges) {
                const u = u0 % n;
                const v = v0 % n;
                g.addEdge(u, v, w);
            }
            const fw = g.floydWarshall();
            for (let src = 0; src < Math.min(n, 3); src++) {
                const dij = g.dijkstra(src);
                const bf = g.bellmanFord(src);
                const spt = g.shortestPathTree(src);
                for (let dst = 0; dst < n; dst++) {
                    a.eq(dij[dst], bf[dst]);
                    a.eq(dij[dst], fw[src][dst]);
                    a.eq(dij[dst], spt.dist[dst]);
                    const sp = g.shortestPath(src, dst);
                    a.eq(sp.dist, dij[dst]);
                    if (Number.isFinite(sp.dist)) {
                        a.eq(sp.path[0], src);
                        a.eq(sp.path[sp.path.length - 1], dst);
                    } else {
                        a.deep(sp.path, []);
                    }
                }
            }
        });
    });

    c.fn("bellmanFord", (t) => {
        t.it("handles negative edge weights correctly", (a) => {
            const g = new Graph({ directed: true, weighted: true });
            g.addEdge(0, 1, 5).addEdge(0, 2, 2).addEdge(1, 2, -4);
            a.expect(g.bellmanFord(0)).toEqual([0, 5, 1]);
        });
    });

    c.fn("topologicalSort", (t) => {
        t.it("produces valid topological order, supports visitor, and throws on cycle", (a) => {
            const g = buildSampleDAG();
            const order = g.topologicalSort();
            a.expect(order).toEqual([0, 1, 2, 3]);
            const seen = [];
            a.expect(g.topologicalSort({ visit: (u) => { seen.push(u); return u === 1; } })).toBe(2);
            a.expect(seen).toEqual([0, 1]);

            const cyc = new Graph({ directed: true });
            cyc.addEdge(0, 1).addEdge(1, 0);
            a.expect(() => cyc.topologicalSort()).toThrow(RangeError);
        });
    });

    c.fn("connectedComponents", (t) => {
        t.it("labels weakly connected components", (a) => {
            const g = new Graph({ directed: false });
            g.addEdge(0, 1).addEdge(2, 3);
            g.addNode(); // node 4 isolated
            const cc = g.connectedComponents();
            a.expect(cc[0]).toBe(cc[1]);
            a.expect(cc[2]).toBe(cc[3]);
            a.expect(cc[0]).not.toBe(cc[2]);
            a.expect(cc[4]).not.toBe(cc[0]);
            a.expect(cc[4]).not.toBe(cc[2]);
        });
    });

    c.fn("mst", (t) => {
        t.it("computes minimum spanning forest weight and edges", (a) => {
            const g = new Graph({ directed: false, weighted: true });
            g.addEdge(0, 1, 1).addEdge(1, 2, 2).addEdge(0, 2, 10);
            const res = g.mst();
            a.expect(res.weight).toBe(3);
            a.expect(res.edges.length).toBe(2);
        });
    });

    c.fn("aStar", (t) => {
        t.it("finds optimal path with admissible heuristic", (a) => {
            const g = buildSampleDAG();
            const res = g.aStar(0, 3, () => 0);
            a.expect(res).toEqual({ dist: 4, path: [0, 1, 2, 3] });
        });
    });

    c.fn("neighborhood", (t) => {
        t.it("returns k-hop nodes and hop distances", (a) => {
            const g = buildSampleDAG();
            const nb = g.neighborhood(0, 1);
            a.expect(Array.from(nb.nodes)).toEqual([0, 1, 2]);
            a.expect(Array.from(nb.dist)).toEqual([0, 1, 1]);
        });
    });

    c.fn("pathEndpoints", (t) => {
        t.it("finds typed-walk endpoints and enumerates walks via pathsInto", (a) => {
            const g = buildSampleDAG();
            const ends = g.pathEndpoints(0, [1 << 1, 1 << 1]);
            a.expect(Array.from(ends)).toEqual([2]); // 0 -t1-> 1 -t1-> 2

            const rows = new Int32Array(3 * 4);
            const types = new Uint8Array(2 * 4);
            const total = g.pathsInto(0, [1 << 1, 1 << 1], rows, types);
            a.expect(total).toBe(1);
            a.expect(Array.from(rows.subarray(0, 3))).toEqual([0, 1, 2]);
            a.expect(Array.from(types.subarray(0, 2))).toEqual([1, 1]);
        });
    });

    c.fn("criticalPath", (t) => {
        t.it("computes DAG longest path and throws on cycle/undirected", (a) => {
            const g = buildSampleDAG();
            const cp = g.criticalPath();
            // 0->2 (5) -> 3 (1) = 6; 0->1 (2) -> 3 (4) = 6
            a.expect(cp.length).toBe(6);
            a.expect(cp.path[0]).toBe(0);
            a.expect(cp.path[cp.path.length - 1]).toBe(3);

            const undir = new Graph({ directed: false });
            undir.addEdge(0, 1);
            a.expect(() => undir.criticalPath()).toThrow(TypeError);
        });
    });

    c.fn("analytics", (t) => {
        t.it("computes pageRank, topicPageRank, labelPropagation, louvain, modularity, coreNumbers, triangles, clustering", async (a) => {
            const g = buildUndirectedCommunity();

            const pr = await g.pageRank({ damping: 0.85 });
            a.expect(pr.length).toBe(6);
            let sum = 0;
            for (const x of pr) sum += x;
            a.expect(sum).toBeCloseTo(1.0, 5);

            const tpr = await g.topicPageRank([[0], { seeds: [5], weights: [1] }]);
            a.expect(tpr.length).toBe(12);
            a.expect(tpr[0]).toBeGreaterThan(tpr[5]);
            a.expect(tpr[6 + 5]).toBeGreaterThan(tpr[6 + 0]);

            const lp = await g.labelPropagation({ seed: 7 });
            a.expect(lp.length).toBe(6);

            const lv = await g.louvain({ seed: 7 });
            a.expect(lv.communities.length).toBe(6);
            a.expect(lv.count).toBeGreaterThanOrEqual(1);
            const q = await g.modularity(lv.communities);
            a.expect(q).toBeCloseTo(lv.modularity, 9);

            const cores = await g.coreNumbers();
            a.expect(Array.from(cores)).toEqual([2, 2, 2, 2, 2, 2]);

            const tri = await g.triangles();
            a.expect(tri.total).toBe(2);
            a.expect(Array.from(tri.perVertex)).toEqual([1, 1, 1, 1, 1, 1]);

            const cl = await g.clustering();
            a.expect(cl.local.length).toBe(6);
            a.expect(cl.average).toBeGreaterThan(0);
            a.expect(cl.transitivity).toBeGreaterThan(0);
        });

        t.it("computes betweenness, closeness, SCC, WCC, topologicalLevels, maxFlow, bipartiteMatching, linkPrediction", async (a) => {
            const g = buildUndirectedCommunity();
            const btw = await g.betweenness();
            a.expect(btw[2]).toBeGreaterThan(btw[0]);
            a.expect(btw[3]).toBeGreaterThan(btw[5]);

            const cls = await g.closeness();
            a.expect(cls[2]).toBeGreaterThan(cls[0]);

            const dag = buildSampleDAG();
            const scc = await dag.stronglyConnectedComponents();
            a.expect(scc.count).toBe(4);
            const wcc = await dag.weaklyConnectedComponents();
            a.expect(wcc.count).toBe(1);
            const levels = await dag.topologicalLevels();
            a.expect(levels.count).toBe(4);
            a.expect(Array.from(levels.labels)).toEqual([0, 1, 2, 3]);

            const mf = await dag.maxFlow(0, 3);
            // 0->1 cap 2, 0->2 cap 5; 1->3 cap 4, 2->3 cap 1, 1->2 cap 1 => max flow = 3
            a.expect(mf.value).toBeCloseTo(3, 9);
            a.expect(mf.sourceSide[0]).toBe(1);
            a.expect(mf.sourceSide[3]).toBe(0);

            const bip = new Graph({ directed: false });
            bip.addEdge(0, 2).addEdge(0, 3).addEdge(1, 2);
            const bm = await bip.bipartiteMatching();
            a.expect(bm.size).toBe(2);

            const lpScores = await g.linkPrediction([[0, 3], [0, 1]], { method: "jaccard" });
            a.expect(lpScores.length).toBe(2);
            const cnScores = await g.linkPrediction([0, 1], { method: "commonNeighbors" });
            a.expect(cnScores[0]).toBe(1);
        });
    });

    c.fn("serialize", (t) => {
        t.it("roundtrips random weighted/typed graphs via serialize/deserialize and save/load", (a) => {
            verify.roundtrip(a, {
                gen: gen.array(gen.tuple(gen.int(0, 7), gen.int(0, 7), gen.int(1, 20), gen.int(0, 5)), { min: 0, max: 20 }),
                trials: 25,
                seed: 5151,
                encode(edges) {
                    const g = new Graph({ directed: true, weighted: true });
                    for (const [u, v, w, ty] of edges) g.addEdge(u, v, w, ty);
                    return g.serialize();
                },
                decode(bytes) {
                    const g = Graph.deserialize(bytes);
                    const csr = g.exportCSR();
                    return {
                        n: g.nodeCount,
                        m: g.edgeCount,
                        offsets: Array.from(csr.offsets),
                        edges: Array.from(csr.edges),
                        weights: csr.weights ? Array.from(csr.weights) : [],
                        types: csr.types ? Array.from(csr.types) : [],
                    };
                },
                compare(got, origEdges) {
                    const ref = new Graph({ directed: true, weighted: true });
                    for (const [u, v, w, ty] of origEdges) ref.addEdge(u, v, w, ty);
                    const csr = ref.exportCSR();
                    const want = {
                        n: ref.nodeCount,
                        m: ref.edgeCount,
                        offsets: Array.from(csr.offsets),
                        edges: Array.from(csr.edges),
                        weights: csr.weights ? Array.from(csr.weights) : [],
                        types: csr.types ? Array.from(csr.types) : [],
                    };
                    return JSON.stringify(got) === JSON.stringify(want);
                },
            });

            const g = buildSampleDAG();
            const p = tmpPath("dag");
            g.save(p, { fsync: false });
            const loaded = Graph.load(p);
            a.expect(loaded.nodeCount).toBe(g.nodeCount);
            a.expect(loaded.edgeCount).toBe(g.edgeCount);
            a.expect(loaded.dijkstra(0, 3)).toBe(g.dijkstra(0, 3));
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new Graph(x));
            const g = buildSampleDAG();
            verify.hostileArgs(a, (x) => g.dijkstra(x));
            verify.prototypeIntegrity(a, () => {
                const g2 = buildSampleDAG();
                g2.bfs(0);
                g2.dijkstra(0);
                g2.exportCSR();
            });
        });
    });
});

// ============================================================================
// graph CSR namespace
// ============================================================================
m.cls("graph", (c) => {
    c.fn("csrKernels", (t) => {
        t.it("matches Graph methods when given exported CSR", async (a) => {
            const g = buildUndirectedCommunity();
            const csr = g.exportCSR();
            const [pr1, pr2] = await Promise.all([g.pageRank(), graph.pageRank(csr)]);
            a.expect(Array.from(pr1)).toBeAllClose(Array.from(pr2), 1e-12, 1e-12);

            const [c1, c2] = await Promise.all([g.coreNumbers(), graph.coreNumbers(csr)]);
            a.expect(Array.from(c1)).toEqual(Array.from(c2));

            const [t1, t2] = await Promise.all([g.triangles(), graph.triangles(csr)]);
            a.expect(t1.total).toBe(t2.total);

            const [cl1, cl2] = await Promise.all([g.clustering(), graph.clustering(csr)]);
            a.expect(cl1.average).toBeCloseTo(cl2.average, 12);

            const [b1, b2] = await Promise.all([g.betweenness(), graph.betweenness(csr)]);
            a.expect(Array.from(b1)).toBeAllClose(Array.from(b2), 1e-12, 1e-12);

            const [clo1, clo2] = await Promise.all([g.closeness(), graph.closeness(csr)]);
            a.expect(Array.from(clo1)).toBeAllClose(Array.from(clo2), 1e-12, 1e-12);

            const [scc1, scc2] = await Promise.all([g.stronglyConnectedComponents(), graph.stronglyConnectedComponents(csr)]);
            a.expect(scc1.count).toBe(scc2.count);

            const [wcc1, wcc2] = await Promise.all([g.weaklyConnectedComponents(), graph.weaklyConnectedComponents(csr)]);
            a.expect(wcc1.count).toBe(wcc2.count);

            const lv = await graph.louvain(csr, { seed: 3 });
            const q = await graph.modularity(csr, lv.communities);
            a.expect(q).toBeCloseTo(lv.modularity, 9);

            const lp = await graph.labelPropagation(csr, { seed: 3 });
            a.expect(lp.length).toBe(6);

            const dag = buildSampleDAG();
            const dagCsr = dag.exportCSR();
            const tl = await graph.topologicalLevels(dagCsr);
            a.expect(tl.count).toBe(4);
            const mf = await graph.maxFlow(dagCsr, 0, 3);
            a.expect(mf.value).toBeCloseTo(3, 9);

            const bip = new Graph({ directed: false });
            bip.addEdge(0, 2).addEdge(1, 3);
            const bm = await graph.bipartiteMatching(bip.exportCSR());
            a.expect(bm.size).toBe(2);

            const lpred = await graph.linkPrediction(csr, [[0, 1]], { method: "preferentialAttachment" });
            a.expect(lpred[0]).toBe(4);
        });
    });
});

m.run();

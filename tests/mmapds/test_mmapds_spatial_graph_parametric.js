// covers: contract dyna:mmapds.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as DS from "dyna:mmapds";

const t = suite("mmapds-spatial-graph-parametric");
const tr = createTracker("mmapds-spatial-graph");

t.test("CSRGraph and Graph full analytics suite", async (a) => {
    const csr = new DS.CSRGraph({ nodes: 4, edges: [[0, 1, 1], [1, 2, 2], [2, 3, 1], [0, 3, 10]], directed: true });
    a.eq(csr.nodes, 4);
    a.eq(csr.edgeCount, 4);
    a.eq(csr.degree(0), 2);
    a.eq(csr.neighbors(0).length, 2);
    a.eq(csr.weights(0).length, 2);
    a.eq((await csr.bfs(0)).length, 4);
    const dij = await csr.dijkstra(0);
    a.near(dij.dist[3], 4, 1e-12);
    a.eq((await csr.pagerank({ iterations: 20 })).length, 4);
    a.ok((await csr.components()).count >= 1);
    csr.close();

    const g = new DS.Graph({ directed: true, weighted: true });
    for (let i = 0; i < 6; i++) a.eq(g.addNode(), i);
    g.addEdge(0, 1, 2, 1).addEdge(1, 2, 3, 1).addEdge(2, 3, 1, 1).addEdge(0, 2, 10, 2).addEdge(3, 4, 1, 1).addEdge(4, 5, 1, 1);
    a.eq(g.nodeCount, 6);
    a.eq(g.edgeCount, 6);
    a.eq(g.hasEdge(0, 1), true);
    a.eq(g.neighbors(0).length, 2);
    a.eq(g.exportCSR().directed, true);

    a.eq((await g.bfs(0)).length, 6);
    a.eq((await g.dfs(0)).length, 6);
    const spt = await g.shortestPathTree(0);
    a.near(spt.dist[2], 5, 1e-12);
    const sp = await g.shortestPath(0, 3);
    a.near(sp.dist, 6, 1e-12);
    a.eq((await g.topologicalSort()).length, 6);
    a.eq((await g.stronglyConnectedComponents()).count, 6);
    a.eq((await g.weaklyConnectedComponents()).count, 1);
    a.ok((await g.maxFlow(0, 5)).value >= 1);
    a.eq((await g.dominators(0)).length, 6);
    g.close();

    const gu = new DS.Graph({ directed: false, weighted: true });
    for (let i = 0; i < 6; i++) gu.addNode();
    gu.addEdge(0, 1, 1).addEdge(1, 2, 1).addEdge(2, 0, 1).addEdge(2, 3, 1).addEdge(3, 4, 1).addEdge(4, 5, 1).addEdge(5, 3, 1);
    a.eq((await gu.pageRank({ maxIterations: 20 })).length, 6);
    a.ok((await gu.louvain({ seed: 1 })).count >= 1);
    a.eq((await gu.coreNumbers()).length, 6);
    a.eq((await gu.triangles()).total, 2);
    a.ok((await gu.bridges()).length >= 2);
    a.ok((await gu.articulationPoints()).length >= 2);
    gu.close();
    tr.hitN("roundtrip", 30, "CSRGraph/Graph");
});

t.test("Graph#louvain on unweighted graph (bug #31)", async (a) => {
    const guw = new DS.Graph({ directed: false, weighted: false });
    for (let i = 0; i < 6; i++) guw.addNode();
    guw.addEdge(0, 1).addEdge(1, 2).addEdge(2, 0).addEdge(2, 3).addEdge(3, 4).addEdge(4, 5).addEdge(5, 3);
    const res = await guw.louvain({ seed: 1 });
    a.ok(res.count >= 1 && res.communities.length === 6);
    guw.close();
});

t.test("KDTree, BKDTree (f64/i64/ip/latlon), RStarTree, SuffixArray, Trie, PatriciaTrie, Interner, InvertedIndex", async (a) => {
    const kd = new DS.KDTree({ points: [[0, 0], [1, 1], [5, 5], [10, 10]] });
    a.eq(kd.size, 4);
    a.eq(kd.dims, 2);
    a.eq(kd.nearest([0.9, 1.1]), 1);
    a.deep(Array.from(kd.point(2)), [5, 5]);
    a.eq((await kd.knn([0, 0], 2)).indices.length, 2);
    a.eq((await kd.knnMany([0, 0, 10, 10], 1)).indices.length, 2);
    a.eq((await kd.radius([0, 0], 2)).indices.length, 2);
    a.eq((await kd.box([0, 0], [6, 6])).length, 3);
    kd.close();

    const bkdF = new DS.BKDTree({ values: [1.5, 5.5, 10.5, 20.5], type: "f64" });
    a.eq(bkdF.size, 4);
    a.eq(await bkdF.rangeCount(2, 15), 2);
    a.eq((await bkdF.range(2, 15)).length, 2);
    bkdF.close();

    const bkdIp = new DS.BKDTree({ values: ["10.0.0.1", "10.0.1.5", "192.168.1.1"], type: "ip" });
    a.eq((await bkdIp.cidr("10.0.0.0/16")).length, 2);
    bkdIp.close();

    const bkdGeo = new DS.BKDTree({ values: [[37.7749, -122.4194], [34.0522, -118.2437]], type: "latlon" });
    a.eq((await bkdGeo.box(37, 38, -123, -122)).length, 1);
    a.eq((await bkdGeo.distance(37.7749, -122.4194, 5000)).length, 1);
    bkdGeo.close();

    const rt = new DS.RStarTree({ dims: 2 });
    rt.insert([0, 0], [2, 2], 1).insert([5, 5], [7, 7], 2).insert([1, 1], [3, 3], 3);
    a.eq(rt.size, 3);
    a.eq((await rt.search([0.5, 0.5], [1.5, 1.5])).length, 2);
    a.eq((await rt.nearest([6, 6], 1))[0].id, 2);
    a.eq(rt.remove([5, 5], [7, 7], 2), true);
    rt.close();

    const sa = new DS.SuffixArray({ text: "banana$banana" });
    a.eq(sa.length, 13);
    a.eq(sa.count("ana"), 4);
    a.ok(sa.longestRepeat().length >= 6);
    a.eq((await sa.array()).length, 13);
    a.eq((await sa.lcp()).length, 13);
    a.eq((await sa.find("ana")).length, 4);
    a.deep(Array.from(await sa.countMany(["ban", "na"])), [2, 4]);
    sa.close();

    const trie = new DS.Trie();
    trie.insert("car").insert("card").insert("care").insert("dog");
    a.eq(trie.size, 4);
    a.eq(trie.has("card"), true);
    a.eq(trie.hasPrefix("car"), true);
    a.eq(trie.longestPrefix("careful"), "care");
    a.eq((await trie.keysWithPrefix("car")).length, 3);
    a.eq(trie.delete("car"), true);
    trie.close();

    const pt = new DS.PatriciaTrie();
    pt.set("a/b", 1).set("a/b/c", 2).addCIDR("10.0.0.0/8", "net10").addCIDR("10.1.0.0/16", "net10_1");
    a.eq(pt.get("a/b"), 1);
    a.deep(pt.longestPrefix("a/b/c/d"), ["a/b/c", 2]);
    a.eq(pt.matchIP("10.1.2.3"), "net10_1");
    a.eq(pt.matchIP("10.2.2.3"), "net10");
    a.eq((await pt.withPrefix("a/")).length, 2);
    a.eq(pt.deleteCIDR("10.1.0.0/16"), true);
    pt.close();

    const intern = new DS.Interner();
    const id1 = intern.intern("hello");
    a.eq(intern.intern("hello"), id1);
    a.eq(intern.lookup("hello"), id1);
    a.eq(intern.has("hello"), true);
    a.eq(intern.get(id1), "hello");
    const ids = await intern.internMany(["a", "b", "hello"]);
    a.eq(ids[2], id1);
    a.eq((await intern.lookupMany(["a", "missing"]))[1], -1);
    a.eq((await intern.getMany([id1]))[0], "hello");
    intern.close();

    const inv = new DS.InvertedIndex({ k1: 1.2, b: 0.75 });
    a.ok(DS.InvertedIndex.tokenize("Hello World!").length === 2);
    inv.add(1, "quick brown fox").add(2, "lazy brown dog");
    a.eq(inv.size, 2);
    a.eq(inv.has(1), true);
    a.eq(inv.docFreq("brown"), 2);
    a.eq((await inv.search("brown", { mode: "and" })).length, 2);
    a.ok((await inv.suggest("bro", 5)).length >= 1);
    a.eq(inv.remove(2), true);
    inv.close();
    tr.hitN("roundtrip", 34, "spatial/text");

    const rng = makeRng(5601);
    const tRand = new DS.Trie();
    const intRand = new DS.Interner();
    const seen = new Set();
    for (let i = 0; i < sanScale(220, 80); i++) {
        const w = "w" + rng.int(60) + "_" + rng.ascii(3).replace(/[^a-z]/g, "a");
        tRand.insert(w);
        seen.add(w);
        a.eq(tRand.has(w), true);
        a.eq(tRand.size, seen.size);

        const id = intRand.intern(w);
        a.eq(intRand.get(id), w);
        a.eq(intRand.lookup(w), id);
        tr.hitN("random", 2, "Trie/Interner");
    }
    tRand.close();
    intRand.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();

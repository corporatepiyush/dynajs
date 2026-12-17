/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:graph
/** dyna:graph — integer-id graphs (at most 2^26 nodes), edge types 0..31; paths, PageRank, analytics on CSR snapshots.
 *  Persists via serialize()/save()/load() like dyna:structures; option bags are strict (TypeError naming the valid keys). */
declare module "dyna:graph" {
    type PersistSaveOptions = import("dyna:structures").PersistSaveOptions;
    type PersistLoadOptions = import("dyna:structures").PersistLoadOptions;
    type PersistSaveResult = import("dyna:structures").PersistSaveResult;

    /** Adjacency-list graph; traversals run on a CSR snapshot taken at the call (a visitor that mutates the graph is a TypeError).
     *  More than 2^32-1 stored arcs (undirected edge = 2, self loop = 1) is a RangeError; typed edges: see GraphTypeMask, GraphCSRExport. */
    class Graph {
        /** `directed` and `weighted` are fixed at construction. */
        constructor(opts?: { directed?: boolean; weighted?: boolean });
        /** Rebuilds a graph from its record; a typed record (any nonzero edge type) is rejected as truncated by older builds. */
        static deserialize(bytes: SerializedBytes): Graph;
        /** Reads a file written by save(); options and errors: dyna:structures FILES notes. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): Graph;
        /** Edge i is src[i] -> dst[i], added in index order (equals that addEdge sequence); all arrays the same length (TypeError).
         *  nodeCount = max(opts.nodes, largest id + 1); id outside [0, 2^26), non-finite weight or type > 31: RangeError, builds nothing. */
        static fromEdges(src: Int32Array, dst: Int32Array, opts?: GraphFromEdgesOptions): Graph;
        /** Returns the new id; RangeError past 2^26 nodes. */
        addNode(): number;
        /** Both directions when undirected; nodes grow on demand up to 2^26 (RangeError); `w` only on a weighted graph, else 1.0.
         *  `type`: integer 0..31, default 0 (RangeError outside, TypeError for a non-number); parallel edges may differ in type. */
        addEdge(u: number, v: number, w?: number, type?: number): this;
        /** Targets of u's outgoing edges. */
        neighbors(u: number): number[];
        /** Writes u's out-neighbors into `out`, returns the degree; RangeError (nothing written) when `out` is too short. Never allocates. */
        neighborsInto(u: number, out: Int32Array): number;
        /** Reverse graph in O(n + m): directed u -> v becomes v -> u preserving weights/types; undirected copies edges. */
        transpose(): Graph;
        /** Sources of edges pointing into u (same as neighbors(u) on an undirected graph). */
        inNeighbors(u: number): number[];
        /** Writes u's in-neighbors into `out`, returns the in-degree; RangeError (nothing written) when `out` is too short. */
        inNeighborsInto(u: number, out: Int32Array): number;
        /** Per-node in-degree and out-degree arrays in O(n + m). */
        degrees(): { in: Int32Array; out: Int32Array };
        /** Induced subgraph on `nodes`; `types` filters edges, `relabel: true` compacts distinct nodes to 0..k-1. */
        subgraph(nodes: ArrayLike<number>, opts?: { types?: GraphTypeMask; relabel?: boolean }): Graph;
        /** SCC condensation DAG (topologically ordered 0..k-1), component id per node, and node count per component. */
        condensation(): { dag: Graph; componentOf: Int32Array; sizes: Int32Array };
        /** Lengauer-Tarjan immediate dominator idom[v] from `entry`; -1 for `entry` and unreachable nodes. */
        dominators(entry: number): Int32Array;
        /** Bridges on the undirected view as packed [u0, v0, u1, v1, ...] pairs (u < v); iterative Tarjan O(n + m). */
        bridges(): Int32Array;
        /** Articulation points (cut vertices) on the undirected view in ascending order; iterative Tarjan O(n + m). */
        articulationPoints(): Int32Array;
        /** One directed or undirected cycle as a node sequence, or empty Int32Array if acyclic; O(n + m). */
        findCycle(opts?: { types?: GraphTypeMask }): Int32Array;
        /** Simple vertex cycles via bounded Johnson's algorithm; `maxLen` caps cycle length, `limit` caps count. */
        simpleCycles(opts?: { maxLen?: number; limit?: number; types?: GraphTypeMask }): number[][];
        /** Up to `k` shortest loopless paths from `src` to `dst` via Yen's algorithm; negative weights throw RangeError. */
        kShortestPaths(src: number, dst: number, k: number, opts?: { types?: GraphTypeMask }): { dist: number; path: number[] }[];
        /** Multi-source bitset BFS returning distinct reachable node ids within `maxHops`; `reverse` follows incoming arcs. */
        reachable(sources: number | ArrayLike<number>, opts?: { types?: GraphTypeMask; maxHops?: number; reverse?: boolean }): Int32Array;
        /** Multi-round C17 SpMV feature propagation over double-buffered Float64Arrays; strict options.
         *  `min`/`max` propagate NaN from any neighbor consistently; isolated nodes retain their current value. */
        propagate(features: Float64Array, opts: {
            op: "sum" | "mean" | "min" | "max";
            steps: number;
            damping?: number;
            normalize?: "none" | "row" | "sym";
            types?: GraphTypeMask;
            reverse?: boolean;
        }): Float64Array;
        /** Worklist-based C17 lattice dataflow fixpoint solver over Uint32Array node values; strict options. */
        fixpoint(bits: Uint32Array, opts: {
            op: "or" | "and" | "min" | "max";
            reverse?: boolean;
            types?: GraphTypeMask;
            maxRounds?: number;
        }): { values: Uint32Array; rounds: number; converged: boolean };
        /** The adjacency as CSR in fresh arrays, usable as a GraphCSR by the `graph` functions. */
        exportCSR(): GraphCSRExport;
        /** False if `u` is out of range or no such edge exists. */
        hasEdge(u: number, v: number): boolean;
        /** The number of nodes. */
        readonly nodeCount: number;
        /** The number of `addEdge` calls (an undirected edge is one call). */
        readonly edgeCount: number;
        /** Node ids in breadth-first order from `src`. */
        bfs(src: number): number[];
        /** Node ids in depth-first order from `src`. */
        dfs(src: number): number[];
        /** BFS order over the arcs `types` admits (bfs(src) on the graph with the other arcs removed); src is always visited. */
        bfs(src: number, opts: { types: GraphTypeMask }): number[];
        /** DFS order over the admitted arcs, as dfs(src) on the filtered graph. */
        dfs(src: number, opts: { types: GraphTypeMask }): number[];
        /** Calls visit(node) in BFS order until it returns true; returns the count visited; no per-node allocation; `types` filters arcs. */
        bfs(src: number, opts: { visit: (node: number) => boolean | void; types?: GraphTypeMask }): number;
        /** Visitor form of dfs (smaller ids first); same contract as the bfs visitor. */
        dfs(src: number, opts: { visit: (node: number) => boolean | void; types?: GraphTypeMask }): number;
        /** Shortest distances; a single distance to dst when given. */
        dijkstra(src: number): number[];
        dijkstra(src: number, dst: number): number;
        /** Shortest distances from `src`; negative edge weights are allowed. */
        bellmanFord(src: number): number[];
        /** Node ids in topological order; a cycle throws RangeError. */
        topologicalSort(): number[];
        /** Visitor form: visits in topological order with early exit; a cycle still throws RangeError. */
        topologicalSort(opts: { visit: (node: number) => boolean | void }): number;
        /** Component id per node (weak components on a directed graph). */
        connectedComponents(): number[];
        /** All-pairs distance matrix; refused for n > 1024. */
        floydWarshall(): number[][];
        /** Minimum spanning forest. */
        mst(): { weight: number; edges: [number, number, number][] };
        /** A* search; closed nodes reopen on a shorter path, so an inconsistent heuristic stays optimal within a push budget of 64*n+1024 (RangeError beyond). */
        aStar(src: number, dst: number, heuristic: (node: number) => number): { dist: number; path: number[] };
        /** Dijkstra to `dst` along shortestPathTree's preds: dist Infinity + [] when unreachable, [src] at 0 for src === dst.
         *  Parallel edges count at their lightest; negative weight: RangeError; `types` limits arcs (mask 0 leaves only src). */
        shortestPath(src: number, dst: number, opts?: { types?: GraphTypeMask }): { dist: number; path: number[] };
        /** k-hop neighbourhood over admitted arcs: `nodes` in BFS order from src, `dist[i]` hops (0..k). k: integer >= 0
         *  (RangeError otherwise, TypeError for a non-number); src out of range: RangeError. */
        neighborhood(src: number, k: number, opts?: { types?: GraphTypeMask }): { nodes: Int32Array; dist: Int32Array };
        /** Distinct nodes (ascending) reached from `sources` by walks of exactly hops.length arcs, arc i's type admitted by hops[i]; nodes may repeat.
         *  Empty hops returns the distinct sources; O(hops.length * (n + m)); source out of range or > 1024 hops: RangeError. */
        pathEndpoints(sources: number | ArrayLike<number>, hops: ArrayLike<GraphTypeMask>): Int32Array;
        /** Writes each pathEndpoints walk; returns the TOTAL walk count. Order: sources as listed (repeats repeat), then depth-first by arc
         *  insertion, parallel matching arcs as separate rows. Detached, out-of-bounds or immutable view: TypeError; > 10^9 arc steps: RangeError. */
        pathsInto(sources: number | ArrayLike<number>, hops: ArrayLike<GraphTypeMask>, outNodes: GraphWalkRows, outTypes?: GraphWalkTypes): number;
        /** Dijkstra tree: dist[v] (Infinity unreachable), pred[v] = node before v on the first-settled path (-1 for src/unreachable;
         *  ties: first relaxed). Distances equal networkx.single_source_dijkstra; a negative weight is a RangeError. */
        shortestPathTree(src: number): { dist: Float64Array; pred: Int32Array };
        /** DAG longest path (networkx.dag_longest_path): unweighted = 1, parallel at heaviest, restart when the incoming sum < 0 (dist >= 0).
         *  Ties: smallest pred, then end node; empty graph: 0 and []; cycle/self loop: RangeError; undirected: TypeError. O(n + m). */
        criticalPath(): { length: number; path: number[]; dist: Float64Array };
        /** Pull power iteration (networkx.pagerank): dangling and teleport follow personalization; weights used (negative rejects), parallel add.
         *  Rejects RangeError "no convergence within N iterations" at maxIterations; threading: see the `graph` namespace. */
        pageRank(opts?: GraphPageRankOptions): Promise<Float64Array>;
        /** One pageRank per topic in one arc sweep; resolves topics.length * nodeCount entries, result[t * nodeCount + v]; [] gives []; rows equal solo runs.
         *  Inputs read at the call; (n + m) * 16 * topics >= 2^16 runs off the JS thread; RangeError: > 65536 topics, topics * nodes > 2^27, weight < 0. */
        topicPageRank(topics: GraphTopic[], opts?: GraphTopicPageRankOptions): Promise<Float64Array>;
        /** Async label propagation on the undirected view (weighted votes), seeded shuffle and tie-breaks; stops at stable labels or
         *  maxRounds (default 100). Labels compacted to 0..k-1 by first appearance. */
        labelPropagation(opts?: GraphLabelPropagationOptions): Promise<Int32Array>;
        /** Louvain (networkx.louvain_communities: a level stops when gain <= threshold) on the undirected view; directed uses w(u,v) + w(v,u).
         *  Defaults resolution 1, threshold 1e-7, seed 0 (deterministic per seed); `modularity` is of `communities` on the input graph. */
        louvain(opts?: GraphLouvainOptions): Promise<GraphLouvainResult>;
        /** Newman Q: undirected sum_c L_c/m - res*(d_c/2m)^2, directed sum_c L_c/m - res*out_c*in_c/m^2; communities 0..n-1, one per node.
         *  A self loop counts once in m and twice in a degree, parallel edges add; an edgeless graph scores 0. */
        modularity(communities: ArrayLike<number>, opts?: { resolution?: number }): Promise<number>;
        /** k-core number per node (Batagelj-Zaversnik, O(n + m)) on the undirected simple view: self loops and parallel edges ignored. */
        coreNumbers(): Promise<Int32Array>;
        /** Triangles per node and in total on the undirected simple view (degree-ordered orientation, galloping intersections, multi-threaded). */
        triangles(): Promise<{ total: number; perVertex: Float64Array }>;
        /** Local clustering, its mean (networkx.average_clustering, 0 when empty) and transitivity (3 * triangles / triples); undirected simple view. */
        clustering(): Promise<{ local: Float64Array; average: number; transitivity: number }>;
        /** Brandes betweenness (networkx.betweenness_centrality, normalization included); self loops removed, parallel merged at min weight.
         *  Sources run on all cores, bit-identical for any thread count; options: GraphBetweennessOptions. */
        betweenness(opts?: GraphBetweennessOptions): Promise<Float64Array>;
        /** Closeness from distances TO each node (incoming when directed), Wasserman-Faust by default (networkx.closeness_centrality).
         *  `weighted` as for betweenness (weights >= 0); one BFS/Dijkstra per node, multi-threaded. */
        closeness(opts?: GraphClosenessOptions): Promise<Float64Array>;
        /** Iterative Tarjan; ids are a reverse topological order of the condensation (sinks first); undirected = connected components. */
        stronglyConnectedComponents(): Promise<GraphComponents>;
        /** Union-find; ids numbered by each component's smallest node (connectedComponents' numbering). */
        weaklyConnectedComponents(): Promise<GraphComponents>;
        /** DAG generation per node: 0 for sources, else 1 + max predecessor level (networkx.topological_generations); `count` = levels.
         *  A cycle rejects with RangeError, an undirected graph with TypeError. */
        topologicalLevels(): Promise<GraphComponents>;
        /** Dinic max flow; capacity = weight (1 unweighted, negative rejects), undirected edges carry either way, parallel add.
         *  `flows` per arc in exportCSR order; `sourceSide` marks the source side of a minimum cut. */
        maxFlow(source: number, sink: number): Promise<GraphMaxFlowResult>;
        /** Hopcroft-Karp on the undirected simple view; sides from `left` (truthy = left) or a BFS 2-colouring; mate[v] partner or -1.
         *  A non-bipartite graph (under `left`) rejects with RangeError. */
        bipartiteMatching(opts?: { left?: ArrayLike<number | boolean> }): Promise<{ size: number; mate: Int32Array }>;
        /** Scores for pairs ([[u, v], ...] or flat [u0, v0, ...]) on the undirected simple view, networkx definitions; common neighbours
         *  exclude u and v. Methods: GraphLinkMethod. */
        linkPrediction(pairs: ArrayLike<number> | [number, number][], opts?: { method?: GraphLinkMethod }): Promise<Float64Array>;
        /** Compact type-tagged record, delta-varint adjacency; all-type-0 graphs write the untyped record, else one type byte per arc. */
        serialize(): Uint8Array;
        /** Writes atomically; see the dyna:structures FILES notes. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Edge-type set: bit t (mask & (1 << t)) admits type t; 0 none, -1 / 0xFFFFFFFF all. Integer in [-2^31, 2^32-1] taken
     *  modulo 2^32 (RangeError otherwise, TypeError for a non-number); without `types` every arc is followed. */
    type GraphTypeMask = number;
    /** Graph.fromEdges options; `weights` needs `weighted: true`, `types` holds ids 0..31; directed/weighted must be booleans. */
    interface GraphFromEdgesOptions {
        directed?: boolean;
        weighted?: boolean;
        weights?: Float64Array;
        types?: Uint8Array;
        /** Minimum nodeCount. */
        nodes?: number;
    }
    /** Graph#exportCSR: edges[offsets[u] .. offsets[u+1]] are u's targets in insertion order (undirected edge under both ends, self loop once).
     *  `weights` only on weighted graphs, `types` only once a nonzero edge type exists; both aligned with `edges`. */
    interface GraphCSRExport {
        offsets: Int32Array;
        edges: Int32Array;
        weights?: Float64Array;
        types?: Uint8Array;
        directed: boolean;
    }
    /** pathsInto rows of hops.length + 1 node ids; length a multiple of that, else TypeError. Past rows = length / (hops.length + 1)
     *  walks are only counted; unwritten slots stay untouched. */
    type GraphWalkRows = Int32Array;
    /** pathsInto arc types, hops.length per row: exactly rows * hops.length entries and not sharing memory with the rows (TypeError).
     *  Both views are read after sources and hops. */
    type GraphWalkTypes = Uint8Array;
    /** Options of Graph#pageRank / graph.pageRank. */
    interface GraphPageRankOptions {
        /** Probability of following an edge, in [0, 1]; default 0.85. */
        damping?: number;
        /** Stop when the L1 change of an iteration is below n * tolerance; default 1e-6. */
        tolerance?: number;
        /** Iteration cap, >= 1; default 100. */
        maxIterations?: number;
        /** Teleport (and dangling) distribution, one non-negative entry per node, normalized internally; personalized PageRank. */
        personalization?: Float64Array | number[];
    }
    /** topicPageRank topic: seed nodes, or seeds with one weight each (repeats add up). RangeError: no seed, seed out of range, weight negative,
     *  non-finite or summing to 0; TypeError: neither form or an unknown key. */
    type GraphTopic = ArrayLike<number> | { seeds: ArrayLike<number>; weights?: Float64Array | number[] };
    /** Per topic: start 1/n, x' = damping * (pull + dangling * p) + (1 - damping) * p, p = normalized seeds; dangling = no admitted out-weight.
     *  Arc weight = edge weight (1 unweighted) * typeWeights[type]; weight 0 drops the arc (typeWeights[t] = 0 equals clearing bit t). */
    interface GraphTopicPageRankOptions {
        /** Probability of following an arc, in [0, 1]; default 0.85. */
        damping?: number;
        /** Stop a topic when its L1 change is below n * tolerance; default 1e-6. */
        tolerance?: number;
        /** Iteration cap per topic, >= 1, default 100; reject RangeError "topic T: no convergence within N iterations". */
        maxIterations?: number;
        /** Edge types the walk may follow (default all). */
        types?: GraphTypeMask;
        /** 32 multipliers, one per edge type, applied to every arc's weight; negative or non-finite: RangeError. */
        typeWeights?: Float64Array | number[];
    }

    /** Options of Graph#labelPropagation / graph.labelPropagation. */
    interface GraphLabelPropagationOptions {
        seed?: number;
        /** Default 100. */
        maxRounds?: number;
    }
    /** Options of Graph#louvain / graph.louvain; defaults resolution 1, threshold 1e-7, seed 0. */
    interface GraphLouvainOptions {
        resolution?: number;
        threshold?: number;
        seed?: number;
    }
    /** Louvain result: community id per node, their count, the partition's modularity and the number of levels. */
    interface GraphLouvainResult {
        communities: Int32Array;
        count: number;
        modularity: number;
        levels: number;
    }
    /** Options of Graph#closeness / graph.closeness. */
    interface GraphClosenessOptions {
        /** Wasserman-Faust scaling; default true. */
        wfImproved?: boolean;
        /** As GraphBetweennessOptions.weighted (weights >= 0). */
        weighted?: boolean;
    }
    /** Per-node labels and the number of distinct labels. */
    interface GraphComponents {
        count: number;
        labels: Int32Array;
    }
    /** Max-flow value, per-arc flows and the minimum cut's source side (1 = source side). */
    interface GraphMaxFlowResult {
        value: number;
        flows: Float64Array;
        sourceSide: Uint8Array;
    }
    /** Options of Graph#betweenness / graph.betweenness. */
    interface GraphBetweennessOptions {
        /** Divide by the number of pairs (default true), as networkx does. */
        normalized?: boolean;
        /** Count the path endpoints too (default false). */
        endpoints?: boolean;
        /** Estimate from k distinct sources (1..n) drawn with `seed`; k < n rescales like networkx's k=. */
        samples?: number;
        /** Seed of the source sample; default 0. */
        seed?: number;
        /** The exact distinct source nodes to accumulate from (instead of `samples`). */
        sources?: ArrayLike<number>;
        /** Shortest paths by edge weight; defaults to whether the graph has weights, and then every weight must be > 0. */
        weighted?: boolean;
    }
    /** Link-prediction score (networkx): jaccard (default) |N(u)&N(v)| / |N(u)|N(v)|, adamicAdar sum 1/ln deg(w), resourceAllocation
     *  sum 1/deg(w), commonNeighbors, preferentialAttachment deg(u)*deg(v). */
    type GraphLinkMethod = "jaccard" | "adamicAdar" | "resourceAllocation" | "commonNeighbors" | "preferentialAttachment";
    /** CSR graph: u's out-arcs are edges[offsets[u] .. offsets[u+1]]; n + 1 non-decreasing offsets from 0 to edges.length, targets < n,
     *  at most 2^26 nodes, finite weights. directed defaults to true: pass false when undirected edges are stored under both ends. */
    interface GraphCSR {
        offsets: Int32Array | Uint32Array;
        edges: Int32Array | Uint32Array;
        weights?: Float64Array | number[];
        directed?: boolean;
    }

    /** CSR analytics, kernels of the same-named Graph methods; fresh result arrays indexed by node id; args validated and snapshotted at the call.
     *  Bad args REJECT; ~64K+ node+edge visits run on a per-call thread (multi-core, bit-identical); shutdown rejects InternalError "interrupted". */
    namespace graph {
        function pageRank(csr: GraphCSR, opts?: GraphPageRankOptions): Promise<Float64Array>;
        function labelPropagation(csr: GraphCSR, opts?: GraphLabelPropagationOptions): Promise<Int32Array>;
        function louvain(csr: GraphCSR, opts?: GraphLouvainOptions): Promise<GraphLouvainResult>;
        function modularity(csr: GraphCSR, communities: ArrayLike<number>, opts?: { resolution?: number }): Promise<number>;
        function coreNumbers(csr: GraphCSR): Promise<Int32Array>;
        function triangles(csr: GraphCSR): Promise<{ total: number; perVertex: Float64Array }>;
        function clustering(csr: GraphCSR): Promise<{ local: Float64Array; average: number; transitivity: number }>;
        function betweenness(csr: GraphCSR, opts?: GraphBetweennessOptions): Promise<Float64Array>;
        function closeness(csr: GraphCSR, opts?: GraphClosenessOptions): Promise<Float64Array>;
        function stronglyConnectedComponents(csr: GraphCSR): Promise<GraphComponents>;
        function weaklyConnectedComponents(csr: GraphCSR): Promise<GraphComponents>;
        /** A `directed: false` CSR rejects with TypeError. */
        function topologicalLevels(csr: GraphCSR): Promise<GraphComponents>;
        /** `flows` follows the order of `csr.edges`. */
        function maxFlow(csr: GraphCSR, source: number, sink: number): Promise<GraphMaxFlowResult>;
        function bipartiteMatching(csr: GraphCSR, opts?: { left?: ArrayLike<number | boolean> }): Promise<{ size: number; mate: Int32Array }>;
        function linkPrediction(csr: GraphCSR, pairs: ArrayLike<number> | [number, number][], opts?: { method?: GraphLinkMethod }): Promise<Float64Array>;
    }
}

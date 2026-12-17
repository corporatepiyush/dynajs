// tests/types/graph: compile-time contract of src/modules/graph/graph.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Graph, graph, GraphCSR, GraphCSRExport, GraphLouvainResult, GraphComponents, GraphLinkMethod } from "dyna:graph";

const g = Graph.fromEdges(new Int32Array([0, 1]), new Int32Array([1, 2]), { directed: true, nodes: 4 });
const csr: GraphCSRExport = g.exportCSR();
const asInput: GraphCSR = csr;
const n: number = g.pathsInto(0, [-1], new Int32Array(4), new Uint8Array(2));
async function run(): Promise<void> {
    const l: GraphLouvainResult = await g.louvain({ seed: 1 });
    const c: GraphComponents = await graph.stronglyConnectedComponents(asInput);
    const f = await graph.maxFlow(asInput, 0, 2);
    f.sourceSide.fill(0);
    void l.modularity; void c.labels;
}
const m: GraphLinkMethod = "adamicAdar";
// @ts-expect-error not a link-prediction method
const badM: GraphLinkMethod = "katz";
// @ts-expect-error fromEdges options are strict
Graph.fromEdges(new Int32Array(0), new Int32Array(0), { nodez: 1 });
// @ts-expect-error pathsInto rows are an Int32Array
g.pathsInto(0, [1], new Float64Array(2));
void n; void run; void m; void badM;

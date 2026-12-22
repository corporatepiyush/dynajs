// covers: contract dyna:docdb.* -- Compositional pipelines, index matrix, concurrency, worst-case boundaries
import { suite, deepEqual } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { throwingCoercer, hostileProxy, returnsOrThrowsError } from "../lib/worstcase.js";
import * as rawDocdb from "dyna:docdb";
import { getModes, docdbForMode } from "./mode_helper.js";
import * as F from "dyna:file";
void rawDocdb;

const t = suite("docdb-pipelines-parametric-worst-case");
const tr = createTracker("docdb-pipelines");
let tmpDir = null;
function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-docdb-pipe-");
    return tmpDir;
}
t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

function buildDataset(seed, nOrders, nCustomers, nProducts) {
    const rng = makeRng(seed);
    const regions = ["us-east", "us-west", "eu-central", "ap-south"];
    const statuses = ["new", "paid", "shipped", "refunded", "cancelled"];
    const tiers = ["free", "pro", "enterprise"];
    const tagsPool = ["vip", "rush", "gift", "fragile", "bulk", "promo", "intl", "sub"];
    const cats = ["compute", "storage", "network", "ai", "security"];

    const products = [];
    for (let i = 0; i < nProducts; i++) {
        products.push({
            _id: `sku_${i}`,
            sku: `SKU-${String(i).padStart(3, "0")}`,
            category: cats[i % cats.length],
            cost: 10 + (i % 45),
            marginPct: 15 + (i % 40),
            text: `${cats[i % cats.length]} cloud engine module alpha_${i % 7} fast index`,
            vec: [Math.cos(i * 0.13), Math.sin(i * 0.13), ((i % 5) - 2) * 0.25, 0.5],
        });
    }

    const customers = [];
    for (let i = 0; i < nCustomers; i++) {
        customers.push({
            _id: `c_${i}`,
            email: `user_${i}@example.test`,
            region: regions[i % regions.length],
            tier: tiers[i % tiers.length],
            parent: i > 0 ? `c_${Math.floor((i - 1) / 3)}` : null,
            active: (i % 7) !== 0,
            createdAt: new Date(1700000000000 + i * 86400000),
        });
    }

    const orders = [];
    for (let i = 0; i < nOrders; i++) {
        const nItems = 1 + rng.int(4);
        const items = [];
        let total = 0;
        for (let k = 0; k < nItems; k++) {
            const pIdx = rng.int(nProducts);
            const qty = 1 + rng.int(5);
            const price = 15 + (pIdx % 45) + rng.int(40);
            total += qty * price;
            items.push({ sku: products[pIdx].sku, qty, price, discount: rng.int(3) * 5 });
        }
        const nTags = rng.int(4);
        const tags = [];
        for (let k = 0; k < nTags; k++) tags.push(tagsPool[rng.int(tagsPool.length)]);
        const doc = {
            _id: `o_${String(i).padStart(5, "0")}`,
            seq: i,
            customer: `c_${rng.int(nCustomers)}`,
            region: regions[rng.int(regions.length)],
            status: statuses[rng.int(statuses.length)],
            total,
            priority: rng.int(10) - 3,
            tags,
            items,
            meta: { source: i % 2 === 0 ? "web" : "api", retries: rng.int(4) },
        };
        if (i % 13 === 0) doc.coupon = `CPN-${i % 5}`;
        if (i % 19 === 0) doc.note = null;
        if (i % 29 === 0) doc.priority = -0.0;
        if (i % 37 === 0) doc.extra = new Uint8Array([i & 255, (i >> 8) & 255, 7]);
        orders.push(doc);
    }
    return { products, customers, orders };
}

for (const mode of getModes()) {
t.test(`[${mode}] index equivalence matrix: 0 vs single vs compound vs multikey vs sparse vs partial vs sort+skip+limit`, (a) => {
    const { mod, cleanup } = docdbForMode(mode);
    const { Database, ObjectId } = mod;
    try {
    const N = sanScale(480, 180);
    const { orders } = buildDataset(0x7011, N, 40, 24);

    // Mixed-type adversarial documents appended to test cross-type ordering & bounds across all index plans
    const mixed = [
        { _id: "mix_null", seq: N + 1, customer: "c_0", region: null, status: "new", total: null, priority: null, tags: [], items: [] },
        { _id: "mix_missing", seq: N + 2, customer: "c_0", status: "new", total: 0, tags: ["vip", null], items: [{ sku: "SKU-000", qty: 1, price: 0 }] },
        { _id: "mix_nan", seq: N + 3, customer: "c_1", region: "us-east", status: "paid", total: NaN, priority: NaN, tags: ["rush"], items: [] },
        { _id: "mix_inf", seq: N + 4, customer: "c_1", region: "us-east", status: "paid", total: Infinity, priority: -Infinity, tags: ["vip", "rush"], items: [] },
        { _id: "mix_big", seq: N + 5, customer: "c_2", region: "eu-central", status: "shipped", total: 9007199254740993n, priority: -0.0, tags: ["bulk"], items: [] },
        { _id: "mix_str", seq: N + 6, customer: "c_2", region: "eu-central", status: "shipped", total: "500", priority: true, tags: ["vip"], items: [] },
        { _id: "mix_date", seq: N + 7, customer: "c_3", region: "ap-south", status: "new", total: new Date(1700000000000), priority: false, tags: [], items: [] },
        { _id: "mix_oid", seq: N + 8, customer: "c_3", region: "ap-south", status: "new", total: new ObjectId("000000000000000000000001"), priority: 0, tags: ["gift"], items: [] },
    ];
    const allDocs = orders.concat(mixed);

    const queries = [
        { q: { region: "us-east", status: "paid" }, opts: { sort: { total: -1, _id: 1 }, limit: 25 } },
        { q: { region: "us-east", status: { $in: ["paid", "shipped"] }, total: { $gte: 200, $lte: 900 } }, opts: { sort: { total: 1, _id: 1 }, skip: 3, limit: 15 } },
        { q: { $or: [{ region: "eu-central", total: { $gt: 600 } }, { tags: "vip", priority: { $lte: 0 } }] }, opts: { sort: { _id: 1 } } },
        { q: { $nor: [{ status: "cancelled" }, { status: "refunded" }], total: { $gte: 100 } }, opts: { sort: { seq: -1 }, limit: 30 } },
        { q: { tags: { $all: ["vip", "rush"] } }, opts: { sort: { _id: 1 } } },
        { q: { tags: { $size: 2 }, "meta.source": "api" }, opts: { sort: { _id: 1 } } },
        { q: { items: { $elemMatch: { qty: { $gte: 4 }, price: { $gte: 50 } } } }, opts: { sort: { _id: 1 } } },
        { q: { "items.sku": { $in: ["SKU-000", "SKU-005", "SKU-010"] }, status: "shipped" }, opts: { sort: { total: -1, _id: 1 }, limit: 20 } },
        { q: { coupon: { $exists: true } }, opts: { sort: { _id: 1 } } },
        { q: { coupon: null }, opts: { sort: { _id: 1 }, limit: 40 } },
        { q: { region: null }, opts: { sort: { _id: 1 } } },
        { q: { total: { $type: "number", $gt: 0 } }, opts: { sort: { total: 1, _id: 1 }, skip: 5, limit: 20 } },
        { q: { seq: { $mod: [7, 3] }, priority: { $not: { $lt: 0 } } }, opts: { sort: { _id: 1 } } },
        { q: { customer: /^c_1[0-9]?$/, status: { $ne: "cancelled" } }, opts: { sort: { _id: 1 } } },
        { q: { status: "paid", total: { $gte: 300 } }, opts: { sort: { total: -1, _id: 1 }, skip: 2, limit: 10 } },
        { q: { priority: 0 }, opts: { sort: { _id: 1 } } },
    ];

    const indexProfiles = [
        { name: "none", specs: [] },
        { name: "single", specs: [[{ region: 1 }], [{ status: 1 }], [{ total: 1 }], [{ priority: 1 }]] },
        { name: "compound_desc", specs: [[{ region: 1, status: 1, total: -1 }], [{ status: 1, total: -1, _id: 1 }], [{ seq: -1 }]] },
        { name: "multikey_sparse_partial", specs: [
            [{ tags: 1 }],
            [{ "items.sku": 1, status: 1 }],
            [{ coupon: 1 }, { sparse: true }],
            [{ total: -1 }, { partialFilterExpression: { status: "paid", total: { $gte: 200 } } }],
            [{ "meta.source": 1, "meta.retries": -1 }],
        ] },
        { name: "all_combined", specs: [
            [{ region: 1, status: 1, total: -1 }],
            [{ tags: 1 }],
            [{ "items.sku": 1 }],
            [{ coupon: 1 }, { sparse: true }],
            [{ total: 1 }, { partialFilterExpression: { status: "paid" } }],
            [{ priority: 1 }],
            [{ seq: 1 }, { unique: true, sparse: true }],
        ] },
    ];

    const baseline = [];
    for (const prof of indexProfiles) {
        const db = new Database({ name: `mat_${prof.name}` });
        const c = db.createCollection("orders");
        c.insertMany(allDocs);
        for (const [k, o] of prof.specs) c.createIndex(k, o);

        for (let qi = 0; qi < queries.length; qi++) {
            const { q, opts } = queries[qi];
            const ids = c.find(q, { ...opts, projection: { _id: 1 } }).map((d) => d._id);
            const cnt = c.countDocuments(q);
            const dist = c.distinct("status", q).sort();
            const first = c.findOne(q, { sort: opts.sort, projection: { _id: 1 } });
            if (prof.name === "none") {
                baseline.push({ ids, cnt, dist, firstId: first ? first._id : null });
            } else {
                const ref = baseline[qi];
                a.ok(deepEqual(ids, ref.ids), `[${prof.name}] q#${qi} ids mismatch: got=${ids.length} want=${ref.ids.length}`);
                a.eq(cnt, ref.cnt, `[${prof.name}] q#${qi} count mismatch`);
                a.ok(deepEqual(dist, ref.dist), `[${prof.name}] q#${qi} distinct mismatch`);
                a.eq(first ? first._id : null, ref.firstId, `[${prof.name}] q#${qi} findOne mismatch`);
            }
            tr.hit("matrix", `${prof.name}.q${qi}`);
        }
        db.close();
    }
    } finally { cleanup(); }
});

t.test(`[${mode}] compositional multi-stage aggregation pipelines: revenue, facet/bucket, graphLookup, hybrid search + live invalidation`, async (a) => {
    const { mod, cleanup } = docdbForMode(mode);
    const { Database } = mod;
    try {
    const N = sanScale(400, 140);
    const { products, customers, orders } = buildDataset(0x9001, N, 36, 20);

    // Run every compositional pipeline on BOTH unindexed and heavily indexed databases and compare against JS oracle
    const runAllPipelines = async (withIndexes) => {
        const db = new Database({ name: withIndexes ? "pipe_idx" : "pipe_raw" });
        const prodC = db.createCollection("products");
        const custC = db.createCollection("customers");
        const ordC = db.createCollection("orders");
        prodC.insertMany(products);
        custC.insertMany(customers);
        ordC.insertMany(orders);
        if (withIndexes) {
            custC.createIndex({ email: 1 }, { unique: true });
            custC.createIndex({ region: 1, tier: 1 });
            prodC.createIndex({ sku: 1 }, { unique: true });
            ordC.createIndex({ status: 1, region: 1, total: -1 });
            ordC.createIndex({ customer: 1 });
            ordC.createIndex({ "items.sku": 1 });
            ordC.createIndex({ tags: 1 });
        }

        // Pipeline 1: $match -> $unwind -> $addFields -> $lookup -> $group -> $match -> $sort -> $project -> $skip/$limit
        const p1 = await ordC.aggregate([
            { $match: { status: { $in: ["paid", "shipped"] }, total: { $gte: 100 } } },
            { $unwind: "$items" },
            { $addFields: { lineRev: { $multiply: ["$items.qty", "$items.price"] }, skuKey: "$items.sku" } },
            { $lookup: { from: "products", localField: "skuKey", foreignField: "sku", as: "prod" } },
            { $unwind: { path: "$prod", preserveNullAndEmptyArrays: true } },
            {
                $group: {
                    _id: { cat: "$prod.category", region: "$region" },
                    revenue: { $sum: "$lineRev" },
                    units: { $sum: "$items.qty" },
                    avgPrice: { $avg: "$items.price" },
                    minPrice: { $min: "$items.price" },
                    maxPrice: { $max: "$items.price" },
                    lineCount: { $count: {} },
                    skus: { $addToSet: "$skuKey" },
                },
            },
            { $match: { revenue: { $gt: 0 } } },
            { $project: { revenue: 1, units: 1, lineCount: 1, minPrice: 1, maxPrice: 1, nSkus: { $size: "$skus" }, avgRound: { $round: ["$avgPrice", 2] } } },
            { $sort: { revenue: -1, "_id.cat": 1, "_id.region": 1 } },
            { $skip: 1 },
            { $limit: 12 },
        ]);

        // Pipeline 2: Multi-branch $facet + $bucket + $bucketAuto + $sortByCount + $group
        const p2 = await ordC.aggregate([
            { $match: { status: { $ne: "cancelled" } } },
            {
                $facet: {
                    byRegion: [
                        { $group: { _id: "$region", orders: { $sum: 1 }, sumTotal: { $sum: "$total" }, sd: { $stdDevPop: "$total" } } },
                        { $sort: { _id: 1 } },
                    ],
                    priceBuckets: [
                        { $bucket: { groupBy: "$total", boundaries: [0, 200, 500, 1000, 5000], default: "other", output: { cnt: { $sum: 1 }, max: { $max: "$total" } } } },
                    ],
                    topTags: [
                        { $unwind: "$tags" },
                        { $sortByCount: "$tags" },
                        { $limit: 5 },
                    ],
                    custJoin: [
                        { $group: { _id: "$customer", spent: { $sum: "$total" } } },
                        { $lookup: { from: "customers", localField: "_id", foreignField: "_id", as: "cust" } },
                        { $unwind: "$cust" },
                        { $group: { _id: "$cust.tier", totalSpent: { $sum: "$spent" }, custCount: { $sum: 1 } } },
                        { $sort: { _id: 1 } },
                    ],
                },
            },
        ]);

        // Pipeline 3: $graphLookup hierarchy + cycle safety + $unwind + $group by depth
        // Inject a deliberate cycle on c_0 -> c_5 so cycle guard is exercised
        custC.updateOne({ _id: "c_0" }, { $set: { parent: "c_5" } });
        const p3 = await custC.aggregate([
            { $match: { _id: { $in: ["c_10", "c_20", "c_30"] } } },
            {
                $graphLookup: {
                    from: "customers",
                    startWith: "$parent",
                    connectFromField: "parent",
                    connectToField: "_id",
                    as: "ancestors",
                    maxDepth: 5,
                    depthField: "hop",
                },
            },
            { $unwind: { path: "$ancestors", preserveNullAndEmptyArrays: true } },
            { $group: { _id: "$ancestors.hop", reached: { $sum: 1 } } },
            { $sort: { _id: 1 } },
        ]);

        // Pipeline 4: Hybrid $rankFusion ($vectorSearch + $search) -> $project + live mutation invalidation
        const hybridPipe = [
            {
                $rankFusion: {
                    input: {
                        pipelines: {
                            sem: [{ $vectorSearch: { path: "vec", queryVector: [1, 0, 0, 0.5], limit: 6, metric: "cosine" } }],
                            lex: [{ $search: { query: "compute engine alpha_0", path: "text", limit: 6 } }],
                        },
                    },
                    combination: { weights: { sem: 0.6, lex: 0.4 } },
                    scoreDetails: true,
                },
            },
            { $project: { _id: 1, sku: 1, category: 1, scoreDetails: 1 } },
            { $limit: 5 },
        ];
        const p4Before = await prodC.aggregate(hybridPipe);
        // Mutate product collection and re-run to verify search/vector cache invalidates cleanly
        prodC.insertOne({ _id: "sku_hot", sku: "SKU-HOT", category: "compute", cost: 1, marginPct: 90, text: "compute engine alpha_0 compute engine", vec: [1, 0, 0, 0.5] });
        const p4AfterInsert = await prodC.aggregate(hybridPipe);
        prodC.deleteOne({ _id: "sku_hot" });
        const p4AfterDelete = await prodC.aggregate(hybridPipe);

        db.close();
        return { p1, p2, p3, p4Before, p4AfterInsert, p4AfterDelete };
    };

    const raw = await runAllPipelines(false);
    const idx = await runAllPipelines(true);

    // Pure-JS oracle for Pipeline 1
    const prodBySku = new Map(products.map((p) => [p.sku, p]));
    const groups = new Map();
    for (const o of orders) {
        if ((o.status !== "paid" && o.status !== "shipped") || !(o.total >= 100)) continue;
        for (const it of o.items) {
            const p = prodBySku.get(it.sku);
            const k = `${p.category}\0${o.region}`;
            let g = groups.get(k);
            if (!g) {
                g = { _id: { cat: p.category, region: o.region }, revenue: 0, units: 0, sumP: 0, minPrice: Infinity, maxPrice: -Infinity, lineCount: 0, skus: new Set() };
                groups.set(k, g);
            }
            g.revenue += it.qty * it.price;
            g.units += it.qty;
            g.sumP += it.price;
            if (it.price < g.minPrice) g.minPrice = it.price;
            if (it.price > g.maxPrice) g.maxPrice = it.price;
            g.lineCount++;
            g.skus.add(it.sku);
        }
    }
    const p1Oracle = [...groups.values()]
        .filter((g) => g.revenue > 0)
        .map((g) => ({
            _id: g._id,
            revenue: g.revenue,
            units: g.units,
            lineCount: g.lineCount,
            minPrice: g.minPrice,
            maxPrice: g.maxPrice,
            nSkus: g.skus.size,
            avgRound: Math.round((g.sumP / g.lineCount) * 100) / 100,
        }))
        .sort((x, y) => (y.revenue - x.revenue) || (x._id.cat < y._id.cat ? -1 : x._id.cat > y._id.cat ? 1 : 0) || (x._id.region < y._id.region ? -1 : x._id.region > y._id.region ? 1 : 0))
        .slice(1, 13);

    a.ok(raw.p1.length === p1Oracle.length && raw.p1.length > 0, "p1 non-empty");
    for (let i = 0; i < p1Oracle.length; i++) {
        a.deep(raw.p1[i]._id, p1Oracle[i]._id, `p1[${i}] _id`);
        a.eq(raw.p1[i].revenue, p1Oracle[i].revenue, `p1[${i}] revenue`);
        a.eq(raw.p1[i].units, p1Oracle[i].units, `p1[${i}] units`);
        a.eq(raw.p1[i].lineCount, p1Oracle[i].lineCount, `p1[${i}] lineCount`);
        a.eq(raw.p1[i].nSkus, p1Oracle[i].nSkus, `p1[${i}] nSkus`);
        a.near(raw.p1[i].avgRound, p1Oracle[i].avgRound, 0.02, `p1[${i}] avgRound`);
    }
    a.ok(deepEqual(idx.p1, raw.p1), "p1 indexed == unindexed");
    a.ok(deepEqual(idx.p2, raw.p2), "p2 facet indexed == unindexed");
    a.ok(deepEqual(idx.p3, raw.p3), "p3 graphLookup indexed == unindexed");
    a.ok(raw.p4Before.length === 5 && raw.p4AfterInsert[0]._id === "sku_hot", "hybrid search reflects live insert");
    a.ok(deepEqual(raw.p4AfterDelete.map((x) => x._id), raw.p4Before.map((x) => x._id)), "hybrid search reflects live delete");
    a.ok(deepEqual(idx.p4Before.map((x) => x._id), raw.p4Before.map((x) => x._id)), "p4 indexed == unindexed");
    tr.hitN("pipeline", 20, "docdb.compositional");
    } finally { cleanup(); }
});

t.test(`[${mode}] concurrent async aggregate + persist under live JS mutations, ChangeStream overflow, and snapshot roundtrip`, async (a) => {
    const { mod, cleanup } = docdbForMode(mode);
    const { Database, DocDBError } = mod;
    try {
    const dir = ensureTmpDir();
    const snapPath = String(dir.join("concurrent.dds"));
    const N = sanScale(600, 200);
    const { products, customers, orders } = buildDataset(0xBEEF, N, 30, 15);

    const db = new Database({ name: "conc", changeStreamCapacity: 16 });
    const ord = db.createCollection("orders");
    const prod = db.createCollection("products");
    const cust = db.createCollection("customers");
    const scratch = db.createCollection("scratch");
    prod.insertMany(products);
    cust.insertMany(customers);
    ord.insertMany(orders);
    scratch.insertMany(orders.slice(0, 40));
    ord.createIndex({ status: 1, total: -1 });
    ord.createIndex({ tags: 1 });
    ord.createIndex({ coupon: 1 }, { sparse: true });
    ord.createIndex({ seq: 1 }, { unique: true, partialFilterExpression: { status: "paid" } });

    // Open ChangeStream with small ring (16) to test both live delivery and overflow (286)
    const cs = ord.watch([], { fullDocument: "updateLookup" });
    const csOverflow = ord.watch([]);

    // Launch 6 concurrent async aggregates + 1 async snapshot persist while JS thread mutates heavily
    const jobs = [
        ord.aggregate([{ $match: { status: "shipped" } }, { $group: { _id: "$region", n: { $sum: 1 }, tot: { $sum: "$total" } } }, { $sort: { _id: 1 } }]),
        ord.aggregate([{ $unwind: "$items" }, { $group: { _id: "$items.sku", q: { $sum: "$items.qty" } } }, { $sort: { q: -1, _id: 1 } }, { $limit: 5 }]),
        ord.aggregate([{ $lookup: { from: "customers", localField: "customer", foreignField: "_id", as: "c" } }, { $count: "n" }]),
        scratch.aggregate([{ $group: { _id: "$status", n: { $sum: 1 } } }]),
        db.persist(snapPath, { fsync: false }),
    ];

    // Interleaved live mutations while offloaded jobs are in flight
    for (let k = 0; k < 25; k++) {
        ord.insertOne({ _id: `live_${k}`, seq: N + 100 + k, customer: "c_0", region: "us-east", status: "new", total: 50 + k, priority: 1, tags: ["live"], items: [{ sku: "SKU-000", qty: 1, price: 50 }] });
    }
    ord.updateMany({ tags: "live" }, { $inc: { total: 10 }, $push: { tags: "mutated" } });
    ord.deleteMany({ seq: { $gte: N + 120 } });
    // Drop scratch collection while scratch.aggregate() is in flight (epoch retirement safety!)
    db.dropCollection("scratch");

    const [r1, r2, r3, r4, pRes] = await Promise.all(jobs);
    a.ok(r1.length > 0 && r2.length === 5 && r3[0].n === N && r4.length > 0);
    a.ok(pRes.documents >= N);

    // csOverflow missed > 16 events -> must throw DocDBError 286 on next()
    let got286 = false;
    try { await csOverflow.next(); } catch (e) { got286 = e instanceof DocDBError && e.code === 286; }
    a.eq(got286, true, "ring overflow reports DD_E_HISTORYLOST (286)");
    cs.close();
    csOverflow.close();

    // Reload snapshot and verify indexes + queries survived intact
    const db2 = await Database.load({ path: snapPath });
    const ord2 = db2.collection("orders");
    a.eq(ord2.countDocuments(), N, "snapshot captured exact pre-mutation doc count");
    a.eq(ord2.listIndexes().length, 5, "all 4 secondary indexes + _id_ restored");
    const r1Reload = await ord2.aggregate([{ $match: { status: "shipped" } }, { $group: { _id: "$region", n: { $sum: 1 }, tot: { $sum: "$total" } } }, { $sort: { _id: 1 } }]);
    a.ok(deepEqual(r1Reload, r1), "reloaded DB aggregate matches original");
    db2.close();
    db.close();
    tr.hitN("concurrency", 20, "docdb.concurrent");
    } finally { cleanup(); }
});

t.test(`[${mode}] adversarial worst-case: parallel arrays 171, unique numeric equivalence, arrayFilters, bulkWrite rollback, hostile proxies`, (a) => {
    const { mod, cleanup } = docdbForMode(mode);
    const { Database, DocDBError } = mod;
    try {
    const db = new Database({ name: "adv" });
    const c = db.createCollection("c");

    // 1. Parallel arrays rejection (DD_E_PARALLELARRAYS = 171) on compound index
    c.createIndex({ a: 1, b: 1 });
    c.insertOne({ _id: 1, a: [1, 2], b: 10 });
    c.insertOne({ _id: 2, a: 10, b: [1, 2] });
    let err171 = 0;
    try { c.insertOne({ _id: 3, a: [1, 2], b: [3, 4] }); } catch (e) { if (e instanceof DocDBError && e.code === 171) err171++; }
    try { c.updateOne({ _id: 1 }, { $set: { b: [3, 4] } }); } catch (e) { if (e instanceof DocDBError && e.code === 171) err171++; }
    a.eq(err171, 2, "parallel arrays rejected on insert and update with code 171");
    a.eq(c.findOne({ _id: 1 }).b, 10, "failed parallel-array update rolled back cleanly");

    // 2. Unique numeric equivalence across int32 / double / -0 / BigInt
    const u = db.createCollection("u");
    u.createIndex({ k: 1 }, { unique: true });
    u.insertOne({ _id: 1, k: 0 });
    for (const dup of [-0.0, 0n]) {
        let dupHit = false;
        try { u.insertOne({ _id: 2, k: dup }); } catch (e) { dupHit = e instanceof DocDBError && e.code === 11000; }
        a.eq(dupHit, true, "0 / -0 / 0n collide in unique index");
    }

    // 3. Positional $, $[], $rename, $mul, $pop, $pullAll, $currentDate, $setOnInsert
    const upd = db.createCollection("upd");
    upd.insertOne({ _id: 1, price: 10, oldName: "hi", scores: [5, 12, 8, 20], tags: ["x", "y", "z", "y", "w"] });
    upd.updateOne({ _id: 1, scores: 12 }, { $set: { "scores.$": 13 }, $mul: { price: 2.5 }, $rename: { oldName: "newName" }, $pullAll: { tags: ["y"] }, $currentDate: { updatedAt: true } });
    upd.updateOne({ _id: 1 }, { $pop: { tags: 1 }, $inc: { "scores.$[]": 1 } });
    upd.updateOne({ _id: 99 }, { $setOnInsert: { created: true }, $set: { price: 1 } }, { upsert: true });
    a.throws(() => upd.updateOne({ _id: 1 }, { $inc: { "scores.$[e]": 1 } }, { arrayFilters: [{ e: 1 }] }));
    const afterUpd = upd.findOne({ _id: 1 });
    a.eq(afterUpd.price, 25);
    a.eq(afterUpd.newName, "hi");
    a.eq(afterUpd.oldName, undefined);
    a.ok(afterUpd.updatedAt instanceof Date);
    a.deep(afterUpd.scores, [6, 14, 9, 21]);
    a.deep(afterUpd.tags, ["x", "z"]);
    a.deep(upd.findOne({ _id: 99 }), { _id: 99, created: true, price: 1 });

    // 4. bulkWrite ordered vs unordered partial failure
    const bwC = db.createCollection("bw");
    bwC.createIndex({ code: 1 }, { unique: true });
    bwC.insertOne({ _id: 1, code: "DUP" });
    a.throws(() => bwC.bulkWrite([
        { insertOne: { document: { _id: 2, code: "OK1" } } },
        { insertOne: { document: { _id: 3, code: "DUP" } } },
        { insertOne: { document: { _id: 4, code: "SKIPPED" } } },
    ], { ordered: true }));
    a.eq(bwC.findOne({ _id: 2 }).code, "OK1");
    a.eq(bwC.findOne({ _id: 4 }), null, "ordered bulkWrite stopped on error");
    a.throws(() => bwC.bulkWrite([
        { insertOne: { document: { _id: 5, code: "DUP" } } },
        { insertOne: { document: { _id: 6, code: "RAN" } } },
    ], { ordered: false }));
    a.eq(bwC.findOne({ _id: 6 }).code, "RAN", "unordered bulkWrite continued past error");

    // 5. findOneAndUpdate/Replace/Delete with sort + upsert + projection + before/after
    const fa = db.createCollection("fa");
    fa.insertMany([{ _id: 1, k: "x", v: 30, secret: "s1" }, { _id: 2, k: "x", v: 10, secret: "s2" }]);
    const before = fa.findOneAndUpdate({ k: "x" }, { $inc: { v: 1 } }, { sort: { v: 1 }, projection: { secret: 0 }, returnDocument: "before" });
    a.deep(before, { _id: 2, k: "x", v: 10 });
    const upserted = fa.findOneAndUpdate({ k: "missing" }, { $set: { v: 99 } }, { upsert: true, returnDocument: "after", projection: { _id: 0 } });
    a.deep(upserted, { k: "missing", v: 99 });

    // 6. Hostile proxies, throwing coercers, invalid collection/field names
    const marker = new Error("hostile-marker");
    returnsOrThrowsError(a, () => c.insertOne(hostileProxy(marker)), "hostileProxy insert");
    returnsOrThrowsError(a, () => c.find(hostileProxy(marker)), "hostileProxy find");
    returnsOrThrowsError(a, () => c.find({}, { limit: throwingCoercer(marker) }), "throwingCoercer limit");
    a.throws(() => db.createCollection("system.evil"), DocDBError, "system.evil");
    a.throws(() => db.createCollection("bad$name"), DocDBError, "bad$name");
    a.throws(() => db.createCollection("bad\0name"), DocDBError, "bad NUL name");
    a.throws(() => c.replaceOne({ _id: 1 }, { _id: 1, $bad: 1 }), DocDBError, "replaceOne $bad");
    a.throws(() => c.insertOne({ $bad: 1 }), DocDBError, "insertOne $bad");
    a.throws(() => c.insertOne({ _id: [1, 2] }), DocDBError, "insertOne array _id");
    a.throws(() => c.insertOne({ _id: /re/ }), DocDBError, "insertOne regex _id");
    a.throws(() => c.insertOne({ badDate: new Date(NaN) }), undefined, "Date(NaN)");

    // 7. Self-modifying indexed updateMany + scalar<->array<->empty<->null<->missing transitions
    const trC = db.createCollection("trans");
    trC.createIndex({ v: 1 });
    trC.createIndex({ tag: 1, v: -1 });
    for (let i = 0; i < 60; i++) trC.insertOne({ _id: i, tag: i % 3 === 0 ? "a" : "b", v: i });
    const umRes = trC.updateMany({ tag: "a" }, { $set: { tag: "c" }, $inc: { v: 1000 } });
    a.eq(umRes.matchedCount, 20, "self-modifying indexed updateMany matched exact 20");
    a.eq(umRes.modifiedCount, 20, "self-modifying indexed updateMany modified exact 20");
    a.eq(trC.countDocuments({ tag: "a" }), 0);
    a.eq(trC.countDocuments({ tag: "c", v: { $gte: 1000 } }), 20);
    // Cycle doc 0 through scalar -> array -> empty array -> null -> missing -> object -> scalar
    for (const nextV of [[1, 2, 3], [], null, undefined, { nested: 5 }, 42]) {
        if (nextV === undefined) trC.updateOne({ _id: 0 }, { $unset: { v: "" } });
        else trC.updateOne({ _id: 0 }, { $set: { v: nextV } });
    }
    a.eq(trC.findOne({ v: 42 })._id, 0);
    a.eq(trC.countDocuments({ v: 1 }), 1, "stale multikey entry 1 removed cleanly");

    // 8. Compound index prefix sort vs reverse sort vs mixed-direction sort mismatch + $expr combo
    const sx = db.createCollection("sortx");
    const sDocs = [];
    for (let i = 0; i < 120; i++) {
        sDocs.push({ _id: i, r: ["east", "west"][i % 2], s: ["a", "b", "c"][i % 3], n: (i * 37) % 50, m: (i * 19) % 50 });
    }
    sx.insertMany(sDocs);
    const sxIdx = db.createCollection("sortx_idx");
    sxIdx.insertMany(sDocs);
    sxIdx.createIndex({ r: 1, s: 1, n: -1 });
    const sortCases = [
        [{ r: "east" }, { sort: { s: 1, n: -1, _id: 1 }, skip: 2, limit: 15 }],
        [{ r: "east" }, { sort: { s: -1, n: 1, _id: -1 }, skip: 2, limit: 15 }],
        [{ r: "east" }, { sort: { s: 1, n: 1, _id: 1 }, skip: 2, limit: 15 }],
        [{ r: "east" }, { sort: { s: -1, n: -1, _id: 1 }, skip: 2, limit: 15 }],
        [{ r: "east", $or: [{ s: "a", n: { $gte: 20 } }, { s: "c", m: { $lt: 15 } }] }, { sort: { s: 1, n: -1, _id: 1 } }],
    ];
    for (let k = 0; k < sortCases.length; k++) {
        const [q, o] = sortCases[k];
        a.ok(deepEqual(sxIdx.find(q, o), sx.find(q, o)), `sortCases[${k}] indexed == unindexed`);
    }
    a.throws(() => sxIdx.find({ r: "east", $expr: { $gt: ["$n", "$m"] } }), DocDBError, "unsupported $expr rejected cleanly");

    // 9. Multi-unique insertMany ordered vs unordered + Unicode & Object.prototype field names
    const uni = db.createCollection("uni");
    uni.createIndex({ u1: 1 }, { unique: true });
    uni.createIndex({ u2: 1 }, { unique: true });
    uni.insertOne({ _id: 1, u1: "a", u2: "x", "日本語": 1, "🔑": "ok", constructor: "c", toString: "t", hasOwnProperty: "h" });
    a.throws(() => uni.insertMany([
        { _id: 2, u1: "b", u2: "y" },
        { _id: 3, u1: "a", u2: "z" },
        { _id: 4, u1: "c", u2: "w" },
    ], { ordered: true }));
    a.eq(uni.findOne({ _id: 2 }).u1, "b");
    a.eq(uni.findOne({ _id: 4 }), null);
    a.throws(() => uni.insertMany([
        { _id: 5, u1: "d", u2: "x" },
        { _id: 6, u1: "e", u2: "q" },
    ], { ordered: false }));
    a.eq(uni.findOne({ _id: 6 }).u1, "e");
    a.eq(uni.findOne({ "日本語": 1, "🔑": "ok", constructor: "c" })._id, 1);

    // 10. Drop and recreate index with conflicting -> compatible options
    uni.dropIndex("u1_1");
    uni.createIndex({ u1: 1 }, { sparse: true });
    a.eq(uni.findOne({ u1: "e" })._id, 6);

    db.close();
    tr.hitN("adversarial", 45, "docdb.adversarial");
    } finally { cleanup(); }
});

t.test(`[${mode}] randomized compositional pipeline permutation fuzzer: indexed == unindexed across 32 multi-stage pipelines`, async (a) => {
    const { mod, cleanup } = docdbForMode(mode);
    const { Database } = mod;
    try {
    const N = sanScale(260, 100);
    const { products, customers, orders } = buildDataset(0xFACE, N, 24, 16);
    const dbRaw = new Database({ name: "fraw" }), dbIdx = new Database({ name: "fidx" });
    for (const [db, indexed] of [[dbRaw, false], [dbIdx, true]]) {
        const pc = db.createCollection("products"), cc = db.createCollection("customers"), oc = db.createCollection("orders");
        pc.insertMany(products); cc.insertMany(customers); oc.insertMany(orders);
        if (indexed) {
            oc.createIndex({ status: 1, total: -1 });
            oc.createIndex({ region: 1, priority: 1 });
            oc.createIndex({ tags: 1 });
            oc.createIndex({ "items.sku": 1 });
            pc.createIndex({ sku: 1 }, { unique: true });
            cc.createIndex({ _id: 1 });
        }
    }
    const rng = makeRng(0xC0FFEE);
    const regions = ["us-east", "us-west", "eu-central", "ap-south"];
    const statuses = ["new", "paid", "shipped", "refunded", "cancelled"];
    const nPipes = sanScale(32, 12);
    for (let pi = 0; pi < nPipes; pi++) {
        const pipe = [];
        // Leading $match (varied indexed & compound predicates)
        const mKind = rng.int(4);
        if (mKind === 0) pipe.push({ $match: { status: statuses[rng.int(statuses.length)], total: { $gte: rng.int(400) } } });
        else if (mKind === 1) pipe.push({ $match: { region: { $in: [regions[rng.int(4)], regions[rng.int(4)]] } } });
        else if (mKind === 2) pipe.push({ $match: { $or: [{ tags: "vip" }, { priority: { $gte: 2 } }] } });
        else pipe.push({ $match: { "meta.retries": { $lte: 2 }, total: { $lt: 1500 } } });

        // Optional $unwind
        const unwound = rng.int(2) === 1;
        if (unwound) pipe.push({ $unwind: "$items" });

        // Optional $addFields
        if (rng.int(2) === 1) {
            pipe.push({
                $addFields: {
                    metric: unwound ? { $multiply: ["$items.qty", "$items.price"] } : { $add: ["$total", "$priority"] },
                },
            });
        }

        // Optional $lookup
        if (rng.int(2) === 1) {
            pipe.push({
                $lookup: unwound
                    ? { from: "products", localField: "items.sku", foreignField: "sku", as: "joined" }
                    : { from: "customers", localField: "customer", foreignField: "_id", as: "joined" },
            });
            pipe.push({ $addFields: { jCnt: { $size: "$joined" } } });
        }

        // Group + deterministic sort + skip/limit
        const gField = rng.int(2) === 0 ? "$region" : "$status";
        pipe.push({
            $group: {
                _id: gField,
                cnt: { $sum: 1 },
                tot: { $sum: "$total" },
                mx: { $max: "$total" },
                mn: { $min: "$total" },
            },
        });
        pipe.push({ $sort: { tot: -1, _id: 1 } });
        if (rng.int(2) === 1) pipe.push({ $skip: 1 });
        pipe.push({ $limit: 1 + rng.int(4) });

        const rRaw = await dbRaw.collection("orders").aggregate(pipe);
        const rIdx = await dbIdx.collection("orders").aggregate(pipe);
        a.ok(deepEqual(rIdx, rRaw), `fuzz pipeline #${pi} indexed == unindexed`);
        tr.hit("fuzz-pipe", `pipe_${pi}`);
    }
    dbRaw.close();
    dbIdx.close();
    } finally { cleanup(); }
});
}

await t.run();

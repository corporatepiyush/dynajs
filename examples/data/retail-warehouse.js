// Retail warehouse — CSV extracts to a star schema, then revenue, margin, cohorts and basket metrics with exact money.
//
// WHAT IT IS
//   The nightly analytics job of a retailer, from raw extracts to the deliverables finance and growth read:
//
//   extract     four CSV exports (customers, products, orders, order lines) as a point-of-sale system writes them:
//               mixed-case codes, stray whitespace, a few lines referencing products that no longer exist
//   conform     clean and type the columns, build integer surrogate keys, quarantine orphan lines with reasons
//   history     customers move between regions: customer_changes.csv is a type-2 slowly changing dimension
//               (region, effective date), and every order line takes the region IN FORCE ON ITS ORDER DATE (a
//               point-in-time join by binary search over each customer's versions), so a move does not rewrite
//               last quarter's regional revenue
//   returns     returns.csv lines are matched to the line they return (order + SKU), refused if they return more
//               than was sold or a line that never existed, and netted against gross revenue per category
//   model       a fact table (one row per order line) joined to customer and product dimensions as DataFrames
//   measure     revenue and gross margin by month x region (PIVOT), category mix, top products, average basket,
//               monthly cohort retention (customers by first-purchase month, active in each later month)
//   cohorts     one RoaringBitmap of active customers per month: a cohort's retention k months later is a single
//               andCardinality, never a per-customer Set probe
//   baskets     basket-size percentiles from a TDigest; market-basket affinity from one RoaringBitmap of order ids per
//               product — support(a, b) is andCardinality, lift = P(ab) / P(a)P(b) — ranked in a ZSet
//   RFM         recency, frequency and monetary value as Float32Array columns, z-scored and blended with dyna:simd
//               (normalize, axpy) and the top customers picked by topkIndices — no per-customer JS arithmetic
//   money       every currency total is summed in integer cents and checked against an exact Decimal ledger
//   publish     a YAML summary for the finance pack, the pivot as CSV, and an HTML dashboard page
//
// MODULES  dyna:csv · dyna:dataframe · dyna:decimal · dyna:time · dyna:yaml · dyna:html · dyna:random · dyna:file · dyna:args
//          · dyna:structures (RoaringBitmap, TDigest, ZSet) · dyna:simd · String/Number/Date/Array extensions
//
// RUN      dynajs examples/data/retail-warehouse.js --in ./extracts --out ./reports     against real exports
//          dynajs examples/data/retail-warehouse.js                                     generates a year of trading

import { parse as parseCSV, stringify as toCSV } from "dyna:csv";
import { DataFrame } from "dyna:dataframe";
import { Decimal, Money } from "dyna:decimal";
import { parseDate } from "dyna:time";
import { Stringify as toYAML, Parse as fromYAML } from "dyna:yaml";
import { Template } from "dyna:html";
import { Random } from "dyna:random";
import { Path, makeTempDir, makeDir, readFile, writeFile, removeAll } from "dyna:file";
import { Command } from "dyna:args";
import { RoaringBitmap, TDigest, ZSet } from "dyna:structures";
import * as simd from "dyna:simd";

const { options } = new Command({ name: "retail-warehouse", help: false, options: [
    { name: "in", type: "string", placeholder: "dir", description: "directory with customers.csv, products.csv, orders.csv, lines.csv" },
    { name: "out", type: "string", placeholder: "dir", description: "report directory" },
] }).parse();
const selfTest = !options.in;
const work = selfTest ? makeTempDir("warehouse") : null;
const inDir = selfTest ? work.join("extracts") : new Path(options.in);
const outDir = selfTest ? work.join("reports") : new Path(options.out || "reports");
makeDir(outDir, { recursive: true });
const ledger = selfTest ? generateExtracts(inDir) : null; // the exact totals the generator wrote, for verification

// =============================================================================
// Extract + conform
// =============================================================================
const read = (name) => parseCSV(readFile(inDir.join(name)), { strict: true });
const quarantine = [];
const tidy = (s) => s.compact();

const customersRaw = read("customers.csv");
const custKey = new Map();
const customers = { key: [], region: [], segment: [] };
for (const [id, name, region, segment] of customersRaw.rows) {
    custKey.set(id.trim().toUpperCase(), customers.key.length);
    customers.key.push(customers.key.length);
    customers.region.push(tidy(region).toUpperCase());
    customers.segment.push(tidy(segment).toLowerCase());
}
const productsRaw = read("products.csv");
const prodKey = new Map(),
    products = { sku: [], category: [], cost: [], name: [] };
for (const [sku, name, category, cost] of productsRaw.rows) {
    prodKey.set(sku.trim().toUpperCase(), products.sku.length);
    products.sku.push(sku.trim().toUpperCase());
    products.name.push(tidy(name));
    products.category.push(tidy(category).toLowerCase());
    products.cost.push(Money.fromString(cost.trim(), "USD").amount());
}
// type-2 history: per customer, [effective day, region] sorted by day; the initial load is in force before the first
const versions = new Map();
for (const [id, region, effective] of read("customer_changes.csv").rows) {
    const c = custKey.get(id.trim().toUpperCase());
    if (c === undefined) {
        quarantine.push({ file: "customer_changes.csv", key: id, reason: `unknown customer ${id}` });
        continue;
    }
    versions.getOrInsertComputed(c, () => []).push([parseDate(effective.trim()).epochDay, tidy(region).toUpperCase()]);
}
for (const v of versions.values()) v.sort((a, b) => a[0] - b[0]);
function regionAt(c, day) {
    const v = versions.get(c);
    if (!v || day < v[0][0]) return customers.region[c];
    let lo = 0,
        hi = v.length - 1; // the last version effective on or before `day`
    while (lo < hi) {
        const mid = (lo + hi + 1) >> 1;
        if (v[mid][0] <= day) lo = mid;
        else hi = mid - 1;
    }
    return v[lo][1];
}
const orderInfo = new Map();
for (const [orderId, customerId, date] of read("orders.csv").rows) {
    const c = custKey.get(customerId.trim().toUpperCase());
    if (c === undefined) {
        quarantine.push({ file: "orders.csv", key: orderId, reason: `unknown customer ${customerId}` });
        continue;
    }
    const d = parseDate(date.trim());
    orderInfo.set(orderId.trim(), { c, month: d.year * 100 + d.month, day: d.epochDay });
}
const fact = { order: [], cust: [], prod: [], month: [], day: [], qty: [], cents: [], costCents: [], regionAt: [] };
const soldLine = new Map(); // "order|prod" -> { qty, unitCents, cat }
const exact = { revenue: Decimal.ZERO };
for (const [orderId, sku, qty, unitPrice] of read("lines.csv").rows) {
    const o = orderInfo.get(orderId.trim());
    const p = prodKey.get(sku.trim().toUpperCase());
    if (!o) {
        quarantine.push({ file: "lines.csv", key: orderId, reason: "order not found" });
        continue;
    }
    if (p === undefined) {
        quarantine.push({ file: "lines.csv", key: `${orderId}/${sku}`, reason: `discontinued product ${sku.trim()}` });
        continue;
    }
    const n = Number(qty),
        unit = Money.fromString(unitPrice.trim(), "USD");
    if (!Number.isInteger(n) || n <= 0) {
        quarantine.push({ file: "lines.csv", key: `${orderId}/${sku}`, reason: `bad quantity "${qty}"` });
        continue;
    }
    fact.order.push(Number(orderId.replace(/\D/g, "")));
    fact.cust.push(o.c);
    fact.prod.push(p);
    fact.month.push(o.month);
    fact.day.push(o.day);
    fact.qty.push(n);
    fact.cents.push(unit.mul(n).amount());
    fact.costCents.push(products.cost[p] * n);
    fact.regionAt.push(regionAt(o.c, o.day));
    const key = `${orderId.trim()}|${p}`,
        sold = soldLine.get(key);
    if (sold) sold.qty += n;
    else soldLine.set(key, { qty: n, unitCents: unit.amount(), cat: products.category[p] });
    exact.revenue = exact.revenue.add(unit.mul(n).toDecimal());
}

// Returns: matched to the sold line, never more than was sold
const returnsByCat = new Map();
let returnedCents = 0;
for (const [orderId, sku, qty] of read("returns.csv").rows) {
    const p = prodKey.get(sku.trim().toUpperCase()),
        key = `${orderId.trim()}|${p}`,
        sold = soldLine.get(key),
        n = Number(qty);
    if (!sold) {
        quarantine.push({ file: "returns.csv", key: `${orderId}/${sku}`, reason: "return of a line never sold" });
        continue;
    }
    if (!(Number.isInteger(n) && n > 0 && n <= sold.qty - (sold.returned || 0))) {
        quarantine.push({
            file: "returns.csv",
            key: `${orderId}/${sku}`,
            reason: `returns ${qty}, more than was sold`,
        });
        continue;
    }
    sold.returned = (sold.returned || 0) + n;
    returnsByCat.set(sold.cat, (returnsByCat.get(sold.cat) || 0) + sold.unitCents * n);
    returnedCents += sold.unitCents * n;
}

// =============================================================================
// Model: fact + dimensions as DataFrames
// =============================================================================
const F = new DataFrame({
    order: Int32Array.from(fact.order),
    cust: Int32Array.from(fact.cust),
    prod: Int32Array.from(fact.prod),
    month: Int32Array.from(fact.month),
    day: Int32Array.from(fact.day),
    qty: Int32Array.from(fact.qty),
    cents: Float64Array.from(fact.cents),
    cost: Float64Array.from(fact.costCents),
    regionAt: fact.regionAt,
});
const C = new DataFrame({ cust: Int32Array.from(customers.key), region: customers.region, segment: customers.segment });
const P = new DataFrame({ prod: Int32Array.from(products.sku.keys()), category: products.category, sku: products.sku });
const joined = F.JOIN(C, "cust", "cust", "inner").JOIN(P, "prod", "prod", "inner");
const wide = new DataFrame({ ...joined.TO_COLUMNS(), margin: joined.SUB("cents", "cost") });

const cents = (v) => new Money(Math.round(v), "USD").toString();
const pivot = wide.PIVOT("month", "regionAt", "cents", "sum"); // the region at the time of the order
const marginPivot = wide.PIVOT("month", "regionAt", "margin", "sum");
const byCategory = wide.GROUP_BY_SUM("category", "cents");
const unitsBySku = wide.GROUP_BY_SUM("sku", "qty");
const orders = new DataFrame({ order: Int32Array.from(fact.order), cents: Float64Array.from(fact.cents) });
const basket = orders.GROUP_BY_SUM("order", "cents");
const nonEmpty = basket.values.filter((v) => v > 0);

// Cohorts: first purchase month per customer; one RoaringBitmap of active customers per month index.
const firstMonth = wide.GROUP_BY_MIN("cust", "month");
const monthIndex = (m) => Math.floor(m / 100) * 12 + (m % 100) - 1;
const monthLabel = (idx) => new Date(Math.floor(idx / 12), idx % 12, 15).format("{Mon} {yyyy}");
const activeIn = new Map();
for (let i = 0; i < fact.cust.length; i++)
    activeIn.getOrInsertComputed(monthIndex(fact.month[i]), () => new RoaringBitmap()).add(fact.cust[i]);
const cohorts = new Map();
firstMonth.keys.forEach((cust, i) => {
    if (!Number.isNaN(firstMonth.values[i]))
        cohorts.getOrInsertComputed(monthIndex(firstMonth.values[i]), () => new RoaringBitmap()).add(cust);
});
const share = (members, idx) => (activeIn.has(idx) ? members.andCardinality(activeIn.get(idx)) : 0) / members.size;
const retention = [...cohorts.keys()]
    .sortBy((k) => k)
    .map((start) => {
        const members = cohorts.get(start);
        return {
            cohort: monthLabel(start),
            size: members.size,
            m1: share(members, start + 1),
            m3: share(members, start + 3),
        };
    });

// Basket sizes: TDigest percentiles over every order total.
const nonEmptyF64 = Float64Array.from(nonEmpty);
const basketDigest = new TDigest(200).addMany(nonEmptyF64);
const basketPct = Object.fromEntries(
    [0.5, 0.9, 0.99].map((q) => [`p${Math.round(q * 100)}`, basketDigest.quantile(q)]),
);

// Market basket: order-id bitmaps per product; support and lift by bitmap intersection.
const ordersOf = new Map();
for (let i = 0; i < fact.prod.length; i++)
    ordersOf.getOrInsertComputed(fact.prod[i], () => new RoaringBitmap()).add(fact.order[i]);
const orderCount = new RoaringBitmap(Int32Array.from(fact.order)).size;
const popular = [...ordersOf.keys()].sortBy((p) => -ordersOf.get(p).size).take(24);
const affinity = new ZSet();
for (let a = 0; a < popular.length; a++)
    for (let b = a + 1; b < popular.length; b++) {
        const A = ordersOf.get(popular[a]),
            B = ordersOf.get(popular[b]);
        const both = A.andCardinality(B);
        if (both < 5) continue;
        affinity.add(
            `${products.sku[popular[a]]}+${products.sku[popular[b]]}`,
            (both * orderCount) / (A.size * B.size),
        );
    }
const topPairs = affinity.range(0, 2, { reverse: true });

// RFM: columnar z-scores blended with simd; the top 10 by topkIndices.
const nCust = customers.key.length;
const lastDay = simd.i32Max(Int32Array.from(fact.day));
const recency = new Float32Array(nCust).fill(400),
    frequency = new Float32Array(nCust),
    monetary = new Float32Array(nCust);
for (let i = 0; i < fact.cust.length; i++) {
    const c = fact.cust[i];
    recency[c] = Math.min(recency[c], lastDay - fact.day[i]);
    monetary[c] += fact.cents[i] / 100;
}
const ordersByCust = new Map();
for (let i = 0; i < fact.cust.length; i++)
    ordersByCust.getOrInsertComputed(fact.cust[i], () => new RoaringBitmap()).add(fact.order[i]);
for (const [c, bm] of ordersByCust) frequency[c] = bm.size;
const rfm = simd.normalize(Float32Array.from(frequency));
simd.axpy(rfm, 1, simd.normalize(Float32Array.from(monetary)));
simd.axpy(rfm, -1, simd.normalize(Float32Array.from(recency)));
const vip = [...simd.topkIndices(rfm, 10)].sortBy((c) => -rfm[c]);

// =============================================================================
// Publish
// =============================================================================
const totalCents = wide.SUM("cents");
const summary = {
    period: `${Math.min(...fact.month)}..${Math.max(...fact.month)}`,
    revenue: cents(totalCents),
    grossMargin: cents(wide.SUM("margin")),
    marginPct: ((wide.SUM("margin") / totalCents) * 100).round(2),
    orders: nonEmpty.length,
    averageBasket: cents(simd.f64Mean(nonEmptyF64)),
    basketPercentiles: Object.fromEntries(Object.entries(basketPct).map(([k, v]) => [k, cents(v)])),
    affinity: topPairs.map(([pair, lift]) => ({ pair, lift: lift.round(2) })),
    vipCustomers: vip.map((c) => `c${c}`),
    revenueByCategory: Object.fromEntries(byCategory.keys.map((k, i) => [k, cents(byCategory.values[i])])),
    topProducts: unitsBySku.keys
        .zip([...unitsBySku.values])
        .sortBy(([, u]) => -u)
        .take(5)
        .map(([sku, units]) => ({ sku, units })),
    cohorts: retention.take(6).map((r) => ({ ...r, m1: (r.m1 * 100).round(1), m3: (r.m3 * 100).round(1) })),
    quarantined: quarantine.length,
    returns: cents(returnedCents),
    netRevenue: cents(totalCents - returnedCents),
    returnRate: Object.fromEntries(
        byCategory.keys.map((k, i) => [k, (((returnsByCat.get(k) || 0) / byCategory.values[i]) * 100).round(2)]),
    ),
    customersMoved: versions.size,
};
writeFile(outDir.join("summary.yaml"), toYAML(summary, { sortKeys: false }));
const regions = pivot.COLUMNS.filter((c) => c !== "month");
const pivotCols = pivot.TO_COLUMNS();
const pivotRows = [
    ["month", ...regions, "total"],
    ...Iterator.range(0, pivot.ROWS).map((i) => {
        const vals = regions.map((r) => pivotCols[r][i] || 0);
        return [String(pivotCols.month[i]), ...vals.map(cents), cents(vals.sum())];
    }),
];
writeFile(outDir.join("revenue-by-month-region.csv"), toCSV(pivotRows));
writeFile(outDir.join("quarantine.csv"), toCSV(quarantine));
writeFile(
    outDir.join("dashboard.html"),
    new Template(`<!doctype html><title>Retail dashboard</title>
<h1>Revenue {{revenue}} · margin {{marginPct}}%</h1><p>{{orders}} orders, average basket {{averageBasket}}</p>
<table>{{#rows}}<tr>{{#.}}<td>{{.}}</td>{{/.}}</tr>{{/rows}}</table>`).render({ ...summary, rows: pivotRows }),
);

print("retail-warehouse");
print(
    `  facts        ${wide.ROWS} order lines, ${C.ROWS} customers, ${P.ROWS} products, ${quarantine.length} lines quarantined`,
);
print(
    `  revenue      ${summary.revenue}, margin ${summary.grossMargin} (${summary.marginPct}%), basket ${summary.averageBasket}`,
);
print(
    `  categories   ${Object.entries(summary.revenueByCategory)
        .map(([k, v]) => `${k} ${v}`)
        .join(", ")}`,
);
print(
    `  cohorts      ${summary.cohorts
        .map((c) => `${c.cohort}: n=${c.size} m1=${c.m1}% m3=${c.m3}%`)
        .take(3)
        .join(" | ")}`,
);
print(
    `  baskets      p50 ${summary.basketPercentiles.p50}, p90 ${summary.basketPercentiles.p90}, p99 ${summary.basketPercentiles.p99}`,
);
print(`  affinity     ${summary.affinity.map((a) => `${a.pair} lift ${a.lift}`).join(" | ")}`);
print(
    `  returns      ${summary.returns} returned, net ${summary.netRevenue}; rate ${Object.entries(summary.returnRate)
        .map(([k, v]) => `${k} ${v}%`)
        .join(", ")}`,
);
print(`  history      ${versions.size} customers changed region; revenue stays with the region of each order`);
print(`  VIP (RFM)    ${summary.vipCustomers.take(5).join(" ")}`);
print(`  reports      ${outDir}`);

if (selfTest) {
    const results = {};
    results["DataFrame cents total equals the exact Decimal ledger"] =
        Money.fromDecimal(exact.revenue, "USD").amount() === totalCents;
    results[`ledger revenue ${exact.revenue} equals what the source system recorded ${ledger.revenue}`] =
        exact.revenue.equals(ledger.revenue);
    results[`orphans quarantined with reasons (${quarantine.length})`] =
        quarantine.length === ledger.orphans + 2 &&
        quarantine.every((q) =>
            /discontinued|not found|bad quantity|unknown customer|never sold|more than/.test(q.reason),
        );
    // every pivot cell against the generator's own book: integer cents per (month, region in force that day)
    const cells = [];
    for (let i = 0; i < pivot.ROWS; i++)
        for (const r of regions) cells.push([`${pivotCols.month[i]}|${r}`, pivotCols[r][i] || 0]);
    results[
        `all ${cells.length} month x region cells equal the source book, with ${versions.size} customers moving mid-year (${[...versions.values()].count((v) => v.length > 1)} twice)`
    ] =
        versions.size > 30 &&
        [...versions.values()].count((v) => v.length > 1) > 10 &&
        cells.length === ledger.byMonthRegion.size + cells.filter(([, v]) => v === 0).length &&
        cells.every(([k, v]) => (ledger.byMonthRegion.get(k) || 0) === v);
    results[`returns net ${summary.returns} equals the book, per category`] =
        returnedCents === ledger.returnedCents &&
        [...ledger.returnsByCat].every(([cat, c]) => returnsByCat.get(cat) === c);
    const pivotTotal = pivotRows
        .drop(1)
        .reduce((s, r) => s.add(Money.fromString(r.last(), "USD")), new Money(0, "USD"));
    results["the month x region pivot sums to the revenue total"] = pivotTotal.amount() === totalCents;
    results["cohort shares are proportions"] = retention.every((r) => r.m1 >= 0 && r.m1 <= 1) && retention[0].size > 0;
    const cohortSizes = retention.pluck("size").sum();
    results["every buying customer is in exactly one cohort bitmap"] =
        cohortSizes === new RoaringBitmap(Int32Array.from(fact.cust)).size;
    const sorted = nonEmptyF64.slice().sort();
    const exactP90 = sorted[Math.floor(0.9 * (sorted.length - 1))];
    results["TDigest p90 basket within 2% of the exact order statistic"] =
        Math.abs(basketPct.p90 - exactP90) / exactP90 < 0.02;
    results[`the planted cross-sell pair is the top lift (${topPairs[0]?.[0]})`] =
        topPairs[0]?.[0]
            .split("+")
            .sortBy((x) => x)
            .join("+") === ledger.plantedPair;
    const medianFreq = [...frequency].filter((f) => f > 0).median();
    results["RFM VIPs are frequent buyers"] = vip.all((c) => frequency[c] >= medianFreq);
    results["YAML summary round-trips"] = fromYAML(readFile(outDir.join("summary.yaml"))).revenue === summary.revenue;
    removeAll(work);
    check(results);
}

function check(results) {
    const names = Object.keys(results);
    const failed = names.filter((name) => !results[name]);
    for (const name of failed) print("FAIL " + name);
    if (failed.length) throw new Error(`${failed.length} of ${names.length} checks failed`);
}

// ---- a year of trading, written the way a point-of-sale system exports it ----------
function generateExtracts(dir) {
    makeDir(dir, { recursive: true });
    const rng = new Random(2026);
    const regions = ["north", "South ", " east", "WEST"];
    const custRows = [["customer_id", "name", "region", "segment"]];
    for (let i = 0; i < 400; i++)
        custRows.push([`c${i}`, `Customer ${i}`, rng.choice(regions), rng.choice(["Retail", "business ", "VIP"])]);
    const cats = { apparel: [15, 90], electronics: [40, 900], grocery: [2, 30], home: [10, 250] };
    const prodRows = [["sku", "name", "category", "unit_cost"]],
        prices = [];
    let sku = 0;
    for (const [cat, [lo, hi]] of Object.entries(cats))
        for (let j = 0; j < 15; j++) {
            const price = lo + rng.nextBounded((hi - lo) * 100) / 100;
            prices.push([`sk-${sku}`, price]);
            prodRows.push([
                `SK-${sku}`,
                `  ${cat} item ${j}`,
                cat,
                (price * (0.45 + rng.nextFloat() * 0.3)).toFixed(2),
            ]);
            sku++;
        }
    const orderRows = [["order_id", "customer_id", "date"]],
        lineRows = [["order_id", "sku", "qty", "unit_price"]];
    let revenue = Decimal.ZERO,
        orphans = 0;
    for (let o = 0; o < 3000; o++) {
        const cust = Math.floor(Math.abs(rng.normal(200, 120))) % 400;
        const month = 1 + Math.min(11, Math.floor(rng.exponential(0.25) + (cust % 6)));
        orderRows.push([
            `o${o}`,
            `C${cust}`,
            `2025-${String(month).padStart(2, "0")}-${String(1 + rng.nextBounded(28)).padStart(2, "0")}`,
        ]);
        for (let l = 0, n = 1 + rng.poisson(1.5); l < n; l++) {
            const [s, p] = rng.choice(prices);
            const qty = 1 + rng.poisson(0.6);
            if (rng.nextFloat() < 0.01) {
                lineRows.push([`o${o}`, "SK-9999", String(qty), "9.99"]);
                orphans++;
                continue;
            }
            lineRows.push([`o${o}`, s, String(qty), p.toFixed(2)]);
            revenue = revenue.add(new Decimal(p.toFixed(2)).mul(qty));
            if (s === "sk-3" && rng.nextFloat() < 0.8) {
                lineRows.push([`o${o}`, "sk-41", "1", prices[41][1].toFixed(2)]); // the planted cross-sell
                revenue = revenue.add(new Decimal(prices[41][1].toFixed(2)));
            }
        }
    }
    // after the year is generated (its random stream untouched): region moves and returns, with a separate generator
    const r2 = new Random(77),
        norm = (s) => s.trim().toUpperCase();
    const ordersOfCust = new Map();
    for (const [o, c, date] of orderRows.slice(1))
        ordersOfCust.getOrInsertComputed(Number(c.slice(1)), () => []).push([o, date]);
    const moveOf = new Map(),
        changeRows = [["customer_id", "region", "effective_date"]];
    for (const [cust, list] of ordersOfCust) {
        if (list.length < 4 || r2.nextFloat() > 0.2) continue;
        // effective ON the date of one of the customer's orders, so on-or-after vs after is observable
        const dates = list.map(([, d]) => d).sort(),
            at = 1 + r2.nextBounded(list.length - 2);
        const region = regions.filter((x) => norm(x) !== norm(custRows[cust + 1][2]))[r2.nextBounded(3)];
        const moves = [{ date: dates[at], region: norm(region) }];
        // some move twice; the second also lands on an order date, and goes in the file FIRST (the reader must sort)
        if (at + 1 < dates.length - 1 && dates[at + 1] > dates[at] && r2.nextFloat() < 0.5) {
            const again = regions.filter((x) => norm(x) !== norm(region))[r2.nextBounded(3)];
            moves.push({ date: dates[at + 1 + r2.nextBounded(dates.length - at - 2)], region: norm(again) });
            if (moves[1].date === moves[0].date) moves.pop();
        }
        moveOf.set(cust, moves);
        for (const m of moves.toReversed()) changeRows.push([`c${cust}`, ` ${m.region}`, m.date]);
    }
    const orderMeta = new Map(orderRows.slice(1).map(([o, c, date]) => [o, { cust: Number(c.slice(1)), date }]));
    const byMonthRegion = new Map(),
        lineKey = new Map();
    const catOf = new Map(prodRows.slice(1).map(([s, , cat]) => [s.toUpperCase(), cat]));
    for (const [o, s, qty, price] of lineRows.slice(1)) {
        if (s === "SK-9999") continue;
        const { cust, date } = orderMeta.get(o),
            mv = moveOf.get(cust);
        const region = mv?.findLast((m) => date >= m.date)?.region ?? norm(custRows[cust + 1][2]);
        const k = `${date.slice(0, 4)}${date.slice(5, 7)}|${region}`,
            c = Math.round(Number(price) * 100) * Number(qty);
        byMonthRegion.set(k, (byMonthRegion.get(k) || 0) + c);
        const lk = `${o}|${s.toUpperCase()}`,
            prev = lineKey.get(lk);
        lineKey.set(lk, {
            qty: (prev?.qty || 0) + Number(qty),
            unit: Math.round(Number(price) * 100),
            cat: catOf.get(s.toUpperCase()),
        });
    }
    const returnRows = [["order_id", "sku", "qty"]],
        returnsByCat = new Map();
    let returnedCents = 0;
    for (const [lk, l] of lineKey) {
        if (r2.nextFloat() > 0.04) continue;
        const [o, s] = lk.split("|"),
            q = 1 + r2.nextBounded(l.qty);
        returnRows.push([o, s.toLowerCase(), String(q)]);
        returnsByCat.set(l.cat, (returnsByCat.get(l.cat) || 0) + l.unit * q);
        returnedCents += l.unit * q;
    }
    const [someLine, l0] = [...lineKey].find(([, l]) => l.qty < 5);
    returnRows.push([someLine.split("|")[0], someLine.split("|")[1], String(l0.qty + 5)]); // more than was sold
    returnRows.push(["o1", "SK-59", "1"]); // a line that was never sold (if o1 bought SK-59 this would be legal)
    writeFile(dir.join("customer_changes.csv"), toCSV(changeRows));
    writeFile(dir.join("returns.csv"), toCSV(returnRows));
    writeFile(dir.join("customers.csv"), toCSV(custRows));
    writeFile(dir.join("products.csv"), toCSV(prodRows));
    writeFile(dir.join("orders.csv"), toCSV(orderRows));
    writeFile(dir.join("lines.csv"), toCSV(lineRows));
    if (lineKey.has("o1|SK-59")) throw new Error("the planted unknown return is a real line");
    return { revenue, orphans, plantedPair: "SK-3+SK-41", byMonthRegion, returnedCents, returnsByCat };
}

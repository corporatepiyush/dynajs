// covers: contract dyna:mmapds.* -- Wave 5 standalone Trie, PatriciaTrie, InvertedIndex, Interner, SuffixArray, SyntaxTree
// Tests: 64K..64M partition matrix & demand-paging RSS, path-compressed radix Trie/Patricia splits + coalescing + CIDR +
// compact, InvertedIndex chunked postings + O(1) remove + LSM tsum prefix/suggest + BM25 oracle + compact, Interner 80B
// SIMD SwissTable + clear/compact, SuffixArray adaptive 1B/2B meta buckets + UTF-8/binary, SyntaxTree block-summary
// pruning + notUnderKind crossing block boundaries + cross-partitionSize clone, P10 corruption, pure-JSON & prototype guard.
import { suite } from '../lib/kit.js';
import * as rawMmapds from 'dyna:mmapds';
import * as F from 'dyna:file';
import { initMmapdsMode } from './mode_helper.js';

const { Path } = F;
const {
  Trie,
  PatriciaTrie,
  InvertedIndex,
  Interner,
  SuffixArray,
  SyntaxTree,
} = rawMmapds;

const { mmapds: M, mode, cleanup } = await initMmapdsMode(rawMmapds, 'wave5_search_ast');
const t = suite(`mmapds-wave5-search-ast-parametric (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-w5-sa-${mode}-`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
  F.removeAll(tmpRoot);
  cleanup();
});

function makeRng(seed) {
  let s = seed >>> 0;
  return () => {
    s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
    return s;
  };
}

// 1. Partition matrix (64K/16K .. 64M/16M) + 64 MiB demand-paging RSS across all 6 Wave 5 classes
t.test('1. Partition matrix (64K..64M) + 64MiB RSS demand-paging across all 6 classes', async (a) => {
  const configs = [
    { partitionSize: 65536, metaPartitionSize: 16384 },
    { partitionSize: 262144, metaPartitionSize: 65536 },
    { partitionSize: 1048576, metaPartitionSize: 262144 },
    { partitionSize: 67108864, metaPartitionSize: 16777216 },
  ];

  for (const cfg of configs) {
    for (const m of ['memory', 'disk']) {
      const mkOpts = (tag, extra = {}) =>
        m === 'disk' ? { path: mkDir(tag), ...cfg, ...extra } : { ...cfg, ...extra };

      // Trie
      const tOpts = mkOpts('trie');
      const tr = new Trie(tOpts);
      for (let i = 0; i < 40; i++) tr.insert(`path/ns_${i % 4}/very_long_segment_key_${i}`);
      a.eq(tr.size, 40);
      a.eq(tr.has('path/ns_0/very_long_segment_key_0'), true);
      a.eq(tr.has('zzz_never_present'), false);
      if (cfg.partitionSize === 67108864) {
        a.ok(tr.mmapStats().residentBytes <= 16 * 1024 * 1024, 'Trie 64M demand-paged');
      }
      if (m === 'disk') {
        await tr.persist({ full: false });
        a.eq(await tr.verify(), true);
        tr.close();
        const ro = Trie.open({ path: tOpts.path, readOnly: true });
        a.eq(ro.size, 40);
        a.eq(ro.has('path/ns_3/very_long_segment_key_39'), true);
        a.eq((await ro.keysWithPrefix('path/ns_1/')).length, 10);
        a.throws(() => ro.insert('x'));
        ro.close();
      } else {
        tr.close();
      }

      // PatriciaTrie
      const pOpts = mkOpts('pat');
      const pt = new PatriciaTrie(pOpts);
      for (let i = 0; i < 32; i++) pt.set(`route/service_${i % 4}/endpoint_${i}`, { id: i, tag: `t${i}` });
      pt.addCIDR('10.20.0.0/16', 'corp');
      pt.addCIDR('10.20.30.0/24', 'prod');
      a.eq(pt.matchIP('10.20.30.42'), 'prod');
      a.eq(pt.matchIP('10.20.99.1'), 'corp');
      if (cfg.partitionSize === 67108864) {
        a.ok(pt.mmapStats().residentBytes <= 16 * 1024 * 1024, 'PatriciaTrie 64M demand-paged');
      }
      if (m === 'disk') {
        await pt.persist({ full: false });
        a.eq(await pt.verify(), true);
        pt.close();
        const ro = PatriciaTrie.open({ path: pOpts.path, readOnly: true });
        a.eq(ro.get('route/service_2/endpoint_18').id, 18);
        a.eq(ro.matchIP('10.20.30.42'), 'prod');
        a.throws(() => ro.set('k', 1));
        ro.close();
      } else {
        pt.close();
      }

      // InvertedIndex
      const iOpts = mkOpts('inv', { stopWords: ['the', 'and'] });
      const inv = new InvertedIndex(iOpts);
      for (let i = 0; i < 40; i++) inv.add(i + 1, `The alpha_${i % 5} beta_${i % 7} and gamma_${i}`);
      a.eq(inv.size, 40);
      a.eq(inv.docFreq('the'), 0);
      a.eq(inv.docFreq('alpha_0'), 8);
      if (cfg.partitionSize === 67108864) {
        a.ok(inv.mmapStats().residentBytes <= 16 * 1024 * 1024, 'InvertedIndex 64M demand-paged');
      }
      if (m === 'disk') {
        await inv.persist({ full: false });
        a.eq(await inv.verify(), true);
        inv.close();
        const ro = InvertedIndex.open({ path: iOpts.path, readOnly: true });
        a.eq(ro.size, 40);
        const h = await ro.search('alpha_0 beta_0', { mode: 'and', limit: 10 });
        a.ok(h.length >= 1);
        const sg = await ro.suggest('gam', 5);
        a.eq(sg.length, 5);
        a.throws(() => ro.add(999, 'fail'));
        ro.close();
      } else {
        inv.close();
      }

      // Interner
      const inOpts = mkOpts('int');
      const intern = new Interner(inOpts);
      const ids = [];
      for (let i = 0; i < 50; i++) ids.push(intern.intern(`sym_${i}_payload`));
      a.eq(intern.size, 50);
      a.eq(intern.lookup('sym_25_payload'), ids[25]);
      a.eq(intern.get(ids[25]), 'sym_25_payload');
      if (cfg.partitionSize === 67108864) {
        a.ok(intern.mmapStats().residentBytes <= 16 * 1024 * 1024, 'Interner 64M demand-paged');
      }
      if (m === 'disk') {
        await intern.persist({ full: false });
        a.eq(await intern.verify(), true);
        intern.close();
        const ro = Interner.open({ path: inOpts.path, readOnly: true });
        a.eq(ro.size, 50);
        a.eq(ro.lookup('sym_49_payload'), ids[49]);
        a.eq(ro.get(ids[0]), 'sym_0_payload');
        a.throws(() => ro.intern('new'));
        ro.close();
      } else {
        intern.close();
      }

      // SuffixArray
      const saOpts = mkOpts('sa', { text: 'banana_bandana_abracadabra_banana' });
      const sa = new SuffixArray(saOpts);
      a.eq(sa.count('ana'), 5);
      a.eq(sa.count('banana'), 2);
      if (cfg.partitionSize === 67108864) {
        a.ok(sa.mmapStats().residentBytes <= 16 * 1024 * 1024, 'SuffixArray 64M demand-paged');
      }
      if (m === 'disk') {
        await sa.persist({ full: false });
        a.eq(await sa.verify(), true);
        sa.close();
        const ro = SuffixArray.open({ path: saOpts.path, readOnly: true });
        a.eq(ro.count('ana'), 5);
        a.eq((await ro.find('banana')).length, 2);
        ro.close();
      } else {
        sa.close();
      }

      // SyntaxTree
      const n = 32;
      const parent = new Uint32Array(n);
      const kind = new Uint16Array(n);
      parent[0] = 0xffffffff;
      kind[0] = 0;
      for (let i = 1; i < n; i++) {
        parent[i] = (i - 1) >> 1;
        kind[i] = i % 4;
      }
      const astOpts = mkOpts('ast', {
        columns: { parent, kind },
        kinds: ['Root', 'Block', 'Call', 'Ident'],
      });
      const ast = new SyntaxTree(astOpts);
      a.eq(ast.size, n);
      a.eq(ast.ofKind('Ident').length, 8);
      if (cfg.partitionSize === 67108864) {
        a.ok(ast.mmapStats().residentBytes <= 16 * 1024 * 1024, 'SyntaxTree 64M demand-paged');
      }
      if (m === 'disk') {
        await ast.persist({ full: false });
        a.eq(await ast.verify(), true);
        ast.close();
        const ro = SyntaxTree.open({ path: astOpts.path, readOnly: true });
        a.eq(ro.size, n);
        a.eq((await ro.findInSubtree(0, { kind: ['Call', 'Ident'] })).length, 16);
        ro.close();
      } else {
        ast.close();
      }
    }
  }
});

// 2. Trie & PatriciaTrie differential oracle: path compression (>16B), mid-edge splits, delete coalescing,
//    empty key, binary NUL keys, IPv4+IPv6 CIDR, clear, and DFS compact disk shrink
t.test('2. Trie & PatriciaTrie: path compression, splits, delete coalescing, CIDR, clear, compact', async (a) => {
  const rng = makeRng(0x50002);
  const trPath = mkDir('trie_diff');
  const tr = new M.Trie({ path: trPath, partitionSize: 65536, metaPartitionSize: 16384 });
  const ref = new Set();

  // Edge cases: empty string, 1B, 15B, 16B, 17B, 32B, 64B, shared long prefixes
  const fixed = [
    '',
    'a',
    'ab',
    'abcdefghijklmno',
    'abcdefghijklmnop',
    'abcdefghijklmnopq',
    'abcdefghijklmnopqr_very_long_suffix_tail_001',
    'abcdefghijklmnopqr_very_long_suffix_tail_002',
    'abcdefghijklmnopqr_very_long_other_branch',
    'prefix/shared/1234567890123456/alpha',
    'prefix/shared/1234567890123456/beta',
    'prefix/shared/1234567890123456',
    'prefix/shared/1234',
  ];
  for (const k of fixed) {
    tr.insert(k);
    ref.add(k);
  }
  a.eq(tr.size, ref.size);
  a.eq(tr.has(''), true);
  a.eq(tr.hasPrefix(''), true);
  a.eq(tr.hasPrefix('abcdefghijklmnopq'), true);
  a.eq(tr.hasPrefix('abcdefghijklmnopqr_very_long_suffix_t'), true);
  a.eq(tr.hasPrefix('abcdefghijklmnopqr_very_long_suffix_z'), false);
  a.eq(tr.longestPrefix('abcdefghijklmnopqr_very_long_suffix_tail_001_extra'),
    'abcdefghijklmnopqr_very_long_suffix_tail_001');
  a.eq(tr.longestPrefix('abcdefghijklmnopqr_very_long_suffix_tail_999'), 'abcdefghijklmnopq');
  a.eq(tr.longestPrefix('nomatch'), '');

  // Fuzz 3000 inserts + 1500 deletes (exercising multi-part allocation, splits, coalescing)
  const pool = [];
  const segs = ['alpha_long_segment_', 'beta_shared_prefix_', 'gamma/nested/1234567890/', 'delta/'];
  for (let i = 0; i < 3000; i++) {
    const k = `${segs[i & 3]}g${(i >> 2) % 31}/sub_${(rng() % 500)}_${i}`;
    pool.push(k);
    tr.insert(k);
    ref.add(k);
  }
  a.eq(tr.size, ref.size);

  // Delete every 2nd key (including empty string, mid-chain keys, leaf keys -> coalescing)
  a.eq(tr.delete(''), true);
  ref.delete('');
  a.eq(tr.delete(''), false);
  a.eq(tr.has(''), false);
  a.eq(tr.delete('prefix/shared/1234567890123456'), true);
  ref.delete('prefix/shared/1234567890123456');

  for (let i = 0; i < pool.length; i += 2) {
    a.eq(tr.delete(pool[i]), true);
    ref.delete(pool[i]);
  }
  a.eq(tr.size, ref.size);

  // Verify ALL surviving & deleted keys
  for (const k of pool) a.eq(tr.has(k), ref.has(k));
  const gotAll = await tr.keysWithPrefix('');
  a.eq(gotAll.length, ref.size);
  for (const k of gotAll) a.eq(ref.has(k), true);
  // Lexicographic order check
  for (let i = 1; i < gotAll.length; i++) a.ok(gotAll[i - 1] < gotAll[i], 'Trie keysWithPrefix sorted');

  // Compact & verify disk shrink + persistence + reopen
  await tr.persist({ full: false });
  const beforeParts = tr.mmapStats().liveParts;
  await tr.compact();
  await tr.persist({ full: false });
  a.eq(await tr.verify(), true);
  const afterParts = tr.mmapStats().liveParts;
  a.ok(afterParts <= beforeParts, `Trie compact parts ${beforeParts}->${afterParts}`);
  a.eq(tr.size, ref.size);
  for (const k of pool) a.eq(tr.has(k), ref.has(k));
  const gotAfter = await tr.keysWithPrefix('alpha_long_segment_');
  const expAfter = [...ref].filter((k) => k.startsWith('alpha_long_segment_')).sort();
  a.eq(gotAfter.length, expAfter.length);
  for (let i = 0; i < expAfter.length; i++) a.eq(gotAfter[i], expAfter[i]);

  // Clear + reinsert
  tr.clear();
  a.eq(tr.size, 0);
  a.eq(tr.has(pool[1]), false);
  a.eq((await tr.keysWithPrefix('')).length, 0);
  tr.insert('reborn_after_clear_long_key_12345678901234567890');
  a.eq(tr.size, 1);
  a.eq(tr.has('reborn_after_clear_long_key_12345678901234567890'), true);
  tr.close();

  // PatriciaTrie bytes mode (embedded NULs) + external blob values + compact + IPv4/IPv6 CIDR
  const ptPath = mkDir('pat_bytes');
  const pt = new M.PatriciaTrie({ path: ptPath, keys: 'bytes', partitionSize: 65536, metaPartitionSize: 16384 });
  const enc = (arr) => new Uint8Array(arr);
  const k1 = enc([0, 1, 2, 0, 255, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18]);
  const k2 = enc([0, 1, 2, 0, 255, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 99, 100]);
  const k3 = enc([0, 1, 2, 0, 255]);
  const bigVal = { payload: 'X'.repeat(300), list: [1, 2, 3] };
  pt.set(k1, bigVal);
  pt.set(k2, 'short_val');
  pt.set(k3, 42);
  // Overwrite k1 with a new blob value (old blob ref must be released!)
  pt.set(k1, { payload: 'Y'.repeat(400), ok: true });
  a.eq(pt.get(k1).payload.length, 400);
  a.eq(pt.get(k2), 'short_val');
  a.eq(pt.get(k3), 42);
  const lp = pt.longestPrefix(enc([0, 1, 2, 0, 255, 1, 2, 3, 99]));
  a.eq(lp[0].length, 5);
  a.eq(lp[1], 42);
  const wp = await pt.withPrefix(enc([0, 1, 2, 0, 255]));
  a.eq(wp.length, 3);

  // IPv4 + IPv6 CIDR longest-prefix + deleteCIDR + compact preservation!
  pt.addCIDR('0.0.0.0/0', 'default4');
  pt.addCIDR('192.168.0.0/16', 'lan');
  pt.addCIDR('192.168.1.128/25', 'dmz');
  pt.addCIDR('2001:db8::/32', 'v6_org');
  pt.addCIDR('2001:db8:abcd::/48', 'v6_team');
  a.eq(pt.matchIP('192.168.1.200'), 'dmz');
  a.eq(pt.matchIP('192.168.1.10'), 'lan');
  a.eq(pt.matchIP('8.8.8.8'), 'default4');
  a.eq(pt.matchIP('2001:db8:abcd::1'), 'v6_team');
  a.eq(pt.matchIP('2001:db8:ffff::1'), 'v6_org');
  a.eq(pt.deleteCIDR('192.168.1.128/25'), true);
  a.eq(pt.matchIP('192.168.1.200'), 'lan');

  a.eq(pt.delete(k2), true);
  await pt.compact();
  await pt.persist({ full: true });
  a.eq(await pt.verify(), true);
  const ptDisk = pt.mmapStats().isDisk;
  pt.close();

  if (ptDisk) {
    const pt2 = PatriciaTrie.open({ path: ptPath, readOnly: true });
    a.eq(pt2.get(k1).payload, 'Y'.repeat(400));
    a.eq(pt2.has(k2), false);
    a.eq(pt2.get(k3), 42);
    a.eq(pt2.matchIP('192.168.1.200'), 'lan');
    a.eq(pt2.matchIP('2001:db8:abcd::1'), 'v6_team');
    pt2.close();
  }
});

// 3. InvertedIndex differential oracle: chunked postings (>100 docs/term), add/replace/remove,
//    OR/AND/prefix BM25 exactness, >8B prefix suggest, dead-term reclamation on compact
t.test('3. InvertedIndex: differential BM25 oracle, >30 postings/term, O(1) remove, LSM tsum, compact', async (a) => {
  const rng = makeRng(0x50003);
  const invPath = mkDir('inv_diff');
  const k1 = 1.5;
  const b = 0.7;
  const stops = new Set(['the', 'and', 'of']);
  const inv = new M.InvertedIndex({
    path: invPath,
    partitionSize: 65536,
    metaPartitionSize: 16384,
    k1,
    b,
    stopWords: ['THE', 'and', 'of', 'and'],
  });

  // Reference JS BM25 oracle
  const refDocs = new Map();
  const tokenize = (s) => InvertedIndex.tokenize(s).filter((w) => !stops.has(w));
  const addBoth = (id, text) => {
    inv.add(id, text);
    const toks = tokenize(text);
    const tfs = new Map();
    for (const w of toks) tfs.set(w, (tfs.get(w) || 0) + 1);
    refDocs.set(id, { len: toks.length, tfs });
  };
  const rmBoth = (id) => {
    const r1 = inv.remove(id);
    const r2 = refDocs.delete(id);
    a.eq(r1, r2);
  };

  // Build rich vocabulary including >8-byte shared prefixes & high-df common words (>100 docs)
  const vocab = [];
  for (let i = 0; i < 650; i++) {
    if (i < 40) vocab.push(`longsharedprefix_${String(i).padStart(3, '0')}`);
    else vocab.push(`tok_${String(i).padStart(4, '0')}`);
  }
  const common = ['common_alpha', 'common_beta', 'common_gamma'];

  // Add 600 docs (forces multi-chunk 256B postings > 30 docs/term + tsum LSM merges > 512 terms!)
  for (let d = 1; d <= 600; d++) {
    const parts = ['the', 'and'];
    if (d % 2 === 0) parts.push(common[0]);
    if (d % 3 === 0) parts.push(common[1]);
    if (d % 5 === 0) parts.push(common[2]);
    const nw = 5 + (rng() % 18); // exercises multi-dtblk (>15 unique terms per doc!)
    for (let j = 0; j < nw; j++) parts.push(vocab[rng() % vocab.length]);
    addBoth(d * 7, parts.join(' '));
  }
  // Empty document & stopword-only document
  addBoth(999991, '');
  addBoth(999992, 'the and of !!!');
  a.eq(inv.has(999991), true);
  a.eq(inv.docLength(999991), 0);
  a.eq(inv.has(999992), true);
  a.eq(inv.docLength(999992), 0);

  // Replace 80 docs & remove 250 docs (exercises O(1) swap-remove, emptied pblks, doc_free reuse)
  for (let d = 1; d <= 80; d++) {
    addBoth(d * 7, `replaced_term_${d} ${common[0]} longsharedprefix_005`);
  }
  for (let d = 81; d <= 330; d++) {
    rmBoth(d * 7);
  }
  // Re-add some removed IDs & brand-new IDs
  for (let d = 100; d < 120; d++) {
    addBoth(d * 7, `readded_${d} common_beta longsharedprefix_019`);
  }

  // Verify scalar stats against oracle
  a.eq(inv.size, refDocs.size);
  let refTotTok = 0;
  const refDf = new Map();
  for (const [, doc] of refDocs) {
    refTotTok += doc.len;
    for (const [w] of doc.tfs) refDf.set(w, (refDf.get(w) || 0) + 1);
  }
  a.eq(inv.termCount, refDf.size);
  a.ok(Math.abs(inv.avgLength - refTotTok / refDocs.size) < 1e-9, 'avgLength matches oracle');

  function oracleSearch(query, { mode: qm = 'or', prefix = false, limit = 10 } = {}) {
    const raw = tokenize(query);
    const qtoks = [...new Set(raw)];
    if (qtoks.length === 0 || refDocs.size === 0 || limit === 0) return [];
    const N = refDocs.size;
    const avgdl = refTotTok > 0 ? refTotTok / N : 1.0;
    const acc = new Map();
    const scoreTerm = (term, qi) => {
      const df = refDf.get(term) || 0;
      if (!df) return;
      const idf = Math.log(1 + (N - df + 0.5) / (df + 0.5));
      for (const [id, doc] of refDocs) {
        const tf = doc.tfs.get(term);
        if (!tf) continue;
        const denom = tf + k1 * (1 - b + (b * doc.len) / avgdl);
        const sc = idf * ((tf * (k1 + 1)) / (denom > 0 ? denom : 1));
        const cur = acc.get(id) || { score: 0, cnt: 0, last: -1 };
        cur.score += sc;
        if (cur.last !== qi) {
          cur.cnt++;
          cur.last = qi;
        }
        acc.set(id, cur);
      }
    };
    for (let qi = 0; qi < qtoks.length; qi++) {
      if (prefix && qi === qtoks.length - 1) {
        for (const [term] of refDf) {
          if (term.startsWith(qtoks[qi])) scoreTerm(term, qi);
        }
      } else {
        scoreTerm(qtoks[qi], qi);
      }
    }
    const out = [];
    for (const [id, v] of acc) {
      if (qm === 'and' && v.cnt < qtoks.length) continue;
      out.push([id, v.score]);
    }
    out.sort((x, y) => (y[1] !== x[1] ? y[1] - x[1] : x[0] - y[0]));
    return out.slice(0, limit);
  }

  function oracleSuggest(pfx, limit = 10) {
    const lp = pfx.toLowerCase();
    const out = [];
    for (const [term, df] of refDf) {
      if (df > 0 && term.startsWith(lp)) out.push([term, df]);
    }
    out.sort((x, y) => (y[1] !== x[1] ? y[1] - x[1] : x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0));
    return out.slice(0, limit);
  }

  const checkAllQueries = async (idx) => {
    const queries = [
      ['common_alpha common_beta', { mode: 'or', limit: 15 }],
      ['common_alpha common_beta common_gamma', { mode: 'and', limit: 20 }],
      ['common_alpha longsharedprefix_00', { mode: 'and', prefix: true, limit: 15 }],
      ['common_alpha longsharedprefix_00', { mode: 'or', prefix: true, limit: 15 }],
      ['longsharedprefix_01', { mode: 'and', prefix: true, limit: 10 }],
      ['tok_001', { mode: 'or', prefix: true, limit: 12 }],
      ['nonexistent_word common_alpha', { mode: 'and', limit: 10 }],
      ['the and of', { mode: 'or', limit: 10 }],
    ];
    for (const [q, opts] of queries) {
      const got = await idx.search(q, opts);
      const exp = oracleSearch(q, opts);
      a.eq(got.length, exp.length, `search(${q}, ${JSON.stringify(opts)}) len`);
      for (let i = 0; i < exp.length; i++) {
        a.eq(got[i][0], exp[i][0], `search(${q}) hit[${i}].docId`);
        a.ok(Math.abs(got[i][1] - exp[i][1]) < 1e-9, `search(${q}) hit[${i}].score`);
      }
    }
    const pfxs = ['', 'com', 'longsharedprefix_', 'longsharedprefix_00', 'tok_00', 'readded_', 'zzzz'];
    for (const p of pfxs) {
      const got = await idx.suggest(p, 12);
      const exp = oracleSuggest(p, 12);
      a.eq(got.length, exp.length, `suggest(${p}) len`);
      for (let i = 0; i < exp.length; i++) {
        a.eq(got[i][0], exp[i][0]);
        a.eq(got[i][1], exp[i][1]);
      }
    }
  };

  await checkAllQueries(inv);

  // Concurrent Promise.all readers (verifies zero data race on tsum[] under shared read lock!)
  const conc = await Promise.all([
    inv.search('common_alpha common_beta', { mode: 'and', limit: 10 }),
    inv.search('longsharedprefix_0', { mode: 'or', prefix: true, limit: 10 }),
    inv.suggest('longsharedprefix_', 10),
    inv.suggest('tok_00', 10),
  ]);
  a.ok(conc[0].length > 0 && conc[2].length > 0);

  // Compact & verify disk shrink + identical query results after compact + reopen
  await inv.persist({ full: false });
  const liveBefore = inv.mmapStats().liveParts;
  await inv.compact();
  await inv.persist({ full: true });
  a.eq(await inv.verify(), true);
  a.ok(inv.mmapStats().liveParts <= liveBefore, 'InvertedIndex compact reclaims parts');
  await checkAllQueries(inv);
  const invDisk = inv.mmapStats().isDisk;
  inv.close();

  if (invDisk) {
    const ro = InvertedIndex.open({ path: invPath, readOnly: true });
    await checkAllQueries(ro);
    ro.close();
  }
});

// 4. Interner: multi-part 80B SIMD SwissTable growth & rehash, empty + long strings, batch ops, clear, compact
t.test('4. Interner: multi-part SwissTable rehash, edge strings, batch ops, clear, compact', async (a) => {
  const dir = mkDir('intern_full');
  const inr = new M.Interner({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  const map = new Map();

  // Empty string, 1B, UTF-8, and large string (32KB)
  const edges = ['', 'x', 'αβγδεζηθ', 'L'.repeat(32768)];
  for (const s of edges) {
    const id = inr.intern(s);
    map.set(s, id);
    a.eq(inr.intern(s), id);
  }

  // Intern 12,000 strings -> triggers multi-partition hash growth (>8192 slots at 64K!) + multiple id/str parts
  const batch = [];
  for (let i = 0; i < 12000; i++) batch.push(`intern_key_${i}_${'z'.repeat(i % 24)}`);
  const ids = await inr.internMany(batch);
  a.eq(ids.length, batch.length);
  for (let i = 0; i < batch.length; i++) {
    map.set(batch[i], ids[i]);
  }
  a.eq(inr.size, map.size);

  // Verify lookupMany (hits + misses) and getMany
  const lkp = await inr.lookupMany(['', batch[0], 'missing_a', batch[11999], 'missing_b', edges[3]]);
  a.eq(lkp[0], map.get(''));
  a.eq(lkp[1], map.get(batch[0]));
  a.eq(lkp[2], -1);
  a.eq(lkp[3], map.get(batch[11999]));
  a.eq(lkp[4], -1);
  a.eq(lkp[5], map.get(edges[3]));

  const got = await inr.getMany([0, ids[5000], 9999999]);
  a.eq(got[0], '');
  a.eq(got[1], batch[5000]);
  a.eq(got[2], undefined);

  // Compact preserves all IDs & strings 1:1
  await inr.compact();
  await inr.persist({ full: true });
  a.eq(await inr.verify(), true);
  a.eq(inr.size, map.size);
  for (let i = 0; i < batch.length; i += 97) {
    a.eq(inr.lookup(batch[i]), ids[i]);
    a.eq(inr.get(ids[i]), batch[i]);
  }
  a.eq(inr.get(map.get(edges[3])), edges[3]);

  // Clear + re-intern + compact
  inr.clear();
  a.eq(inr.size, 0);
  a.eq(inr.lookup(batch[0]), undefined);
  a.eq(inr.intern('fresh'), 0);
  await inr.compact();
  await inr.persist({ full: false });
  const inrDisk = inr.mmapStats().isDisk;
  inr.close();

  if (inrDisk) {
    const ro = Interner.open({ path: dir, readOnly: true });
    a.eq(ro.size, 1);
    a.eq(ro.get(0), 'fresh');
    ro.close();
  }
});

// 5. SuffixArray: all bucket tiers (<512B bk=0, 1KB bk=1, >20KB bk=2, cache:false), UTF-8 surrogates & binary
t.test('5. SuffixArray: bk=0/1/2 tiers, cache:false, UTF-8 surrogates, binary Uint8Array, reopen', async (a) => {
  // Tier A: < 512B (bk=0) + UTF-8 multibyte + surrogate pair
  const sShort = 'héllo🌍world_héllo🌍_test';
  const sa0 = new M.SuffixArray({ path: mkDir('sa0'), text: sShort, partitionSize: 65536 });
  a.eq(sa0.length, sShort.length);
  a.eq(sa0.count('héllo🌍'), 2);
  const f0 = await sa0.find('🌍');
  a.eq(f0.length, 2);
  a.eq(f0[0], sShort.indexOf('🌍'));
  a.eq(f0[1], sShort.lastIndexOf('🌍'));
  sa0.close();

  // Tier B: 1024B (bk=1) and cache:false
  const sMed = 'abracadabra_mississippi_'.repeat(50);
  const sa1 = new M.SuffixArray({ path: mkDir('sa1'), text: sMed, partitionSize: 65536 });
  const saNoCache = new M.SuffixArray({ text: sMed, cache: false, partitionSize: 65536 });
  for (const pat of ['abra', 'ssi', 'cadabra', 'zzz', 'a', '']) {
    a.eq(sa1.count(pat), saNoCache.count(pat));
  }
  sa1.close();
  saNoCache.close();

  // Tier C: > 20KB (bk=2, meta-resident 2B bucket table in idx.mds!) + reopen
  const sBig = 'the_quick_brown_fox_jumps_over_the_lazy_dog_0123456789_'.repeat(450);
  const sa2Path = mkDir('sa2');
  const sa2 = new M.SuffixArray({ path: sa2Path, text: sBig, partitionSize: 65536, metaPartitionSize: 16384 });
  a.eq(sa2.count('fox'), 450);
  a.eq(sa2.count('quick_brown'), 450);
  a.eq(sa2.count('not_present'), 0);
  a.eq(sa2.count('x'), 450);
  const cm = await sa2.countMany(['fox', 'dog', 'lazy', 'nope', '0123456789']);
  a.eq(JSON.stringify([...cm]), JSON.stringify([450, 450, 450, 0, 450]));
  const lr = sa2.longestRepeat();
  a.ok(lr && lr.length >= sBig.length - 60);
  await sa2.persist({ full: true });
  a.eq(await sa2.verify(), true);
  const sa2Disk = sa2.mmapStats().isDisk;
  sa2.close();

  if (sa2Disk) {
    const ro2 = SuffixArray.open({ path: sa2Path, readOnly: true });
    a.eq(ro2.count('quick_brown'), 450);
    a.eq((await ro2.find('fox')).length, 450);
    ro2.close();
  }

  // Binary Uint8Array with embedded NULs
  const bin = new Uint8Array([0, 1, 2, 0, 1, 2, 255, 0, 1, 2]);
  const sab = new M.SuffixArray({ path: mkDir('sab'), text: bin, partitionSize: 65536 });
  a.eq(sab.length, bin.length);
  a.eq(sab.count(new Uint8Array([0, 1, 2])), 3);
  a.eq(JSON.stringify([...(await sab.find(new Uint8Array([0, 1, 2])))]), JSON.stringify([0, 3, 7]));
  const arr = await sab.array();
  const lcp = await sab.lcp();
  a.eq(arr.length, bin.length);
  a.eq(lcp.length, bin.length);
  sab.close();
});

// 6. SyntaxTree: multi-partition block-summary pruning, notUnderKind crossing block boundaries,
//    multi-kind selective ofKind fast path, subtreesJoin, equals, cross-partitionSize clone
t.test('6. SyntaxTree: multi-partition block-summary pruning, notUnderKind boundary, clone', async (a) => {
  // Build 40,000-node tree -> spans 3+ 64K partitions (u32_epp = 16368)!
  const N = 40000;
  const parent = new Uint32Array(N);
  const kind = new Uint16Array(N);
  const role = new Uint8Array(N);
  const value = new Uint32Array(N);
  const kinds = [];
  for (let i = 0; i < 80; i++) kinds.push(`K${i}`);
  const roles = ['none', 'lhs', 'rhs', 'body'];

  parent[0] = 0xffffffff;
  kind[0] = 0;
  role[0] = 0;
  value[0] = 0;

  // Create deep subtrees + a guaranteed preorder-straddling Guard subtree across u32_epp (16368):
  // - subtree 1 occupies preorder IDs 1..15999 (all in block 0, NO kind 76!)
  // - subtree 16000 (kind 78) has flat children 16001..16500 so it is ALREADY in preorder:
  //   id 16000 is in block 0 (< 16368), while its child 16410 (kind 76) is in block 1 (>= 16368)!
  for (let i = 1; i < N; i++) {
    if (i === 1 || i === 16501 || i === 32000) {
      parent[i] = 0;
      kind[i] = 77;
      role[i] = 3;
      value[i] = i;
    } else if (i === 16000) {
      parent[i] = 0;
      kind[i] = 78;
      role[i] = 1;
      value[i] = 999;
    } else if (i > 16000 && i <= 16500) {
      parent[i] = 16000;
      kind[i] = (i === 16400) ? 75 : (i === 16410) ? 76 : (1 + (i % 10));
      role[i] = i % 4;
      value[i] = (i === 16400) ? 777 : i % 50;
    } else if (i < 16000) {
      parent[i] = i - 1 < 5 ? 1 : (1 + ((i - 2) >> 2));
      kind[i] = (i % 500 === 0) ? 74 : (i % 700 === 0) ? 75 : (1 + (i % 12));
      role[i] = i % 4;
      value[i] = i % 100;
    } else if (i < 32000) {
      parent[i] = 16501 + ((i - 16502) >> 2);
      kind[i] = (i === 20000 || i === 25000) ? 74 : (20 + (i % 10));
      role[i] = i % 4;
      value[i] = i % 100;
    } else {
      parent[i] = 32000 + ((i - 32001) >> 2);
      kind[i] = (i === 35000) ? 76 : (30 + (i % 10));
      role[i] = i % 4;
      value[i] = i % 100;
    }
  }

  const astPath = mkDir('ast_multi');
  const ast = new M.SyntaxTree({
    path: astPath,
    partitionSize: 65536,
    metaPartitionSize: 16384,
    columns: { parent, kind, role, value },
    kinds,
    roles,
  });
  a.eq(ast.size, N);

  // Pull materialized columns for brute-force JS reference oracle
  const cKind = ast.column('kind');
  const cEnd = ast.column('end');
  const cDepth = ast.column('depth');
  const cRole = ast.column('role');
  const cVal = ast.column('value');

  function oracleFind(root, spec) {
    const kSet = spec.kind !== undefined
      ? new Set((Array.isArray(spec.kind) ? spec.kind : [spec.kind]).map((x) => (typeof x === 'string' ? kinds.indexOf(x) : x)))
      : null;
    const nuSet = spec.notUnderKind !== undefined
      ? new Set((Array.isArray(spec.notUnderKind) ? spec.notUnderKind : [spec.notUnderKind]).map((x) => (typeof x === 'string' ? kinds.indexOf(x) : x)))
      : null;
    const rSet = spec.role !== undefined
      ? new Set((Array.isArray(spec.role) ? spec.role : [spec.role]).map((x) => (typeof x === 'string' ? roles.indexOf(x) : x)))
      : null;
    const minD = spec.minDepth ?? 0;
    const maxD = spec.maxDepth ?? 0xffffffff;
    const lim = spec.limit ?? 0xffffffff;
    const end = cEnd[root];
    const baseD = cDepth[root];
    const out = [];
    for (let i = root; i < end && out.length < lim; i++) {
      if (i > root && nuSet && nuSet.has(cKind[i])) {
        i = cEnd[i] - 1;
        continue;
      }
      const rd = cDepth[i] - baseD;
      if (rd < minD || rd > maxD) continue;
      if (kSet && !kSet.has(cKind[i])) continue;
      if (rSet && !rSet.has(cRole[i])) continue;
      if (spec.value !== undefined && cVal[i] !== spec.value) continue;
      out.push(i);
    }
    return out;
  }

  // Compute exact block depth boundaries for block 1 ([16368..32736)) to test exact minDepth/maxDepth skip bounds
  let blk1MinD = 0xffffffff;
  let blk1MaxD = 0;
  for (let i = 16368; i < 32736 && i < N; i++) {
    if (cDepth[i] < blk1MinD) blk1MinD = cDepth[i];
    if (cDepth[i] > blk1MaxD) blk1MaxD = cDepth[i];
  }

  const specs = [
    { kind: 'K74' },
    { kind: ['K74', 'K75', 'K76'] }, // selective multi-kind fast path!
    { kind: ['K74', 'K75'], notUnderKind: 'K78' }, // block boundary + notUnderKind escape!
    { kind: 'K76', notUnderKind: 'K78' }, // block 0 is kind-disjoint from K76, but K78 escapes block 0 into block 1!
    { kind: 'K75', notUnderKind: 'K77' }, // entire K77 subtree skipped!
    { kind: ['K74', 'K75'], minDepth: 2, maxDepth: 6 },
    { minDepth: blk1MaxD }, // exact boundary minDepth == blk->max_depth in block scan!
    { maxDepth: blk1MinD }, // exact boundary maxDepth == blk->min_depth in block scan!
    { kind: 'K79' }, // rare miss -> all blocks pruned via kind_lo/kind_hi!
    { minDepth: 25 }, // deep miss -> all blocks pruned via max_depth!
    { role: ['lhs', 'body'], value: 777 },
    { kind: ['K20', 'K30'], limit: 15 },
    { kind: [] }, // empty kind array -> empty result
  ];
  for (const sp of specs) {
    const got = [...(await ast.findInSubtree(0, sp))];
    const exp = oracleFind(0, sp);
    a.eq(JSON.stringify(got), JSON.stringify(exp), `findInSubtree(${JSON.stringify(sp)})`);
  }

  // Cross-partitionSize clone (64K -> 256K) & structural equality
  const clonePath = mkDir('ast_clone');
  const cloned = await ast.clone({ path: clonePath, partitionSize: 262144, metaPartitionSize: 65536 });
  a.eq(await ast.equals(cloned), true);
  for (const sp of specs) {
    const got = [...(await cloned.findInSubtree(0, sp))];
    const exp = oracleFind(0, sp);
    a.eq(JSON.stringify(got), JSON.stringify(exp), `cloned.findInSubtree(${JSON.stringify(sp)})`);
  }
  await cloned.persist({ full: true });
  a.eq(await cloned.verify(), true);
  cloned.close();

  const roClone = SyntaxTree.open({ path: clonePath, readOnly: true });
  a.eq(await roClone.equals(ast), true);
  roClone.close();
  ast.close();
});

// 7. P10 disk corruption fail-closed (idx.mds & s00000000.part) + pure-JSON + prototype pollution + cross-class open
t.test('7. P10 corruption fail-closed, pure-JSON strictness, Object.prototype guard, cross-class open', async (a) => {
  // Object.prototype pollution MUST NOT affect Wave 5 constructors or query options
  Object.prototype.keys = 'bytes';
  Object.prototype.k1 = -999;
  Object.prototype.mode = 'invalid_mode';
  Object.prototype.prefix = 'not_a_bool';
  Object.prototype.cache = 'not_a_bool';
  Object.prototype.kind = 'K9999';
  try {
    const pt = new PatriciaTrie({});
    pt.set('hello', 1); // proves keys defaulted to 'string', ignoring Object.prototype.keys!
    a.eq(pt.get('hello'), 1);
    pt.close();

    const inv = new InvertedIndex({});
    inv.add(1, 'hello world');
    a.eq((await inv.search('hello', {})).length, 1);
    inv.close();

    const sa = new SuffixArray({ text: 'banana' });
    a.eq(sa.count('na'), 2);
    sa.close();
  } finally {
    delete Object.prototype.keys;
    delete Object.prototype.k1;
    delete Object.prototype.mode;
    delete Object.prototype.prefix;
    delete Object.prototype.cache;
    delete Object.prototype.kind;
  }

  // Strict pure-JSON checks: reject multi-arg, unknown keys, readOnly on ctor, functions
  a.throws(() => new Trie({ unknownFlag: 1 }));
  a.throws(() => new Trie({ readOnly: true }));
  a.throws(() => new Trie({}, {}));
  a.throws(() => new Trie(() => {}));
  a.throws(() => new PatriciaTrie({ keys: 'invalid' }));
  a.throws(() => new InvertedIndex({ k1: -1 }));
  a.throws(() => new InvertedIndex({ b: 1.5 }));
  a.throws(() => new Interner({ readOnly: true }));
  a.throws(() => new SuffixArray({ text: 'abc', cache: 123 }));
  a.throws(() => new SuffixArray(() => {}));

  // Cross-class open rejection
  const trDir = mkDir('xclass_tr');
  const tr = new Trie({ path: trDir });
  tr.insert('abc');
  await tr.persist({ full: true });
  tr.close();
  a.throws(() => Interner.open({ path: trDir }));
  a.throws(() => InvertedIndex.open({ path: trDir }));
  a.throws(() => SuffixArray.open({ path: trDir }));
  a.throws(() => SyntaxTree.open({ path: trDir }));

  // P10 corruption on BOTH idx.mds and s00000000.part for all 5 Wave 5 engines
  const makers = [
    ['Trie', Trie, async (d) => { const x = new Trie({ path: d }); x.insert('abcdef0123456789'); await x.persist({ full: true }); x.close(); }],
    ['InvIdx', InvertedIndex, async (d) => { const x = new InvertedIndex({ path: d }); x.add(1, 'hello world'); await x.persist({ full: true }); x.close(); }],
    ['Interner', Interner, async (d) => { const x = new Interner({ path: d }); x.intern('alpha'); await x.persist({ full: true }); x.close(); }],
    ['SuffixArray', SuffixArray, async (d) => { const x = new SuffixArray({ path: d, text: 'banana_bandana' }); await x.persist({ full: true }); x.close(); }],
    ['SyntaxTree', SyntaxTree, async (d) => {
      const x = new SyntaxTree({ path: d, columns: { parent: new Uint32Array([0xffffffff, 0]), kind: new Uint16Array([0, 1]) }, kinds: ['R', 'L'] });
      await x.persist({ full: true });
      x.close();
    }],
  ];

  for (const [label, Cls, mk] of makers) {
    for (const target of ['idx.mds', 's00000000.part']) {
      const d = mkDir(`corrupt_${label}_${target}`);
      await mk(d);
      const fp = new Path(`${d}/${target}`);
      const bytes = new Uint8Array(F.readBytes(fp));
      a.ok(bytes.length > 16, `${label}/${target} exists`);
      bytes[0] ^= 0xff;
      bytes[Math.min(bytes.length - 1, 72)] ^= 0xa5;
      F.writeFile(fp, bytes);
      if (target === 'idx.mds') {
        a.throws(() => Cls.open({ path: d }), /corrupt/i, `${label} rejects corrupt idx.mds`);
      } else {
        a.throws(() => Cls.open({ path: d }), /corrupt/i, `${label} rejects corrupt s00000000.part`);
      }
    }
  }
});

// 8. Wave 5 White-Box & Black-Box Audit Regressions
t.test('8. Wave 5 audit regressions: SA bk=2 NUL tail, Patricia deferred sweep, InvIdx stopwords/prefix, lone surrogates, detached TA', async (a) => {
  // WB #2: SuffixArray bk==2 false positive on 2-byte pattern ending in 0x00
  const saNul = new SuffixArray({ text: 'A'.repeat(16384), partitionSize: 65536 });
  a.eq(saNul.count('A\0'), 0);
  a.eq((await saNul.find('A\0')).length, 0);
  a.eq(saNul.count('AA'), 16383);
  saNul.close();
  const binNul = new Uint8Array(16384).fill(0x41);
  const saBin = new SuffixArray({ text: binNul, partitionSize: 65536 });
  a.eq(saBin.count(new Uint8Array([0x41, 0x00])), 0);
  a.eq((await saBin.find(new Uint8Array([0x41, 0x00]))).length, 0);
  saBin.close();

  // WB #3: PatriciaTrie deferred val_epoch sweep + recycled partition must NOT brick open()
  const ptRecDir = mkDir('pat_recycle');
  const ptR = new PatriciaTrie({ path: ptRecDir, partitionSize: 65536 });
  ptR.set('blob_key', 'B'.repeat(200));
  const inFlight = ptR.withPrefix('');
  a.eq(ptR.delete('blob_key'), true);
  await inFlight;
  for (let i = 0; i < 1600; i++) ptR.set(`inline_key_${String(i).padStart(5, '0')}`, i);
  await ptR.persist({ full: true });
  ptR.close();
  const ptRo = PatriciaTrie.open({ path: ptRecDir, readOnly: true });
  a.eq(ptRo.size, 1600);
  a.eq(ptRo.get('inline_key_01599'), 1599);
  ptRo.close();

  // BB #1: Oversized stopWords (>64KB on 64K partition) MUST throw, never silently drop
  const hugeStops = Array.from({ length: 3500 }, (_, i) => `stopword_entry_${String(i).padStart(5, '0')}`);
  a.throws(() => new InvertedIndex({ stopWords: hugeStops, partitionSize: 65536 }));

  // WB #12 / BB #2 + WB #13: InvertedIndex >128B suggest empty + prefix:true stopword & dedup exactness
  const invE = new InvertedIndex({ stopWords: ['the'] });
  invE.add(1, 'b'.repeat(128) + 'ALPHA');
  a.eq((await invE.suggest('b'.repeat(128) + 'ZZZZ', 10)).length, 0);
  invE.add(2, 'alphabet');
  invE.add(3, 'alpha alphabet');
  invE.add(4, 'apple');
  invE.add(5, 'applesauce');
  const hDup = await invE.search('alpha alpha', { mode: 'and', prefix: true, limit: 10 });
  a.eq(hDup.length, 1);
  a.eq(hDup[0][0], 3);
  const hStop = await invE.search('apple the', { mode: 'and', prefix: true, limit: 10 });
  a.eq(hStop.length, 1);
  a.eq(hStop[0][0], 4);
  invE.close();

  // BB #4: Detached Uint8Array value rejected by PatriciaTrie.set()
  const ptDet = new PatriciaTrie();
  const ab = new ArrayBuffer(16);
  const u8 = new Uint8Array(ab);
  ab.transfer();
  a.throws(() => ptDet.set('det', u8), TypeError);
  ptDet.close();

  // BB #5: Lone surrogate round-trip bijection in Interner, Trie, PatriciaTrie
  const inrS = new Interner();
  const sid1 = inrS.intern('\uD800');
  const sgot = inrS.get(sid1);
  a.eq(sgot, '\uD800');
  a.eq(inrS.lookup(sgot), sid1);
  inrS.close();

  const trS = new Trie();
  trS.insert('\uD800');
  const [tk] = await trS.keysWithPrefix('');
  a.eq(tk, '\uD800');
  a.eq(trS.has(tk), true);
  trS.close();

  const ptS = new PatriciaTrie();
  ptS.set('\uD800', '\uD800_val');
  a.eq(ptS.get('\uD800'), '\uD800_val');
  const [[pk, pv]] = await ptS.withPrefix('');
  a.eq(pk, '\uD800');
  a.eq(pv, '\uD800_val');
  ptS.close();

  // WB #4 / #6: Object.prototype.start & Array.prototype[0] setter immunity
  const saLR = new SuffixArray({ text: 'abcabc' });
  const inrP = new Interner();
  inrP.intern('hello');
  const astP = new SyntaxTree({
    columns: { parent: new Uint32Array([0xffffffff, 0]), kind: new Uint16Array([0, 1]), tok: new Uint32Array([0, 1]), tokEnd: new Uint32Array([2, 2]) },
    kinds: ['Root', 'Leaf'],
  });
  Object.defineProperty(Object.prototype, 'start', { configurable: true, set() { throw new Error('hijack_start'); } });
  Object.defineProperty(Array.prototype, 0, { configurable: true, set() { throw new Error('hijack_arr0'); } });
  try {
    const lr = saLR.longestRepeat();
    a.eq(lr.length, 3);
    a.eq((await inrP.getMany([0]))[0], 'hello');
    a.eq(astP.kinds[0], 'Root');
    a.eq(astP.span(0)[0], 0);
  } finally {
    delete Object.prototype.start;
    delete Array.prototype[0];
    saLR.close();
    inrP.close();
    astP.close();
  }

  // WB #14 / BB #6: strict non-string rejection on Trie, Interner, InvertedIndex
  const trN = new Trie();
  a.throws(() => trN.insert(123), TypeError);
  a.throws(() => trN.has(null), TypeError);
  trN.close();
  const inrN = new Interner();
  a.throws(() => inrN.intern(123), TypeError);
  a.throws(() => inrN.lookup({}), TypeError);
  inrN.close();
  const invN = new InvertedIndex();
  a.throws(() => invN.add(1, 123), TypeError);
  a.throws(() => invN.docFreq(123), TypeError);
  invN.close();
});

t.run();

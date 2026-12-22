#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

static int mds_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExport(ctx, m, "MIN_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MIN_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "MAX_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_MAX_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "DEFAULT_PARTITION_SIZE", JS_NewInt32(ctx, (int32_t)MDS_DEFAULT_PART_SIZE)) < 0)
        return -1;
    if (JS_SetModuleExport(ctx, m, "SLAB_SIZE", JS_NewInt32(ctx, (int32_t)MDS_SLAB_BYTES)) < 0)
        return -1;
    if (mds_btree_register(ctx, m) < 0)
        return -1;
    if (mds_sketch_register(ctx, m) < 0)
        return -1;
    if (mds_bitset_register(ctx, m) < 0)
        return -1;
    if (mds_flat_register(ctx, m) < 0)
        return -1;
    if (mds_csr_register(ctx, m) < 0)
        return -1;
    if (mds_spatial_register(ctx, m) < 0)
        return -1;
    if (mds_suffix_register(ctx, m) < 0)
        return -1;
    if (mds_rstar_register(ctx, m) < 0)
        return -1;
    if (mds_roaring_register(ctx, m) < 0)
        return -1;
    if (mds_trie_register(ctx, m) < 0)
        return -1;
    if (mds_xarray_register(ctx, m) < 0)
        return -1;
    if (mds_invidx_register(ctx, m) < 0)
        return -1;
    if (mds_graph_register(ctx, m) < 0)
        return -1;
    if (mds_hashds_register(ctx, m) < 0)
        return -1;
    if (mds_ring_topk_register(ctx, m) < 0)
        return -1;
    if (mds_linear_register(ctx, m) < 0)
        return -1;
    if (mds_heap_register(ctx, m) < 0)
        return -1;
    if (mds_ordered_register(ctx, m) < 0)
        return -1;
    if (mds_ranges_zset_register(ctx, m) < 0)
        return -1;
    if (mds_ast_register(ctx, m) < 0)
        return -1;
    return 0;
}

int js_nat_init_mmapds(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:mmapds", mds_init_module);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "MIN_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "MAX_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "DEFAULT_PARTITION_SIZE");
    JS_AddModuleExport(ctx, m, "SLAB_SIZE");
    JS_AddModuleExport(ctx, m, "BTree");
    JS_AddModuleExport(ctx, m, "BloomFilter");
    JS_AddModuleExport(ctx, m, "CountMinSketch");
    JS_AddModuleExport(ctx, m, "HyperLogLog");
    JS_AddModuleExport(ctx, m, "CuckooFilter");
    JS_AddModuleExport(ctx, m, "BitSet");
    JS_AddModuleExport(ctx, m, "Fenwick");
    JS_AddModuleExport(ctx, m, "SegTree");
    JS_AddModuleExport(ctx, m, "UnionFind");
    JS_AddModuleExport(ctx, m, "CSRGraph");
    JS_AddModuleExport(ctx, m, "KDTree");
    JS_AddModuleExport(ctx, m, "BKDTree");
    JS_AddModuleExport(ctx, m, "SuffixArray");
    JS_AddModuleExport(ctx, m, "RStarTree");
    JS_AddModuleExport(ctx, m, "RangeSet");
    JS_AddModuleExport(ctx, m, "TDigest");
    JS_AddModuleExport(ctx, m, "RoaringBitmap");
    JS_AddModuleExport(ctx, m, "Interner");
    JS_AddModuleExport(ctx, m, "Trie");
    JS_AddModuleExport(ctx, m, "PatriciaTrie");
    JS_AddModuleExport(ctx, m, "XArray");
    JS_AddModuleExport(ctx, m, "InvertedIndex");
    JS_AddModuleExport(ctx, m, "Graph");
    JS_AddModuleExport(ctx, m, "LRU");
    JS_AddModuleExport(ctx, m, "Multiset");
    JS_AddModuleExport(ctx, m, "Multimap");
    JS_AddModuleExport(ctx, m, "BiMap");
    JS_AddModuleExport(ctx, m, "Table");
    JS_AddModuleExport(ctx, m, "ConsistentHash");
    JS_AddModuleExport(ctx, m, "TopK");
    JS_AddModuleExport(ctx, m, "Deque");
    JS_AddModuleExport(ctx, m, "RingBuffer");
    JS_AddModuleExport(ctx, m, "List");
    JS_AddModuleExport(ctx, m, "Heap");
    JS_AddModuleExport(ctx, m, "MinMaxHeap");
    JS_AddModuleExport(ctx, m, "IndexedHeap");
    JS_AddModuleExport(ctx, m, "SortedSet");
    JS_AddModuleExport(ctx, m, "SortedMap");
    JS_AddModuleExport(ctx, m, "RBTree");
    JS_AddModuleExport(ctx, m, "WBTree");
    JS_AddModuleExport(ctx, m, "SkipList");
    JS_AddModuleExport(ctx, m, "OrderedMap");
    JS_AddModuleExport(ctx, m, "RangeMap");
    JS_AddModuleExport(ctx, m, "IntervalTree");
    JS_AddModuleExport(ctx, m, "ZSet");
    JS_AddModuleExport(ctx, m, "SyntaxTree");
    return 0;
}

#endif

MATCH (a:Module), (b:Module) WHERE a.cgid < b.cgid AND a.cgid > 0
MATCH p = SHORTEST 1 (a)-[:MOD_CALLS]->{1,4}(b)
MATCH q = SHORTEST 1 (b)-[:MOD_CALLS]->{1,4}(a)
RETURN [a.name, b.name, length(p), length(q)] AS k;

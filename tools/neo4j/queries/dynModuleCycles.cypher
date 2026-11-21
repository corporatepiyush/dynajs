MATCH (a:Module), (b:Module) WHERE a.cgid < b.cgid AND a.cgid > 0
MATCH p = SHORTEST 1 (a)-[:MOD_CALLS]->+(b)
MATCH q = SHORTEST 1 (b)-[:MOD_CALLS]->+(a)
RETURN [a.name + " <-> " + b.name] AS k;

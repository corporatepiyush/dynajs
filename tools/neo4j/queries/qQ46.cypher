MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(m:Memop) WHERE NOT f.isTest AND m.Fn IN ['memcpy','memmove','strncpy','strncat','snprintf']
AND coalesce(m.SizeBuf, '') <> '' AND m.SizeBuf <> coalesce(m.DstTail, '') AND NOT coalesce(m.Src, '') CONTAINS m.SizeBuf AND NOT m.SizeArg CONTAINS '*' AND NOT m.SizeArg CONTAINS '+'
RETURN [m.Fn, coalesce(m.Dst, ''), m.SizeArg, s.Name] AS k;

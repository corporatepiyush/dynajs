MATCH (s:Symbol)-[:HAS]->(m:Memop) WHERE m.Fn IN ['strncpy','strncat'] AND m.SizeArg CONTAINS 'sizeof' RETURN [s.Name, coalesce(m.Dst, ''), m.SizeArg] AS k;

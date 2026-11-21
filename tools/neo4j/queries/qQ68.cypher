MATCH (s:Symbol)-[:HAS]->(z:StructSize) WHERE z.TotalPad > 0 AND z.Exact = 1
RETURN [s.Name, z.TotalPad, CASE WHEN EXISTS { (s)-[:HAS]->(m:Memop) WHERE m.Fn IN ['memcpy','memmove','memset'] } THEN 1 ELSE 0 END] AS k;

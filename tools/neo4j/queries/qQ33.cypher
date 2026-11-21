MATCH (s:Symbol)-[:HAS]->(z:StructSize) WHERE z.Exact = 1 AND z.TotalSize >= 64 RETURN [s.Name, z.TotalSize] AS k;

MATCH (s:Symbol)-[:HAS]->(z:StructSize) WHERE z.Exact = 1 AND z.TotalSize >= 65 AND z.TotalSize <= 128 RETURN [s.Name, z.TotalSize, COUNT { (s)-[:HAS]->(:Layout) }] AS k;

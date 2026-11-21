MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(z:StructSize) WHERE z.Exact = 1 AND f.ext = 'h' RETURN [s.Name, z.TotalSize, COUNT { MATCH (x:File)-[:INCLUDES]->(f) RETURN DISTINCT x }] AS k;

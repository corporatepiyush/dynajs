MATCH (s:Symbol)-[:HAS]->(z:StructSize) WHERE z.Exact = 1 AND z.TotalPad > 0
OPTIONAL MATCH (s)-[:HAS]->(h:Hazard {Pattern: 'packed_size'})
RETURN [s.Name, z.TotalSize, z.TotalSize - CASE WHEN coalesce(h.N, 0) > 0 THEN h.N ELSE z.TotalSize END] AS k;

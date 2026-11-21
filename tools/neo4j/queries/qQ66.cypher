MATCH (s:Symbol)-[:HAS]->(l:Layout) WHERE l.InUnion = 0 AND l.Depth = 0 AND l.ByteOff >= 0 AND l.Exact = 1
WITH s, l.ByteOff / 64 AS line, count(l) AS n WHERE n >= 2 RETURN [s.Name, n, line] AS k;

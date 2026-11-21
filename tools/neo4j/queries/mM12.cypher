MATCH (s:Symbol)-[:HAS]->(l:Layout) WHERE s.Kind IN ['struct','union'] AND l.InUnion = 0 AND l.Depth = 0
WITH s, count(l) AS n, sum(CASE WHEN l.PtrDepth > 0 THEN 1 ELSE 0 END) AS p WHERE n >= 6 AND p * 100 / n >= 50 RETURN [s.Name, n, p] AS k;

MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.IsStatic = 0 AND s.IsGenerated = 0 AND s.FanIn > 0
OPTIONAL MATCH (c:Symbol)-[:CALLS]->(s) WITH s, count(DISTINCT c.FileID) AS n WHERE n <= 1 RETURN [s.Name, n] AS k;

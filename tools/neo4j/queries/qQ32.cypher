MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND NOT f.isTest AND (EXISTS { MATCH (o)-[:CALLS]->(s) WHERE o <> s } OR EXISTS { MATCH (s)-[:CALLS]->(o) WHERE o <> s })
CALL (s) { MATCH (c:Symbol)-[:CALLS*1..]->(s) WHERE c <> s RETURN count(DISTINCT c) AS n }
RETURN [s.Name, n] AS k;

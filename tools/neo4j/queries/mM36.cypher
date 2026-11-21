MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(a:Param) WHERE s.Kind = 'function' AND s.NRestrict = 0 AND NOT f.isTest AND a.IsRef = 1 AND coalesce(a.Type, '') <> ''
AND EXISTS { MATCH (s)-[:HAS]->(b:Param) WHERE b <> a AND b.IsRef = 1 AND b.Type = a.Type }
WITH s, count(a) AS n RETURN [s.Name, n] AS k;

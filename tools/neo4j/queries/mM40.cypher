MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(l:Local) WHERE s.Kind = 'function' AND NOT f.isTest
WITH s, count(l) AS n, sum(CASE WHEN l.HasInit = 0 THEN 1 ELSE 0 END) AS u WHERE u >= 3 RETURN [s.Name, n, u] AS k;

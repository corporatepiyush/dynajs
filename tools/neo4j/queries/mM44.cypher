MATCH (f:File)-[:DEFINES]->(s:Symbol), (m:Module {cgid: s.ModuleID}) WHERE s.Kind = 'function' AND s.NReturns > 0 AND NOT f.isTest
WITH m, count(s) AS n, sum(CASE WHEN (CASE WHEN s.RetNull > 0 THEN 1 ELSE 0 END) + (CASE WHEN s.RetNeg > 0 THEN 1 ELSE 0 END) + (CASE WHEN s.RetZero > 0 THEN 1 ELSE 0 END) >= 2 THEN 1 ELSE 0 END) AS mixed
WHERE n >= 8 RETURN [m.name, n, mixed] AS k;

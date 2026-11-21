MATCH (f:File)-[:DEFINES]->(s:Symbol)<-[c:CALLS]-(a:Symbol) WHERE s.Kind = 'function' AND NOT f.isTest AND a <> s
WITH s, count(DISTINCT a.ModuleID) AS n WHERE n > 5 RETURN [s.Name, n] AS k;

MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.FanIn = 0 AND NOT f.isTest
AND NOT EXISTS { MATCH (b:AddrTaken {Name: s.Name}) WHERE b.HasSym AND (s.IsStatic = 0 OR b.FileID = s.FileID) }
MATCH (a:AddrTaken {Name: s.Name}) WHERE NOT a.HasSym AND (s.IsStatic = 0 OR a.FileID = s.FileID)
WITH s, count(a) AS n, sum(CASE WHEN a.Kind = 'ref' THEN 1 ELSE 0 END) AS plain RETURN [s.Name, n, plain] AS k;

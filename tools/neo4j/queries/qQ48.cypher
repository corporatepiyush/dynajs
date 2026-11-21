MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.NGlobalWrite > 0 AND NOT f.isTest
RETURN [s.Name, s.NGlobalWrite, COUNT { (f)-[:HAS]->(g:Global) WHERE g.IsConst = 0 }] AS k;

MATCH (m:Module)
OPTIONAL MATCH (f:File)-[:HAS]->(g:Global {ModuleID: m.cgid}) WHERE g.IsConst = 0 AND NOT f.isTest
WITH m, count(g) AS a
OPTIONAL MATCH (f:File)-[:DEFINES]->(s:Symbol {ModuleID: m.cgid}) WHERE s.Kind = 'function' AND s.NGlobalWrite > 0 AND NOT f.isTest
WITH m, a, count(s) AS w, sum(coalesce(s.NGlobalWrite, 0)) AS ws WHERE a + w > 0 RETURN [m.name, a, w, ws] AS k;

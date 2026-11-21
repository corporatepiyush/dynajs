MATCH (f:File)-[:DEFINES]->(s:Symbol)
WITH f, sum(CASE WHEN s.Kind = 'function' THEN s.NExternalCalls ELSE 0 END) AS ec
WITH f, ec, COUNT { (f)-[:HAS]->(g:Global) WHERE g.IsStatic = 0 AND g.IsConst = 0 } AS eg
WHERE ec > 0 OR eg > 0 RETURN [substring(f.path, 4), eg, ec] AS k;

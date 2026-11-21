MATCH (s:Symbol)-[c:CALLS]->(t:Symbol) WHERE s.Kind = 'function' AND s.ModuleID > 0
WITH s, sum(CASE WHEN c.sameModule = 1 THEN 1 ELSE 0 END) AS own, collect(CASE WHEN c.sameModule = 0 THEN t.ModuleID END) AS cross
UNWIND cross AS mid WITH s, own, mid, count(*) AS n WHERE mid > 0 AND n >= 4 AND n >= 2 * own + 2
MATCH (m:Module {cgid: mid}) RETURN [s.Name, m.name, n, own] AS k;

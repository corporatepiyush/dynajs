MATCH (a:Symbol)-[:CALLS]->(c:Symbol) WHERE a.ModuleID > 0
MATCH (b:Symbol)-[:CALLS]->(c) WHERE b.ModuleID > 0 AND b.ID > a.ID AND b.ModuleID <> a.ModuleID
WITH a, b, count(c) AS n WHERE n >= 4 RETURN [a.Name, b.Name, n] AS k;

MATCH (c:Symbol)-[:CALLS]->(s:Symbol) WITH s, count(DISTINCT c.FileID) AS n WHERE n >= 8 RETURN [s.Name, n] AS k;

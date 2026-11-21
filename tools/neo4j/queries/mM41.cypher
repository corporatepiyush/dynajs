MATCH (s:Symbol)-[:HAS]->(l:Lock) WITH l.Name AS n, count(DISTINCT s) AS f, count(l) AS c, count(DISTINCT s.FileID) AS fs RETURN [n, f, c, fs] AS k;

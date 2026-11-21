MATCH (f:File)-[:HAS]->(i:Import {Kind: 'include'}) WITH f, sum(CASE WHEN i.IsRelative = 1 THEN 1 ELSE 0 END) AS u, count(i) AS n RETURN [substring(f.path, 4), u, n - u] AS k;

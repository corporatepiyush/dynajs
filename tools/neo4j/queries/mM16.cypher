MATCH (f:File)-[:HAS]->(c:Cfg) WHERE c.IsConfig = 1 WITH c.Expr AS e, count(c) AS n, count(DISTINCT f) AS fs RETURN [e, n, fs] AS k;

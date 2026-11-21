MATCH (s:Symbol)-[:HAS]->(a:Lock), (s)-[:HAS]->(b:Lock) WHERE a.Name <> b.Name AND a.Line < b.Line
WITH CASE WHEN a.Name < b.Name THEN a.Name ELSE b.Name END AS lo, CASE WHEN a.Name < b.Name THEN b.Name ELSE a.Name END AS hi, s, a.Name < b.Name AS fwd
WITH lo, hi, count(DISTINCT CASE WHEN fwd THEN s END) AS af, count(DISTINCT CASE WHEN NOT fwd THEN s END) AS bf WHERE af > 0 AND bf > 0 RETURN [lo, hi, af, bf] AS k;

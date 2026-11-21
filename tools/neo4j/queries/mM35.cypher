MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.Sloc >= 10 AND s.Cyclomatic >= 3 AND NOT f.isTest
WITH toString(s.Sloc) + '/' + toString(s.Cyclomatic) + '/' + toString(s.NParams) + '/' + toString(s.NCalls) AS sig, count(s) AS n WHERE n > 1 RETURN [sig, n] AS k;

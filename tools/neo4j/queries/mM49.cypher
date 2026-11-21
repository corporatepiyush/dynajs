MATCH (f:File)-[:DEFINES]->(:Symbol)-[:HAS]->(a:ApiUse) WITH f, a.NS AS ns, count(a) AS n RETURN [substring(f.path, 4), ns, n] AS k;

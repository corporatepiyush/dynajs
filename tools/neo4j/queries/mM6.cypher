MATCH (h:File) WHERE EXISTS { ()-[:INCLUDES]->(h) }
CALL (h) { MATCH p = (x:File)-[:INCLUDES*1..4]->(h) WHERE x <> h WITH x, min(length(p)) AS d RETURN count(x) AS n, min(d) AS md }
RETURN [substring(h.path, 4), n, md] AS k;

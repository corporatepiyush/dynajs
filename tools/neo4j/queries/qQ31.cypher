MATCH (h:File)<-[:INCLUDES]-(x:File) WITH h, count(DISTINCT x) AS by
WHERE EXISTS { (h)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' } AND NOT EXISTS { (h)-[:DEFINES]->(:Symbol)<-[:CALLS]-() }
RETURN [substring(h.path, 4), by] AS k;

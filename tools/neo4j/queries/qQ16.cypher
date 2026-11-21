MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.NAlloc > 0 AND s.NFree = 0 AND NOT f.isTest RETURN [s.Name, s.NAlloc] AS k;

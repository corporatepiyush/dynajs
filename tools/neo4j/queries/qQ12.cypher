MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE NOT f.isTest AND s.NConcurrency > 0 AND EXISTS { (s)-[:HAS]->(:Hazard {Category: 'reentrancy'}) } RETURN [s.Name] AS k;

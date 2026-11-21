MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.IsStatic = 0 AND s.FanIn = 0
AND NOT EXISTS { MATCH (s)-[:HAS]->(:AddrTaken) } AND NOT EXISTS { (:AddrTaken {Name: s.Name}) } RETURN [s.Name] AS k;

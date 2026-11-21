MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.IsStatic = 1 AND s.FanIn = 0
AND NOT EXISTS { MATCH (a:AddrTaken {Name: s.Name}) WHERE a.FileID = s.FileID OR f.ext STARTS WITH 'h' } RETURN [s.Name] AS k;

MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.FanIn >= 3 AND NOT f.isTest AND s.IsTest = 0
AND NOT EXISTS { MATCH (t:File)-[:DEFINES]->(c:Symbol)-[:CALLS]->(s) WHERE t.isTest OR c.IsTest = 1 } RETURN [s.Name, s.FanIn] AS k;

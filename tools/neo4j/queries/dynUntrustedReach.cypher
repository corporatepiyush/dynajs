MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.NIO > 0 MATCH (s)-[:CALLS*0..]->(t) RETURN DISTINCT [t.Name] AS k, t.ID AS id;

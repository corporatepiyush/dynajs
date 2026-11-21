MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.IsVariadic = 1 AND s.NVariadicFmt > 0 AND NOT f.isTest RETURN [s.Name, s.NVariadicFmt] AS k;

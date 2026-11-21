MATCH (f:File)-[:HAS]->(d:Decl) WHERE NOT EXISTS { MATCH (s:Symbol {Name: d.Name}) WHERE s.Kind = 'function' AND (s.IsStatic = 0 OR s.FileID = d.FileID) } RETURN [d.Name, d.Line] AS k;

MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.IsStatic = 0 AND s.IsInline = 0 AND f.ext = 'c' AND NOT EXISTS { (d:Decl {Name: s.Name}) } RETURN [s.Name, s.FanIn] AS k;

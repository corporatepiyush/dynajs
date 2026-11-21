MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.IsStatic = 0 AND s.IsInline = 0 AND f.ext = 'c' AND EXISTS { MATCH (h:File)-[:HAS]->(:Decl {Name: s.Name}) WHERE h.ext = 'h' }
RETURN [s.Name, s.FanIn, COUNT { (:Decl {Name: s.Name}) }] AS k;

MATCH (:File)-[:HAS]->(g:Global) WHERE g.IsConst = 0 AND (g.IsStatic = 0 OR g.HasInit = 0) RETURN [g.Name] AS k;

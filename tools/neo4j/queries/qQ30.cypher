MATCH (:File)-[:HAS]->(g:Global) WHERE g.IsStatic = 0 AND g.IsConst = 0 RETURN [g.Name] AS k;

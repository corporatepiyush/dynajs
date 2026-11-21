MATCH (f:File)-[:HAS]->(g:Global) WHERE g.IsConst = 0 AND g.IsAtomic = 0 AND g.IsVolatile = 0 AND NOT f.isTest RETURN [g.Name, g.PtrDepth] AS k;

MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(a:Alloc) WHERE NOT f.isTest AND coalesce(a.SizeExpr, '') <> '' AND NOT a.SizeExpr CONTAINS 'sizeof' RETURN [a.SizeExpr, s.Name] AS k;

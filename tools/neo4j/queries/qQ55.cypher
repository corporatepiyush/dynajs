MATCH (s:Symbol)-[:HAS]->(a:Alloc) WHERE a.SizeExpr CONTAINS 'strlen' AND NOT a.SizeExpr CONTAINS '+' RETURN [s.Name, a.SizeExpr] AS k;

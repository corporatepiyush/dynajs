MATCH (a:Symbol)-[:CALLS]->(b:Symbol) WHERE a.ID < b.ID AND EXISTS { (b)-[:CALLS]->(a) } RETURN [a.Name, b.Name] AS k;

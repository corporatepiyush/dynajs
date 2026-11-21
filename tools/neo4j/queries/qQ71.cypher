MATCH (f:File) WHERE f.ext = 'h' AND f.path STARTS WITH 'src/' AND f.module IS NOT NULL AND NOT EXISTS { (f)-[:HAS]->(c:Cfg {Directive: 'ifndef'}) WHERE c.Line <= 12 }
RETURN [substring(f.path, 4), COUNT { (f)-[:HAS]->(:Import) }, COUNT { ()-[:INCLUDES]->(f) }] AS k;

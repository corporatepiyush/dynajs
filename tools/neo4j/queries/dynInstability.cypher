MATCH (m:Module) WHERE m.cgid > 0 RETURN [m.name, COUNT { (m)<-[:MOD_CALLS]-(x:Module) WHERE x.cgid > 0 }, COUNT { (m)-[:MOD_CALLS]->(x:Module) WHERE x.cgid > 0 }] AS k;

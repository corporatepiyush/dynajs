MATCH (h:Hazard {Category: 'discard'}) WITH h.Pattern AS nm, sum(h.N) AS n
MATCH (f:File)-[:DEFINES]->(s:Symbol {Name: nm}) WHERE s.Kind = 'function' AND n > 0 AND NOT f.isTest
AND COUNT { (o:Symbol {Name: nm}) WHERE o.Kind = 'function' } = 1
AND trim(coalesce(s.ReturnType, '')) <> '' AND trim(s.ReturnType) <> 'void' AND NOT trim(s.ReturnType) ENDS WITH ' void'
RETURN [s.Name, n] AS k;

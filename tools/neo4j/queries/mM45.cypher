MATCH (f:File)-[:HAS]->(d:Decl) WHERE f.ext = 'c' WITH f, collect(d.Name) AS names WHERE size(names) >= 3
UNWIND names AS nm
WITH f, size(names) AS n, nm, EXISTS { MATCH (h:File)-[:HAS]->(:Decl {Name: nm}) WHERE h.ext = 'h' } AS inh
WITH f, n, count(DISTINCT CASE WHEN inh THEN nm END) AS c RETURN [substring(f.path, 4), n, c] AS k;

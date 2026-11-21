MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.NErrno > 0
OPTIONAL MATCH (s)-[:HAS]->(h:Hazard) WHERE h.Category IN ['io','stdio','alloc','memory'] WITH s, sum(coalesce(h.N, 0)) AS n RETURN [s.Name, s.NErrno, n] AS k;

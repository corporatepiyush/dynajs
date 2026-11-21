MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND coalesce(s.Signature, '') <> '' AND s.IsGenerated = 0
WITH s.Name AS n, count(DISTINCT s.Signature) AS sigs, count(DISTINCT f) AS files WHERE sigs > 1 RETURN [n, sigs, files] AS k;

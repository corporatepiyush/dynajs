MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(h:Hazard) WHERE h.Pattern IN ['atoi','atol','atoll','atof','strtol','strtoll','strtoul','strtoull','strtod','strtof','strtoimax','strtoumax'] AND NOT f.isTest AND (s.NIO > 0 OR s.NStdio > 0)
WITH s, sum(h.N) AS n RETURN [s.Name, n] AS k;

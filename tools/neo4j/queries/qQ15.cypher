MATCH (f:File)-[:DEFINES]->(s:Symbol)-[:HAS]->(h:Hazard) WHERE h.Pattern IN ['printf','fprintf','sprintf','snprintf','vprintf','vfprintf','vsprintf','vsnprintf','syslog'] AND NOT f.isTest
WITH s, sum(h.N) AS n RETURN [s.Name, n] AS k;

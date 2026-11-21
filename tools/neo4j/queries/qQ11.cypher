MATCH (f:File)-[:DEFINES]->(s:Symbol) WHERE s.Kind = 'function' AND s.FanIn = 0 AND s.IsPublic = 0 AND s.IsTest = 0 AND s.IsEntrypoint = 0 AND s.IsGenerated = 0 AND NOT f.isTest
AND NOT EXISTS { MATCH (a:AddrTaken {Name: s.Name}) WHERE s.IsStatic = 0 OR a.FileID = s.FileID OR f.ext STARTS WITH 'h' }
RETURN [s.Name, s.Sloc] AS k;

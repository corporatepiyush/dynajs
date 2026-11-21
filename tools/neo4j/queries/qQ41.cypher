MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.FanIn = 0 AND s.IsTest = 0
MATCH (a:AddrTaken {Name: s.Name}) WHERE a.HasSym AND (s.IsStatic = 0 OR a.FileID = s.FileID)
WITH s, count(a) AS n RETURN [s.Name, n] AS k;

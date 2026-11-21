MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.Sloc >= 20
WITH [s.Sloc, s.Cyclomatic, s.NParams, s.NReturns, s.NBranches] AS shape, collect(s) AS l WHERE size(l) > 1
UNWIND l AS a UNWIND l AS b WITH a, b WHERE a.ID < b.ID AND a.FileID <> b.FileID
RETURN [count(*), count(DISTINCT a)] AS k, a.ModuleID AS m;

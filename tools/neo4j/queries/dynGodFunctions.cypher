MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.Sloc >= 300 AND s.Cyclomatic >= 25 RETURN [s.Name, s.Sloc, s.Cyclomatic] AS k;

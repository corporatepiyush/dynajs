MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.Sloc <= 10 AND s.FanOut = 1 AND s.Cyclomatic <= 2 AND s.FanIn >= 2 AND s.IsStatic = 0 RETURN [s.Name, s.FanIn] AS k;

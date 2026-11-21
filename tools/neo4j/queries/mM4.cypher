MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.direct + s.x1 + s.x2 + s.x3 >= 8 RETURN [s.Name, s.direct + s.x1 + s.x2 + s.x3, s.direct] AS k;

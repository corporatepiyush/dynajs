MATCH (s:Symbol), (m:Module {cgid: s.ModuleID}) WHERE s.Kind = 'function' WITH m, count(s) AS n, sum(s.NFnptrCalls) AS f, sum(s.NUnresolvedCalls) AS u RETURN [m.name, n, f, u] AS k;

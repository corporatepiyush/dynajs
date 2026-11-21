MATCH (s:Symbol), (m:Module {cgid: s.ModuleID}) WHERE s.NEpoll + s.NUring + s.NKqueue > 0 WITH m, count(s) AS n RETURN [m.name, n] AS k;

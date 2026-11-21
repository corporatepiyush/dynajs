MATCH (s:Symbol) WHERE s.Kind = 'function' AND s.Name CONTAINS '_' AND NOT s.Name STARTS WITH '_'
WITH s.FileID AS f, split(s.Name, '_')[0] + '_' AS pr, collect(s) AS syms, count(s) AS n
ORDER BY n DESC, pr DESC
WITH f, collect({pr: pr, n: n, syms: syms}) AS l WHERE l[0].n >= 3
UNWIND l[1..] AS o UNWIND o.syms AS s RETURN [s.Name, l[0].pr, l[0].n] AS k;

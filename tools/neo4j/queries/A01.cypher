MATCH (c:Call) WHERE c.path STARTS WITH 'src/' AND c.name IN ['alloca','__builtin_alloca'] RETURN DISTINCT c.path + ':' + toString(c.line) AS k;

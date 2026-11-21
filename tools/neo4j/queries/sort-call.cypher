MATCH (c:Call) WHERE c.path STARTS WITH 'src/' AND c.name =~ '\\w*qsort\\w*' RETURN DISTINCT c.path + ':' + toString(c.line) AS k;

MATCH p = (a:File)-[:INCLUDES]->{2,8}(a) WHERE a.ext = 'h' RETURN DISTINCT [length(p)] AS k;

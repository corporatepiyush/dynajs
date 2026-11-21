MATCH (f:File)-[:DEFINES]->(:Symbol)-[:HAS]->(h:Hazard {Category: 'alloc'})
WITH f, sum(CASE WHEN h.Pattern IN ['malloc','calloc','realloc','free','aligned_alloc','posix_memalign','memalign','valloc','reallocarray','strdup','strndup'] THEN h.N ELSE 0 END) AS libc, sum(h.N) AS total
WHERE libc > 0 AND total - libc > 0 RETURN [substring(f.path, 4), libc, total - libc] AS k;

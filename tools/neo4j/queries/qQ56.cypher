MATCH (s:Symbol)-[:HAS]->(h:Hazard) WHERE h.Category IN ['io','stdio']
WITH s, sum(CASE WHEN h.Pattern IN ['open','openat','creat','fopen','fdopen','opendir','socket','accept','accept4','mmap','popen','tmpfile'] THEN h.N ELSE 0 END) AS o,
 sum(CASE WHEN h.Pattern IN ['close','fclose','closedir','munmap','pclose','shutdown'] THEN h.N ELSE 0 END) AS c
WHERE o > c RETURN [s.Name, o, c] AS k;

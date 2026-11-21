MATCH (s:Symbol)-[:HAS]->(h:Hazard) WHERE h.Pattern IN ['system','popen','execve','execl','execlp','execvp','execv','fork','posix_spawn','posix_spawnp','vfork','wordexp','dlopen','dlmopen','mktemp','tmpnam','tempnam','access'] AND s.IsGenerated = 0
RETURN [s.Name, h.Pattern, h.N] AS k;

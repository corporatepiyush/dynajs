MATCH (g:Goto) WHERE g.path STARTS WITH "src/" MATCH (t:Label {fid: g.fid, name: g.name}) WHERE t.pre < g.pre RETURN DISTINCT g.path + ":" + toString(t.line) AS k;

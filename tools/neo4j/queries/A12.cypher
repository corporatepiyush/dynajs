MATCH (c:Call) WHERE c.path STARTS WITH "src/" AND NOT c.path STARTS WITH "src/fuzz/" AND c.name IN ["socket","accept","pipe","socketpair"] AND NOT EXISTS { (c)-[:CHILD]->({i: 0})-[:REFERS]->() }
AND NOT EXISTS { MATCH (x:Ident) WHERE x.fid = c.fid AND x.name IS NOT NULL AND toLower(x.name) CONTAINS "cloexec" } RETURN DISTINCT c.path + ":" + toString(c.line) AS k;

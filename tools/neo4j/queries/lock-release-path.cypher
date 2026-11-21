MATCH (a:Acq) WHERE EXISTS { MATCH p = ANY SHORTEST (a)(()-[:FLOW]->(y WHERE NOT y:Rel))+(e:Exit) } MATCH (f:FuncDef {fid: a.fid}) RETURN DISTINCT [f.name, f.path, a.line] AS k;

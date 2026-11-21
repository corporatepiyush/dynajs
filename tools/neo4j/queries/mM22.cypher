MATCH (s:Symbol)-[:BODY]->(f:FuncDef) WHERE s.NGotos > 3 RETURN [s.Name, COUNT { MATCH (g:Goto) WHERE g.fid = f.fid AND g.pre >= 0 }] AS k;

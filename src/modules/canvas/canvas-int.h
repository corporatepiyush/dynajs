#ifndef DYNA_CANVAS_INT_H
#define DYNA_CANVAS_INT_H

#include "dynajs.h"
#include "core/dyn-canvask.h"

extern JSClassID g_dommatrix_ro_cid;
extern JSClassID g_dommatrix_cid;
extern JSClassID g_dompoint_ro_cid;
extern JSClassID g_dompoint_cid;
extern JSClassID g_domrect_ro_cid;
extern JSClassID g_domrect_cid;
extern JSClassID g_domquad_cid;

int canvas_install_geom_globals(JSContext* ctx, JSValueConst global);
int canvas_extract_mat(JSContext* ctx, JSValueConst val, canvask_mat_t* out);
JSValue canvas_new_dommatrix(JSContext* ctx, const canvask_mat_t* m, int readonly);

#endif

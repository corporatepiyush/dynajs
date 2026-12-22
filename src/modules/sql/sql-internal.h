#ifndef SQL_MODULE_INTERNAL_H
#define SQL_MODULE_INTERNAL_H

#include "dyna-nat.h"
#include "dyna-arg.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQL)

#include "core/dyn-sqlk.h"

void* sqlo_realloc(void* ud, void* p, size_t n);
int sqlo_word(JSContext* ctx, JSValueConst v, const char* const* words, int n, const char* msg);
JSValue sqlo_copy_bytes(JSContext* ctx, JSValueConst v);
int sqlo_is_expr(JSValueConst v);
const sqlk_node_t* sqlo_node_of(JSValueConst v);
JSValue sqlo_make_raw(JSContext* ctx, const char* s, size_t n);

JSValue sql_diff_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue sql_migration_checksum(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue sql_introspect_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue sql_migrate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue sql_rollback(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue sql_sync_schema(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

#endif
#endif

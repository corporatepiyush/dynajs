#ifndef DYNA_COMPILE_H
#define DYNA_COMPILE_H

#include <stddef.h>
#include <stdint.h>
#include "dynajs.h"
#include "core/dyn-importmap.h"

typedef JSValue (*dyna_compile_eval_fn)(JSContext* ctx, const char* src,
    size_t len, const char* filename, int eval_flags);

typedef struct DynaBundleMod {
    char* name;
    uint8_t* bc;
    size_t bc_len;
} DynaBundleMod;

typedef struct DynaBundleEdge {
    char* from;
    char* spec;
    char* to;
} DynaBundleEdge;

typedef struct DynaBundleAsset {
    char* name;
    uint8_t* data;
    size_t data_len;
} DynaBundleAsset;

typedef struct DynaBundle {
    DynaBundleMod* mods;
    uint32_t count;
    uint32_t entry_idx;
    DynaBundleEdge* edges;
    uint32_t edge_count;
    DynaBundleAsset* assets;
    uint32_t asset_count;
} DynaBundle;

typedef struct DynaCompileOpts {
    const char* target_exe;
    const char* const* asset_specs;
    size_t asset_spec_count;
} DynaCompileOpts;

int dyna_self_exe_path(const char* argv0, char* out, size_t cap);

int dyna_find_core_runtime(const char* self_exe, char* out, size_t cap);

int dyna_bundle_probe_exe(const char* exe_path, DynaBundle* out,
    char* err, size_t err_cap);

void dyna_bundle_free(DynaBundle* b);

void dyna_bundle_set_active(const DynaBundle* b);

const DynaBundle* dyna_bundle_get_active(void);

const DynaBundleAsset* dyna_bundle_find_asset(const DynaBundle* b, const char* name);

char* dyna_bundle_module_normalize(JSContext* ctx, const char* base_name,
    const char* name, void* opaque);

JSModuleDef* dyna_bundle_module_loader(JSContext* ctx,
    const char* module_name, void* opaque, JSValueConst attributes);

int dyna_compile_executable(JSContext* ctx,
    const char* self_exe,
    const char* entry_path,
    const char* out_path,
    const dyn_importmap_t* import_map,
    const DynaCompileOpts* opts,
    dyna_compile_eval_fn eval_fn,
    char* err, size_t err_cap);

typedef struct DynaLockfile DynaLockfile;

DynaLockfile* dyna_lockfile_new(const char* lock_path, int write_mode,
    char* err, size_t err_cap);

void dyna_lockfile_free(DynaLockfile* lf);

int dyna_lockfile_check_or_record(DynaLockfile* lf, const char* file_path,
    const uint8_t* data, size_t len, char* err, size_t err_cap);

int dyna_lockfile_save(const DynaLockfile* lf, char* err, size_t err_cap);

#endif

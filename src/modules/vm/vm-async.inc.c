// Asynchronous evaluation: a fiber runs the guest on a pool thread when the realm calls back into no host code.

enum { VMJ_SRC, VMJ_SCRIPT, VMJ_CALL };
enum { VMA_EVAL, VMA_MODULE, VMA_STATS, VMA_CALL };

typedef struct {
    JSValue self, script, signal, listener;
    DynResource* res;
    VmRealm* r;
    int kind, module, stats, inline_run;
    char *src, *fname, *callee;
    size_t srclen;
    uint8_t* args;
    size_t argsn;
    int argc;
    uint8_t* out;
    size_t outn;
    VmFail fail;
    int failed;
    double wall_ms, cpu_ms;
    int64_t t0_ns;
} VmJob;

static int64_t vm_cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void vm_job_free(VmJob* j)
{
    free(j->src);
    free(j->fname);
    free(j->callee);
    free(j->args);
    free(j->out);
    free(j);
}

// Plain object of the module's exports: a namespace object itself cannot be cloned.
static JSValue vm_namespace_plain(JSContext* g, JSModuleDef* m)
{
    JSValue ns = JS_GetModuleNamespace(g, m), o;
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    if (JS_IsException(ns))
        return ns;
    o = JS_NewObject(g);
    if (JS_IsException(o) || JS_GetOwnPropertyNames(g, &tab, &n, ns, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        JS_FreeValue(g, ns);
        JS_FreeValue(g, o);
        return JS_EXCEPTION;
    }
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetProperty(g, ns, tab[i].atom);
        if (JS_IsException(v) || JS_SetProperty(g, o, tab[i].atom, v) < 0) {
            JS_FreePropertyEnum(g, tab, n);
            JS_FreeValue(g, ns);
            JS_FreeValue(g, o);
            return JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(g, tab, n);
    JS_FreeValue(g, ns);
    return o;
}

// Runs pending jobs, settles a promise result, optionally swaps in a module's exports, and serializes the value out.
static int vm_settle_bytes(VmRealm* r, JSValue v, JSModuleDef* mod, uint8_t** out, size_t* outn, VmFail* f)
{
    JSContext* g = r->ctx;
    size_t n;
    uint8_t* buf;
    if (!JS_IsException(v)) {
        for (;;) {
            JSContext* c;
            int k = JS_ExecutePendingJob(r->rt, &c);
            if (k < 0) {
                JS_FreeValue(g, v);
                v = JS_EXCEPTION;
                break;
            }
            if (k == 0)
                break;
        }
    }
    if (!JS_IsException(v) && (int)JS_PromiseState(g, v) >= 0) {
        JSPromiseStateEnum st = JS_PromiseState(g, v);
        JSValue pr = JS_PromiseResult(g, v);
        JS_FreeValue(g, v);
        if (st == JS_PROMISE_FULFILLED)
            v = pr;
        else if (st == JS_PROMISE_REJECTED) {
            JS_Throw(g, pr);
            v = JS_EXCEPTION;
        } else {
            JS_FreeValue(g, pr);
            f->kind = VM_FAIL_PENDING;
            return -1;
        }
        if (!JS_IsException(v) && mod) {
            JS_FreeValue(g, v);
            v = vm_namespace_plain(g, mod);
        }
    } else if (!JS_IsException(v) && mod) {
        JS_FreeValue(g, v);
        v = vm_namespace_plain(g, mod);
    }
    if (!JS_IsException(v) && r->stop) {
        JS_FreeValue(g, v);
        v = JS_EXCEPTION;
    }
    if (!JS_IsException(v)) {
        buf = JS_WriteObject(g, &n, v, JS_WRITE_OBJ_REFERENCE);
        JS_FreeValue(g, v);
        if (buf && n > r->max_bridge) {
            js_free(g, buf);
            f->kind = VM_FAIL_CODE;
            f->code = "VM_BRIDGE_LIMIT";
            snprintf(f->msg, sizeof f->msg, "value is larger than maxBridgeBytes");
            return -1;
        }
        if (buf) {
            *out = malloc(n ? n : 1);
            if (*out)
                memcpy(*out, buf, n);
            js_free(g, buf);
            if (!*out) {
                f->kind = VM_FAIL_CODE;
                f->code = "VM_MEMORY_LIMIT";
                snprintf(f->msg, sizeof f->msg, "no memory for the result");
                return -1;
            }
            *outn = n;
            return 0;
        }
    }
    vm_fail_describe(r, f);
    return -1;
}

static JSValue vm_job_call_guest(VmRealm* r, VmJob* j, VmFail* f)
{
    JSContext* g = r->ctx;
    JSValue gl = JS_GetGlobalObject(g), fn, args, v;
    fn = JS_IsException(gl) ? gl : JS_GetPropertyStr(g, gl, j->callee);
    JS_FreeValue(g, gl);
    if (JS_IsException(fn))
        return fn;
    if (!JS_IsFunction(g, fn)) {
        JS_FreeValue(g, fn);
        f->kind = VM_FAIL_TYPE;
        snprintf(f->msg, sizeof f->msg, "%.200s is not a function in the realm", j->callee);
        return JS_EXCEPTION;
    }
    args = JS_ReadObject(g, j->args, j->argsn, JS_READ_OBJ_REFERENCE);
    if (JS_IsException(args)) {
        JS_FreeValue(g, fn);
        return args;
    }
    v = vm_call_with(g, fn, args, j->argc);
    JS_FreeValue(g, args);
    JS_FreeValue(g, fn);
    return v;
}

// The pure-guest part of a job: touches only the guest runtime and C memory, so it may run on a pool thread.
static int vm_core_run(VmJob* j)
{
    VmRealm* r = j->r;
    JSContext* g = r->ctx;
    JSValue v = JS_UNDEFINED, fv;
    JSModuleDef* mod = NULL;
    const char* src = j->src;
    size_t srclen = j->srclen;
    int64_t cpu0 = vm_cpu_ns();
    j->fail.kind = VM_FAIL_CODE;
    if (j->kind == VMJ_CALL)
        v = vm_job_call_guest(r, j, &j->fail);
    else if (j->kind == VMJ_SCRIPT) {
        fv = JS_ReadObject(g, (const uint8_t*)j->src, j->srclen, JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(fv) && j->module) {
            if (JS_VALUE_GET_TAG(fv) != JS_TAG_MODULE) {
                JS_FreeValue(g, fv);
                fv = JS_ThrowTypeError(g, "the bytecode is not a module");
            } else
                mod = JS_VALUE_GET_PTR(fv);
        }
        v = JS_IsException(fv) ? fv : JS_EvalFunction(g, fv);
    } else if (j->module) {
        fv = JS_Eval(g, src, srclen, j->fname, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        r->compile_fail = JS_IsException(fv);
        if (!JS_IsException(fv))
            mod = JS_VALUE_GET_PTR(fv);
        v = JS_IsException(fv) ? fv : JS_EvalFunction(g, fv);
    } else {
        fv = JS_Eval(g, src, srclen, j->fname, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        r->compile_fail = JS_IsException(fv);
        v = JS_IsException(fv) ? fv : JS_EvalFunction(g, fv);
    }
    if (j->fail.kind == VM_FAIL_TYPE && JS_IsException(v))
        j->failed = 1;
    else
        j->failed = vm_settle_bytes(r, v, mod, &j->out, &j->outn, &j->fail) < 0;
    j->cpu_ms = (double)(vm_cpu_ns() - cpu0) / 1e6;
    return j->failed;
}

static JSValue vm_job_stats(JSContext* ctx, VmJob* j, JSValue value)
{
    VmRealm* r = j->r;
    JSValue o = JS_NewObject(ctx), st = JS_NewObject(ctx);
    double peak = r->mem.peak > r->base ? (double)(r->mem.peak - r->base) : 0;
    if (JS_IsException(o) || JS_IsException(st) || JS_DefinePropertyValueStr(ctx, st, "wallMs", JS_NewFloat64(ctx, j->wall_ms), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "cpuMs", JS_NewFloat64(ctx, j->cpu_ms), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "peakMemoryBytes", JS_NewFloat64(ctx, peak), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, st, "hostCalls", JS_NewFloat64(ctx, (double)r->host_calls), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, st);
        JS_FreeValue(ctx, value);
        return JS_EXCEPTION;
    }
    // a failed define has already freed the value it was given
    if (JS_DefinePropertyValueStr(ctx, o, "value", value, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, st);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "stats", st, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

// The abort listener: stops the guest at its next poll if the job is still running.
static JSValue vm_abort_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    VmRealm* r = dyn_res_peek(data[0], vm_realm_class_id);
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (r && r->busy)
        r->stop = VM_STOP_ABORT;
    return JS_UNDEFINED;
}

static void vm_job_unlisten(JSContext* ctx, VmJob* j)
{
    if (JS_IsObject(j->listener) && !JS_HasUncatchableException(ctx)) {
        int had_exc = JS_HasException(ctx);
        JSValue saved = had_exc ? JS_GetException(ctx) : JS_UNDEFINED;
        JSValue rm = JS_GetPropertyStr(ctx, j->signal, "removeEventListener"), a[2];
        if (!JS_IsException(rm) && JS_IsFunction(ctx, rm)) {
            a[0] = JS_NewString(ctx, "abort");
            a[1] = j->listener;
            JS_FreeValue(ctx, JS_Call(ctx, rm, j->signal, 2, (JSValueConst*)a));
            JS_FreeValue(ctx, a[0]);
        }
        JS_FreeValue(ctx, rm);
        if (JS_HasException(ctx) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        if (had_exc) {
            if (JS_HasUncatchableException(ctx))
                JS_FreeValue(ctx, saved);
            else
                JS_Throw(ctx, saved);
        }
    }
    JS_FreeValue(ctx, j->listener);
    j->listener = JS_UNDEFINED;
}

static JSValue vm_job_result(JSContext* ctx, VmJob* j)
{
    VmRealm* r = j->r;
    JSValue v;
    if (j->failed) {
        if (j->fail.kind == VM_FAIL_ABORTED && JS_IsObject(j->signal)) {
            JSValue reason = JS_GetPropertyStr(ctx, j->signal, "reason");
            return JS_IsException(reason) ? reason : JS_Throw(ctx, reason);
        }
        if (j->fail.kind == VM_FAIL_TYPE)
            return JS_ThrowTypeError(ctx, "%s", j->fail.msg);
        if (j->fail.kind == VM_FAIL_PENDING)
            return JS_ThrowTypeError(ctx, "dyna:vm: the result is a pending promise");
        return vm_fail_throw(ctx, &j->fail);
    }
    v = JS_ReadObject(ctx, j->out, j->outn, JS_READ_OBJ_REFERENCE);
    if (JS_IsException(v) || !j->stats)
        return v;
    j->wall_ms = (double)(vm_now_ns() - j->t0_ns) / 1e6;
    (void)r;
    return vm_job_stats(ctx, j, v);
}

static JSValue vm_job_entry(JSContext* ctx, void* arg)
{
    VmJob* j = arg;
    VmRealm* r = j->r;
    JSValue out;
    JS_SwapStackFrame(JS_GetRuntime(ctx), NULL);
    r->host = ctx;
    if (vm_stack_headroom(r) < 0) {
        j->failed = 1;
        j->fail.kind = VM_FAIL_CODE;
        j->fail.code = "VM_STACK_OVERFLOW";
        snprintf(j->fail.msg, sizeof j->fail.msg, "not enough host stack is left to run the guest");
    } else if (j->inline_run)
        (void)vm_core_run(j);
    else
        (void)DYN_OFFLOAD_CPU(vm_core_run(j));
    vm_job_unlisten(ctx, j);
    r->busy = 0;
    j->res->async_users--;
    out = JS_HasUncatchableException(ctx) ? JS_EXCEPTION : vm_job_result(ctx, j);
    JS_FreeValue(ctx, j->self);
    JS_FreeValue(ctx, j->script);
    JS_FreeValue(ctx, j->signal);
    vm_job_free(j);
    return out;
}

static char* vm_dup_bytes(const char* s, size_t n)
{
    char* p = malloc(n + 1);
    if (p) {
        memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

// The async eval family and call(): validated on the caller's side, then run by a fiber.
static JSValue vm_realm_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const keys_eval[] = { "filename", "timeoutMs", "maxOps", "module", "signal" };
    static const char* const keys_mod[] = { "filename", "timeoutMs", "maxOps", "signal" };
    DynResource* res = dyn_res_get(ctx, this_val, vm_realm_class_id);
    VmRealm* r = res ? res->native : NULL;
    JSValueConst opts = magic == VMA_CALL ? JS_UNDEFINED : argc > 1 ? argv[1] : JS_UNDEFINED;
    VmJob* j;
    const char* s = NULL;
    size_t n = 0;
    double tmo, ops;
    JSValue p;
    if (!r)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (r->busy)
        return JS_ThrowTypeError(ctx, "Realm: the realm is already running");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, magic == VMA_CALL ? "Realm.call: fnName must be a string" : "Realm: code must be a string or a Script");
    j = calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->self = j->script = j->signal = j->listener = JS_UNDEFINED;
    j->res = res;
    j->r = r;
    j->kind = VMJ_SRC;
    j->stats = magic == VMA_STATS;
    j->module = magic == VMA_MODULE;
    tmo = (double)r->timeout_ms;
    ops = (double)r->cfg_ops;
    if (magic == VMA_CALL) {
        int i;
        JSValue arr;
        if (dyn_arg_str(ctx, argv[0], "Realm.call", "fnName", &s, &n))
            goto fail;
        j->kind = VMJ_CALL;
        j->callee = vm_dup_bytes(s, n);
        JS_FreeCString(ctx, s);
        if (!j->callee) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        j->argc = argc - 1;
        arr = JS_NewArray(ctx);
        for (i = 0; !JS_IsException(arr) && i < j->argc; i++) {
            if (JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_DupValue(ctx, argv[i + 1])) < 0) {
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
            }
        }
        if (JS_IsException(arr))
            goto fail;
        j->args = JS_WriteObject(ctx, &j->argsn, arr, JS_WRITE_OBJ_REFERENCE);
        JS_FreeValue(ctx, arr);
        if (!j->args)
            goto fail;
        if (j->argsn > r->max_bridge) {
            js_free(ctx, j->args);
            j->args = NULL;
            vm_throw(ctx, "VM_BRIDGE_LIMIT", "value is larger than maxBridgeBytes");
            goto fail;
        }
        {
            // The host's own allocation is freed with free(): copy out of the engine allocator.
            uint8_t* own = malloc(j->argsn ? j->argsn : 1);
            if (!own) {
                JS_ThrowOutOfMemory(ctx);
                js_free(ctx, j->args);
                j->args = NULL;
                goto fail;
            }
            memcpy(own, j->args, j->argsn);
            js_free(ctx, j->args);
            j->args = own;
        }
    } else {
        VmScript* sc = NULL;
        JSValue fv;
        if (JS_IsObject(argv[0])) {
            sc = dyn_res_native(ctx, argv[0], vm_script_class_id);
            if (!sc)
                goto fail;
            j->kind = VMJ_SCRIPT;
            j->src = vm_dup_bytes((const char*)sc->img + VM_IMAGE_HEAD, sc->plen);
            j->srclen = sc->plen;
            if (!j->src) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            if (magic == VMA_MODULE && !(sc->flags & VM_FLAG_MODULE)) {
                JS_ThrowTypeError(ctx, "Realm.evalModule: the Script is not a module");
                goto fail;
            }
            j->module = (sc->flags & VM_FLAG_MODULE) != 0;
        } else {
            if (dyn_arg_str(ctx, argv[0], "Realm.evalAsync", "code", &s, &n))
                goto fail;
            j->src = vm_dup_bytes(s, n);
            j->srclen = n;
            JS_FreeCString(ctx, s);
            if (!j->src) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
        }
        if (!JS_IsUndefined(opts)) {
            if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, magic == VMA_MODULE ? keys_mod : keys_eval, magic == VMA_MODULE ? countof(keys_mod) : countof(keys_eval))
                || vm_opt_num(ctx, opts, "timeoutMs", 1, 86400000, 1, tmo, &tmo) || vm_opt_num(ctx, opts, "maxOps", 0, 9007199254740991.0, 1, ops, &ops)) {
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "Realm: options must be an object");
                goto fail;
            }
            fv = JS_GetPropertyStr(ctx, opts, "filename");
            if (JS_IsException(fv))
                goto fail;
            if (!JS_IsUndefined(fv)) {
                int bad = dyn_arg_str(ctx, fv, "Realm.evalAsync", "filename", &s, &n);
                if (!bad) {
                    j->fname = vm_dup_bytes(s, n);
                    JS_FreeCString(ctx, s);
                }
                JS_FreeValue(ctx, fv);
                if (bad)
                    goto fail;
            } else
                JS_FreeValue(ctx, fv);
            if (magic != VMA_MODULE) {
                fv = JS_GetPropertyStr(ctx, opts, "module");
                if (JS_IsException(fv))
                    goto fail;
                if (!JS_IsUndefined(fv) && !JS_IsBool(fv)) {
                    JS_FreeValue(ctx, fv);
                    JS_ThrowTypeError(ctx, "Realm.evalAsync: module must be a boolean");
                    goto fail;
                }
                if (JS_IsBool(fv))
                    j->module = j->kind == VMJ_SCRIPT ? j->module : JS_ToBool(ctx, fv);
                JS_FreeValue(ctx, fv);
            }
            j->signal = JS_GetPropertyStr(ctx, opts, "signal");
            if (JS_IsException(j->signal))
                goto fail;
            if (!JS_IsUndefined(j->signal) && !JS_IsObject(j->signal)) {
                JS_ThrowTypeError(ctx, "Realm.evalAsync: signal must be an AbortSignal");
                goto fail;
            }
        }
        if (!j->fname && !(j->fname = vm_dup_bytes("<vm>", 4))) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }
    if (JS_IsObject(j->signal)) {
        JSValue ab = JS_GetPropertyStr(ctx, j->signal, "aborted");
        int aborted;
        if (JS_IsException(ab))
            goto fail;
        aborted = JS_ToBool(ctx, ab);
        JS_FreeValue(ctx, ab);
        if (aborted) {
            JSValue reason = JS_GetPropertyStr(ctx, j->signal, "reason");
            if (!JS_IsException(reason))
                JS_Throw(ctx, reason);
            goto fail;
        }
    }
    j->self = JS_DupValue(ctx, this_val);
    if (JS_IsObject(j->signal)) {
        JSValue add = JS_GetPropertyStr(ctx, j->signal, "addEventListener"), a[3], opt;
        JSValue data = j->self;
        if (JS_IsException(add))
            goto fail;
        if (!JS_IsFunction(ctx, add)) {
            JS_FreeValue(ctx, add);
            JS_ThrowTypeError(ctx, "Realm.evalAsync: signal must be an AbortSignal");
            goto fail;
        }
        j->listener = JS_NewCFunctionData(ctx, vm_abort_listener, 0, 0, 1, (JSValueConst*)&data);
        opt = JS_NewObject(ctx);
        a[0] = JS_NewString(ctx, "abort");
        a[1] = j->listener;
        a[2] = opt;
        if (!JS_IsException(opt))
            JS_SetPropertyStr(ctx, opt, "once", JS_TRUE);
        JS_FreeValue(ctx, JS_Call(ctx, add, j->signal, 3, (JSValueConst*)a));
        JS_FreeValue(ctx, a[0]);
        JS_FreeValue(ctx, opt);
        JS_FreeValue(ctx, add);
        if (JS_HasException(ctx))
            goto fail;
    }
    // Re-check busy and inline_run after all user getters and signal.addEventListener callbacks have finished.
    if (r->busy) {
        JS_ThrowTypeError(ctx, "Realm: the realm is already running");
        goto fail;
    }
    j->inline_run = r->nfn > 0 || r->console_mode == VM_CON_FN || r->mod_mode == VM_MOD_FN;
    j->t0_ns = vm_now_ns();
    r->busy = 1;
    res->async_users++;
    vm_arm(r, (int64_t)tmo, (uint64_t)ops);
    r->mem.peak = r->mem.used;
    p = dyn_fiber_start(ctx, vm_job_entry, j);
    if (JS_IsException(p)) {
        r->busy = 0;
        res->async_users--;
        goto fail;
    }
    return p;
fail:
    vm_job_unlisten(ctx, j);
    JS_FreeValue(ctx, j->self);
    JS_FreeValue(ctx, j->script);
    JS_FreeValue(ctx, j->signal);
    vm_job_free(j);
    return JS_EXCEPTION;
}

// ---- RealmPool ----

static JSClassID vm_pool_class_id;

typedef struct {
    JSRuntime* rt;
    JSValue* realms;
    int* uses;
    unsigned char* busy;
    int size, max_uses;
    double recycle_bytes;
    JSValue realm_opts, on_init;
    JSValue *waiters, *drains;
    size_t wait_head, nwait, capwait, ndrain, capdrain;
    uint64_t completed, recycled;
    int active, closing;
} VmPool;

typedef struct {
    JSValue self, code, opts;
    int stats;
} VmPoolJob;

static void vm_pool_dispose(void* native)
{
    VmPool* p = native;
    int i;
    size_t k;
    if (!p)
        return;
    for (i = 0; i < p->size; i++)
        JS_FreeValueRT(p->rt, p->realms[i]);
    for (k = 0; k < p->nwait; k++)
        JS_FreeValueRT(p->rt, p->waiters[(p->wait_head + k) & (p->capwait - 1)]);
    for (k = 0; k < p->ndrain; k++)
        JS_FreeValueRT(p->rt, p->drains[k]);
    JS_FreeValueRT(p->rt, p->realm_opts);
    JS_FreeValueRT(p->rt, p->on_init);
    free(p->realms);
    free(p->uses);
    free(p->busy);
    free(p->waiters);
    free(p->drains);
    free(p);
}

static void vm_pool_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    VmPool* p = dyn_res_peek(val, vm_pool_class_id);
    int i;
    size_t k;
    if (!p)
        return;
    for (i = 0; i < p->size; i++)
        JS_MarkValue(rt, p->realms[i], mark_func);
    for (k = 0; k < p->nwait; k++)
        JS_MarkValue(rt, p->waiters[(p->wait_head + k) & (p->capwait - 1)], mark_func);
    for (k = 0; k < p->ndrain; k++)
        JS_MarkValue(rt, p->drains[k], mark_func);
    JS_MarkValue(rt, p->realm_opts, mark_func);
    JS_MarkValue(rt, p->on_init, mark_func);
}

static JSValue vm_pool_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "size", "maxUsesPerRealm", "recycleAboveBytes", "realm", "onInit" };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    double size = 4, uses = 100, rec = 0;
    JSValue ro = JS_UNDEFINED, oi = JS_UNDEFINED;
    VmPool* p;
    int i;
    if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, keys, countof(keys)) || vm_opt_num(ctx, opts, "size", 1, 256, 0, size, &size)
        || vm_opt_num(ctx, opts, "maxUsesPerRealm", 1, 1e9, 0, uses, &uses) || vm_opt_num(ctx, opts, "recycleAboveBytes", 0, 4294967296.0, 1, rec, &rec)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "RealmPool: options must be an object");
        return JS_EXCEPTION;
    }
    ro = JS_GetPropertyStr(ctx, opts, "realm");
    oi = vm_get_next(ctx, opts, "onInit");
    if (JS_IsException(ro) || JS_IsException(oi) || (!JS_IsUndefined(ro) && !JS_IsObject(ro)) || (!JS_IsUndefined(oi) && !JS_IsFunction(ctx, oi))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "RealmPool: realm must be an object and onInit a function");
        JS_FreeValue(ctx, ro);
        JS_FreeValue(ctx, oi);
        return JS_EXCEPTION;
    }
    p = calloc(1, sizeof *p);
    if (p) {
        p->size = (int)size;
        p->realms = calloc((size_t)p->size, sizeof *p->realms);
        p->uses = calloc((size_t)p->size, sizeof *p->uses);
        p->busy = calloc((size_t)p->size, 1);
    }
    if (!p || !p->realms || !p->uses || !p->busy) {
        if (p) {
            free(p->realms);
            free(p->uses);
            free(p->busy);
            free(p);
        }
        JS_FreeValue(ctx, ro);
        JS_FreeValue(ctx, oi);
        return JS_ThrowOutOfMemory(ctx);
    }
    p->rt = JS_GetRuntime(ctx);
    p->max_uses = (int)uses;
    p->recycle_bytes = rec;
    p->realm_opts = ro;
    p->on_init = oi;
    for (i = 0; i < p->size; i++)
        p->realms[i] = JS_UNDEFINED;
    return dyn_res_wrap(ctx, new_target, vm_pool_class_id, p, vm_pool_dispose);
}

// Waits (inside the fiber) for an idle slot; slots are handed out in arrival order.
static int vm_pool_acquire(JSContext* ctx, VmPool* p)
{
    for (;;) {
        int i;
        JSValue fns[2], pr, v;
        for (i = 0; i < p->size; i++) {
            if (!p->busy[i]) {
                p->busy[i] = 1;
                return i;
            }
        }
        pr = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(pr))
            return -1;
        if (p->nwait == p->capwait) {
            size_t nc = p->capwait ? p->capwait * 2 : 8, k;
            JSValue* nw = malloc(nc * sizeof *nw);
            if (!nw) {
                JS_FreeValue(ctx, pr);
                JS_FreeValue(ctx, fns[0]);
                JS_FreeValue(ctx, fns[1]);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (k = 0; k < p->nwait; k++)
                nw[k] = p->waiters[(p->wait_head + k) & (p->capwait - 1)];
            free(p->waiters);
            p->waiters = nw;
            p->wait_head = 0;
            p->capwait = nc;
        }
        p->waiters[(p->wait_head + p->nwait) & (p->capwait - 1)] = fns[0];
        p->nwait++;
        JS_FreeValue(ctx, fns[1]);
        v = dyn_fiber_await(ctx, pr);
        if (JS_IsException(v))
            return -1;
        JS_FreeValue(ctx, v);
    }
}

static void vm_pool_wake(JSContext* ctx, VmPool* p)
{
    JSValue fn;
    if (p->nwait == 0 || JS_HasUncatchableException(ctx))
        return;
    fn = p->waiters[p->wait_head];
    p->wait_head = (p->wait_head + 1) & (p->capwait - 1);
    p->nwait--;
    JS_FreeValue(ctx, JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL));
    JS_FreeValue(ctx, fn);
    if (JS_HasException(ctx) && !JS_HasUncatchableException(ctx))
        dyn_exc_drop(ctx);
}

// A slot's realm, created on first use and initialised by onInit (which may return a promise).
static JSValue vm_pool_realm(JSContext* ctx, VmPool* p, int idx)
{
    JSValue proto, ctor, realm, v;
    if (!JS_IsUndefined(p->realms[idx]))
        return JS_DupValue(ctx, p->realms[idx]);
    proto = JS_GetClassProto(ctx, vm_realm_class_id);
    ctor = JS_IsException(proto) ? proto : JS_GetPropertyStr(ctx, proto, "constructor");
    JS_FreeValue(ctx, proto);
    if (JS_IsException(ctor))
        return ctor;
    realm = JS_CallConstructor(ctx, ctor, JS_IsUndefined(p->realm_opts) ? 0 : 1, (JSValueConst*)&p->realm_opts);
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(realm))
        return realm;
    if (JS_IsFunction(ctx, p->on_init)) {
        v = JS_Call(ctx, p->on_init, JS_UNDEFINED, 1, (JSValueConst*)&realm);
        if (!JS_IsException(v) && JS_PromiseState(ctx, v) >= 0)
            v = dyn_fiber_await(ctx, v);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, realm);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
    }
    p->realms[idx] = JS_DupValue(ctx, realm);
    return realm;
}

// After a run: retire the realm when it hit its use count, grew past the threshold or failed, then hand the slot on.
static void vm_pool_release(JSContext* ctx, VmPool* p, int idx, int failed)
{
    VmRealm* r = JS_IsUndefined(p->realms[idx]) ? NULL : dyn_res_peek(p->realms[idx], vm_realm_class_id);
    int retire = failed || ++p->uses[idx] >= p->max_uses;
    if (r && !retire && p->recycle_bytes > 0) {
        JS_RunGC(r->rt);
        retire = (double)(r->mem.used > r->base ? r->mem.used - r->base : 0) > p->recycle_bytes;
    }
    if (retire && !JS_IsUndefined(p->realms[idx])) {
        JS_FreeValue(ctx, p->realms[idx]);
        p->realms[idx] = JS_UNDEFINED;
        p->uses[idx] = 0;
        p->recycled++;
    }
    p->completed++;
    p->busy[idx] = 0;
    vm_pool_wake(ctx, p);
}

static JSValue vm_pool_entry(JSContext* ctx, void* arg)
{
    VmPoolJob* j = arg;
    DynResource* res = JS_GetOpaque(j->self, vm_pool_class_id);
    VmPool* p = res->native;
    JSValue realm, pr, v = JS_EXCEPTION, args[2], *drains = NULL, exc = JS_UNDEFINED;
    size_t nd = 0, k;
    int idx, have_exc = 0;
    JS_SwapStackFrame(JS_GetRuntime(ctx), NULL);
    idx = vm_pool_acquire(ctx, p);
    if (idx >= 0) {
        realm = vm_pool_realm(ctx, p, idx);
        if (!JS_IsException(realm)) {
            args[0] = j->code;
            args[1] = j->opts;
            pr = vm_realm_async(ctx, realm, JS_IsUndefined(j->opts) ? 1 : 2, (JSValueConst*)args, j->stats ? VMA_STATS : VMA_EVAL);
            v = JS_IsException(pr) ? pr : dyn_fiber_await(ctx, pr);
            JS_FreeValue(ctx, realm);
        }
        // The failure waits aside: waking the next run calls into JS, which would replace a pending exception.
        if (JS_IsException(v) && !JS_HasUncatchableException(ctx)) {
            exc = JS_GetException(ctx);
            have_exc = 1;
        }
        vm_pool_release(ctx, p, idx, JS_IsException(v));
    } else if (JS_IsException(v) && !JS_HasUncatchableException(ctx)) {
        exc = JS_GetException(ctx);
        have_exc = 1;
    }
    p->active--;
    res->async_users--;
    if (p->closing && p->active == 0) {
        drains = p->drains;
        nd = p->ndrain;
        p->drains = NULL;
        p->ndrain = 0;
        for (k = 0; k < nd; k++) {
            if (!JS_HasUncatchableException(ctx)) {
                JSValue cr = JS_Call(ctx, drains[k], JS_UNDEFINED, 0, NULL);
                if (JS_IsException(cr) && !JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                else
                    JS_FreeValue(ctx, cr);
            }
            JS_FreeValue(ctx, drains[k]);
        }
        free(drains);
        if (!JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, dyn_res_close_method(ctx, j->self, 0, NULL));
            if (JS_HasException(ctx) && !JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
        }
    }
    JS_FreeValue(ctx, j->self);
    JS_FreeValue(ctx, j->code);
    JS_FreeValue(ctx, j->opts);
    free(j);
    if (JS_HasUncatchableException(ctx)) {
        if (have_exc)
            JS_FreeValue(ctx, exc);
        if (!JS_IsException(v))
            JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    if (have_exc)
        return JS_Throw(ctx, exc);
    return v;
}

static JSValue vm_pool_run(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    DynResource* res = dyn_res_get(ctx, this_val, vm_pool_class_id);
    VmPool* p = res ? res->native : NULL;
    VmPoolJob* j;
    JSValue pr;
    if (!p)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (p->closing)
        return vm_throw(ctx, "VM_CLOSED", "the pool is closing");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "RealmPool.run: code must be a string or a Script");
    j = calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->self = JS_DupValue(ctx, this_val);
    j->code = JS_DupValue(ctx, argv[0]);
    j->opts = argc > 1 ? JS_DupValue(ctx, argv[1]) : JS_UNDEFINED;
    j->stats = magic;
    p->active++;
    res->async_users++;
    pr = dyn_fiber_start(ctx, vm_pool_entry, j);
    if (JS_IsException(pr)) {
        p->active--;
        res->async_users--;
        JS_FreeValue(ctx, j->self);
        JS_FreeValue(ctx, j->code);
        JS_FreeValue(ctx, j->opts);
        free(j);
    }
    return pr;
}

// close(): stops accepting runs, resolves once the queued and running ones are done, then frees every realm.
static JSValue vm_pool_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = JS_GetOpaque(this_val, vm_pool_class_id);
    VmPool* p = res ? res->native : NULL;
    JSValue fns[2], pr;
    (void)argc;
    (void)argv;
    if (!res)
        return JS_ThrowTypeError(ctx, "RealmPool.close: not a RealmPool");
    pr = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(pr))
        return pr;
    if (res->closed || !p) {
        JSValue cr = JS_Call(ctx, fns[0], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(cr)) {
            JS_FreeValue(ctx, pr);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            return cr;
        }
        JS_FreeValue(ctx, cr);
    } else if (p->active == 0) {
        JSValue c = dyn_res_close_method(ctx, this_val, 0, NULL);
        if (JS_IsException(c)) {
            JS_FreeValue(ctx, pr);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            return c;
        }
        JS_FreeValue(ctx, c);
        JSValue cr = JS_Call(ctx, fns[0], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(cr)) {
            JS_FreeValue(ctx, pr);
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            return cr;
        }
        JS_FreeValue(ctx, cr);
    } else {
        p->closing = 1;
        if (p->ndrain == p->capdrain) {
            size_t nc = p->capdrain ? p->capdrain * 2 : 4;
            JSValue* nd = realloc(p->drains, nc * sizeof *nd);
            if (!nd) {
                JS_FreeValue(ctx, pr);
                JS_FreeValue(ctx, fns[0]);
                JS_FreeValue(ctx, fns[1]);
                return JS_ThrowOutOfMemory(ctx);
            }
            p->drains = nd;
            p->capdrain = nc;
        }
        p->drains[p->ndrain++] = JS_DupValue(ctx, fns[0]);
    }
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return pr;
}

static JSValue vm_pool_stats(JSContext* ctx, JSValueConst this_val)
{
    VmPool* p = dyn_res_native(ctx, this_val, vm_pool_class_id);
    JSValue o;
    int i, busy = 0;
    if (!p)
        return JS_EXCEPTION;
    for (i = 0; i < p->size; i++)
        busy += p->busy[i] != 0;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "size", JS_NewInt32(ctx, p->size), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "busy", JS_NewInt32(ctx, busy), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "queued", JS_NewFloat64(ctx, (double)p->nwait), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "completed", JS_NewFloat64(ctx, (double)p->completed), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "recycled", JS_NewFloat64(ctx, (double)p->recycled), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

#include "libc-internal.h"

#ifdef USE_WORKER
static const char dyn_worker_pool_boot[] =
    "const P = Worker.parent;\n"
    "P.onmessage = async (e) => {\n"
    "  const m = e.data;\n"
    "  let reply;\n"
    "  try {\n"
    "    let fn;\n"
    "    if (m.src === undefined) fn = (await import(m.script)).default;\n"
    "    else {\n"
    "      try { fn = (0, eval)('(' + m.src + ')'); }\n"
    "      catch (e) {\n"
    "        if (!(e instanceof SyntaxError)) throw e;\n"
    "        const o = (0, eval)('({' + m.src + '})');\n"
    "        fn = o[Reflect.ownKeys(o)[0]];\n"
    "      }\n"
    "    }\n"
    "    if (typeof fn !== 'function') throw new TypeError('WorkerPool: the task is not a function');\n"
    "    reply = { id: m.id, ok: true, value: await fn(...m.args) };\n"
    "  } catch (err) {\n"
    "    const obj = err !== null && typeof err === 'object';\n"
    "    reply = { id: m.id, ok: false, error: { name: obj ? String(err.name) : 'Error', message: obj ? String(err.message) : String(err), stack: obj ? String(err.stack || '') : '' } };\n"
    "  }\n"
    "  try {\n"
    "    P.postMessage(reply);\n"
    "  } catch (err) {\n"
    "    P.postMessage({ id: m.id, ok: false, error: { name: 'DataCloneError', message: 'WorkerPool: the result cannot be cloned: ' + String(err && err.message), stack: '' } });\n"
    "  }\n"
    "};\n"
    ;

static const char dyn_worker_pool_src[] =
    "(function (W, BOOT) {\n"
    "  'use strict';\n"
    "  const MAX_SIZE = 256;\n"
    "  function int(v, name, lo, hi, dflt) {\n"
    "    if (v === undefined) return dflt;\n"
    "    if (typeof v !== 'number' || !Number.isInteger(v)) throw new TypeError('WorkerPool: ' + name + ' must be an integer');\n"
    "    if (v < lo || v > hi) throw new RangeError('WorkerPool: ' + name + ' must be in [' + lo + ', ' + hi + ']');\n"
    "    return v;\n"
    "  }\n"
    "  function revive(e) {\n"
    "    const err = new Error(e && e.message !== undefined ? e.message : '');\n"
    "    if (e && typeof e.name === 'string') err.name = e.name;\n"
    "    if (e && typeof e.stack === 'string' && e.stack) err.stack = e.stack;\n"
    "    return err;\n"
    "  }\n"
    "  class WorkerPool {\n"
    "    #size; #maxQueue; #workers = new Set(); #idle = []; #queue = []; #qhead = 0; #running = new Map();\n"
    "    #nextId = 1; #closing = false; #closed = null; #resolveClosed = null;\n"
    "    constructor(options) {\n"
    "      if (options !== undefined && (options === null || typeof options !== 'object')) throw new TypeError('WorkerPool: options must be an object');\n"
    "      const o = options === undefined ? {} : options;\n"
    "      this.#size = int(o.size, 'size', 1, MAX_SIZE, 4);\n"
    "      this.#maxQueue = int(o.maxQueue, 'maxQueue', 0, 0x7fffffff, 1024);\n"
    "    }\n"
    "    get size() { return this.#size; }\n"
    "    get pending() { return this.#queue.length - this.#qhead; }\n"
    "    get active() { return this.#running.size; }\n"
    "    #dequeue() {\n"
    "      const t = this.#queue[this.#qhead];\n"
    "      this.#queue[this.#qhead++] = undefined;\n"
    "      if (this.#qhead === this.#queue.length) { this.#queue.length = 0; this.#qhead = 0; }\n"
    "      else if (this.#qhead >= 64 && this.#qhead * 2 >= this.#queue.length) { this.#queue = this.#queue.slice(this.#qhead); this.#qhead = 0; }\n"
    "      return t;\n"
    "    }\n"
    "    run(task, ...args) {\n"
    "      return new Promise((resolve, reject) => {\n"
    "        let src, script;\n"
    "        if (this.#closing) throw new Error('WorkerPool: closed');\n"
    "        if (typeof task === 'function') {\n"
    "          src = Function.prototype.toString.call(task);\n"
    "          if (/\\{\\s*\\[native code\\]\\s*\\}\\s*$/.test(src)) throw new TypeError('WorkerPool: a native or bound function cannot run in a worker');\n"
    "        } else if (typeof task === 'string' && task.length > 0 && !task.includes('\\0')) {\n"
    "          script = task;\n"
    "        } else {\n"
    "          throw new TypeError('WorkerPool: task must be a function or a module specifier string');\n"
    "        }\n"
    "        const t = { src, script, args, resolve, reject };\n"
    "        this.#queue.push(t);\n"
    "        this.#pump();\n"
    "        if (this.#queue.length - this.#qhead > this.#maxQueue) {\n"
    "          if (this.#queue[this.#queue.length - 1] === t) { this.#queue.pop(); throw new RangeError(\"WorkerPool: queue full\"); }\n"
    "          const i = this.#queue.indexOf(t, this.#qhead);\n"
    "          if (i >= 0) { this.#queue.splice(i, 1); throw new RangeError(\"WorkerPool: queue full\"); }\n"
    "        }\n"
    "      });\n"
    "    }\n"
    "    #spawn() {\n"
    "      const w = new W(BOOT, { eval: true });\n"
    "      this.#workers.add(w);\n"
    "      w.onmessage = (e) => {\n"
    "        const task = this.#running.get(w);\n"
    "        if (!task) return;\n"
    "        this.#running.delete(w);\n"
    "        this.#idle.push(w);\n"
    "        const m = e.data;\n"
    "        if (m && m.ok) task.resolve(m.value); else task.reject(revive(m && m.error));\n"
    "        this.#pump();\n"
    "      };\n"
    "      w.onerror = (ev) => {\n"
    "        ev.preventDefault();\n"
    "        const task = this.#running.get(w);\n"
    "        this.#running.delete(w);\n"
    "        this.#workers.delete(w);\n"
    "        const i = this.#idle.indexOf(w);\n"
    "        if (i >= 0) this.#idle.splice(i, 1);\n"
    "        w.terminate();\n"
    "        if (task) task.reject(revive({ name: 'Error', message: 'WorkerPool: the worker died: ' + ev.message, stack: ev.error && ev.error.stack }));\n"
    "        this.#pump();\n"
    "      };\n"
    "      return w;\n"
    "    }\n"
    "    #pump() {\n"
    "      while (this.#qhead < this.#queue.length) {\n"
    "        let w = this.#idle.pop();\n"
    "        if (!w) {\n"
    "          if (this.#workers.size >= this.#size) break;\n"
    "          try { w = this.#spawn(); } catch (err) { this.#dequeue().reject(err); continue; }\n"
    "        }\n"
    "        const task = this.#dequeue();\n"
    "        this.#running.set(w, task);\n"
    "        try {\n"
    "          w.postMessage({ id: 0, src: task.src, script: task.script, args: task.args });\n"
    "        } catch (err) {\n"
    "          this.#running.delete(w);\n"
    "          this.#idle.push(w);\n"
    "          task.reject(err);\n"
    "        }\n"
    "      }\n"
    "      if (this.#closing && this.#qhead === this.#queue.length && this.#running.size === 0) this.#finish();\n"
    "    }\n"
    "    #finish() {\n"
    "      for (const w of this.#workers) w.terminate();\n"
    "      this.#workers.clear();\n"
    "      this.#idle.length = 0;\n"
    "      if (this.#resolveClosed) { const r = this.#resolveClosed; this.#resolveClosed = null; r(); }\n"
    "    }\n"
    "    close() {\n"
    "      if (!this.#closed) {\n"
    "        this.#closing = true;\n"
    "        this.#closed = new Promise((r) => { this.#resolveClosed = r; });\n"
    "        this.#pump();\n"
    "      }\n"
    "      return this.#closed;\n"
    "    }\n"
    "    terminate() {\n"
    "      this.#closing = true;\n"
    "      const err = new Error('WorkerPool: terminated');\n"
    "      const rem = this.#queue.slice(this.#qhead);\n"
    "      this.#queue.length = 0; this.#qhead = 0;\n"
    "      for (const t of rem) t.reject(err);\n"
    "      for (const t of this.#running.values()) t.reject(err);\n"
    "      this.#running.clear();\n"
    "      if (!this.#closed) this.#closed = new Promise((r) => { this.#resolveClosed = r; });\n"
    "      this.#finish();\n"
    "      return this.#closed;\n"
    "    }\n"
    "  }\n"
    "  Object.defineProperty(WorkerPool.prototype, Symbol.toStringTag, { value: 'WorkerPool', configurable: true });\n"
    "  return WorkerPool;\n"
    "})\n"
    ;

static JSValue js_worker_pool_make(JSContext* ctx)
{
    JSValue factory, wk, args[2], ctor;

    factory = JS_Eval(ctx, dyn_worker_pool_src, strlen(dyn_worker_pool_src), "<worker-pool>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(factory))
        return factory;
    wk = js_worker_constructor(ctx);
    if (JS_IsException(wk)) {
        JS_FreeValue(ctx, factory);
        return wk;
    }
    args[0] = wk;
    args[1] = JS_NewString(ctx, dyn_worker_pool_boot);
    ctor = JS_IsException(args[1]) ? JS_EXCEPTION : JS_Call(ctx, factory, JS_UNDEFINED, 2, (JSValueConst*)args);
    JS_FreeValue(ctx, factory);
    JS_FreeValue(ctx, wk);
    JS_FreeValue(ctx, args[1]);
    return ctor;
}

static JSValue js_worker_pool_get(JSContext* ctx, JSValueConst this_val)
{
    JSValue ctor, g;

    (void)this_val;
    ctor = js_worker_pool_make(ctx);
    if (JS_IsException(ctor))
        return ctor;
    g = JS_GetGlobalObject(ctx);
    if (JS_DefinePropertyValueStr(ctx, g, "WorkerPool", JS_DupValue(ctx, ctor), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, g);
        JS_FreeValue(ctx, ctor);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, g);
    return ctor;
}

static JSValue js_worker_pool_set(JSContext* ctx, JSValueConst this_val, JSValueConst val)
{
    JSValue g = JS_GetGlobalObject(ctx);
    int rc = JS_DefinePropertyValueStr(ctx, g, "WorkerPool", JS_DupValue(ctx, val), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);

    (void)this_val;
    JS_FreeValue(ctx, g);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static const JSCFunctionListEntry js_worker_pool_funcs[] = {
    JS_CGETSET_DEF("WorkerPool", js_worker_pool_get, js_worker_pool_set),
};

int js_worker_pool_install(JSContext* ctx, JSValueConst global_obj)
{
    return JS_SetPropertyFunctionList(ctx, global_obj, js_worker_pool_funcs, countof(js_worker_pool_funcs));
}
#endif

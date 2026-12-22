#include "llm-internal.h"
#include "dyna-class.h"
#include "core/dyn-codec.h"
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LLM) && defined(CONFIG_NATIVE_MODULE_HTTP)

extern char** environ;

#define MCP_PROTOCOL_VERSION "2025-03-26"
#define MCP_MAX_MSG ((size_t)16 * 1024 * 1024)
#define MCP_DEFAULT_TIMEOUT_MS 30000
#define MCP_ERR_PARSE (-32700)
#define MCP_ERR_INVALID_REQ (-32600)
#define MCP_ERR_METHOD_NOT_FOUND (-32601)
#define MCP_ERR_INVALID_PARAMS (-32602)
#define MCP_ERR_INTERNAL (-32603)

enum {
    MCP_STATE_IDLE = 0,
    MCP_STATE_INITIALIZING = 1,
    MCP_STATE_READY = 2,
    MCP_STATE_CLOSING = 3,
    MCP_STATE_CLOSED = 4
};

enum {
    MCP_TR_STDIO = 0,
    MCP_TR_HTTP = 1
};

enum {
    MCP_W_OK = 0,
    MCP_W_CLOSED = -1,
    MCP_W_TIMEOUT = -2,
    MCP_W_IO = -3,
    MCP_W_OOM = -4
};

static JSClassID ai_mcp_server_class_id;
static JSClassID ai_mcp_client_class_id;

static int mcp_has_prop(JSContext* ctx, JSValueConst obj, const char* name)
{
    JSAtom a = JS_NewAtom(ctx, name);
    int r;
    if (a == JS_ATOM_NULL)
        return -1;
    r = JS_HasProperty(ctx, obj, a);
    JS_FreeAtom(ctx, a);
    return r;
}

static JSValue __js_printf_like(2, 3) mcp_throw_err(JSContext* ctx, const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    JSValue e;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, e, "message", JS_NewString(ctx, buf));
    return JS_Throw(ctx, e);
}

static int mcp_set_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFD);
    if (fl < 0)
        return -1;
    return fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

static int mcp_set_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0)
        return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int mcp_pipe_init(int p[2])
{
    p[0] = -1;
    p[1] = -1;
    if (pipe(p) < 0)
        return -1;
    if (mcp_set_cloexec(p[0]) < 0 || mcp_set_cloexec(p[1]) < 0
        || mcp_set_nonblock(p[0]) < 0 || mcp_set_nonblock(p[1]) < 0) {
        close(p[0]);
        close(p[1]);
        p[0] = -1;
        p[1] = -1;
        return -1;
    }
    return 0;
}

static void mcp_pipe_wake(int fd)
{
    if (fd >= 0) {
        char b = 1;
        ssize_t r = write(fd, &b, 1);
        (void)r;
    }
}

static void mcp_pipe_close(int p[2])
{
    if (p[0] >= 0) {
        close(p[0]);
        p[0] = -1;
    }
    if (p[1] >= 0) {
        close(p[1]);
        p[1] = -1;
    }
}

static uint64_t mcp_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int mcp_write_all_fd(int fd, const char* buf, size_t len, int wake_fd, uint64_t deadline_ms)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pf[2];
            int nfds = 1;
            int wait_ms = -1;
            if (deadline_ms) {
                uint64_t now = mcp_now_ms();
                if (now >= deadline_ms)
                    return MCP_W_TIMEOUT;
                uint64_t rem = deadline_ms - now;
                wait_ms = rem > 60000u ? 60000 : (int)rem;
            }
            pf[0].fd = fd;
            pf[0].events = POLLOUT;
            pf[0].revents = 0;
            if (wake_fd >= 0) {
                pf[1].fd = wake_fd;
                pf[1].events = POLLIN;
                pf[1].revents = 0;
                nfds = 2;
            }
            int pr = poll(pf, (nfds_t)nfds, wait_ms);
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                return MCP_W_IO;
            }
            if (pr == 0)
                continue;
            if (nfds == 2 && (pf[1].revents & (POLLIN | POLLHUP | POLLERR)))
                return MCP_W_CLOSED;
            if (pf[0].revents & (POLLERR | POLLHUP | POLLNVAL))
                return MCP_W_IO;
            continue;
        }
        return MCP_W_IO;
    }
    return MCP_W_OK;
}

static char* mcp_err_msg(JSContext* ctx, JSValueConst exc)
{
    JSValue mv;
    const char* s;
    char* out;
    if (JS_IsObject(exc)) {
        mv = JS_GetPropertyStr(ctx, exc, "message");
        if (!JS_IsException(mv) && JS_IsString(mv)) {
            s = JS_ToCString(ctx, mv);
            if (!s)
                dyn_exc_drop(ctx);
            out = s ? strdup(s) : NULL;
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, mv);
            return out ? out : strdup("Internal error");
        }
        if (JS_IsException(mv))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, mv);
    }
    s = JS_ToCString(ctx, exc);
    if (!s) {
        dyn_exc_drop(ctx);
        return strdup("Internal error");
    }
    out = strdup(s);
    JS_FreeCString(ctx, s);
    return out ? out : strdup("Internal error");
}

static JSValue mcp_jsonrpc_err(JSContext* ctx, JSValueConst id, int code, const char* msg)
{
    JSValue o = JS_NewObject(ctx), eo, js;
    if (JS_IsException(o))
        return JS_EXCEPTION;
    eo = JS_NewObject(ctx);
    if (JS_IsException(eo)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    JS_SetPropertyStr(ctx, eo, "code", JS_NewInt32(ctx, code));
    JS_SetPropertyStr(ctx, eo, "message", JS_NewString(ctx, msg ? msg : "Error"));
    JS_SetPropertyStr(ctx, o, "jsonrpc", JS_NewString(ctx, "2.0"));
    JS_SetPropertyStr(ctx, o, "id", JS_IsUndefined(id) ? JS_NULL : JS_DupValue(ctx, id));
    JS_SetPropertyStr(ctx, o, "error", eo);
    js = JS_JSONStringify(ctx, o, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, o);
    return js;
}

static JSValue mcp_jsonrpc_ok(JSContext* ctx, JSValueConst id, JSValue result)
{
    JSValue o = JS_NewObject(ctx), js;
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    JS_SetPropertyStr(ctx, o, "jsonrpc", JS_NewString(ctx, "2.0"));
    JS_SetPropertyStr(ctx, o, "id", JS_DupValue(ctx, id));
    JS_SetPropertyStr(ctx, o, "result", result);
    js = JS_JSONStringify(ctx, o, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, o);
    if (JS_IsException(js)) {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        JSValue exc = JS_GetException(ctx);
        char* em = mcp_err_msg(ctx, exc);
        JS_FreeValue(ctx, exc);
        js = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, em ? em : "Failed to serialize response");
        free(em);
    }
    return js;
}

typedef struct {
    char* name;
    char* description;
    JSValue input_schema;
    JSValue handler;
} mcp_tool_t;

typedef struct {
    char* uri;
    char* name;
    char* description;
    char* mime_type;
    JSValue read_fn;
} mcp_resource_t;

typedef struct {
    char* name;
    char* description;
    JSValue arguments;
    JSValue get_fn;
} mcp_prompt_t;

typedef struct mcp_server {
    int refs;
    int closed;
    int initialized;
    int serving;
    int wake_pipe[2];
    char* name;
    char* version;
    char* instructions;
    mcp_tool_t* tools;
    size_t n_tools, cap_tools;
    mcp_resource_t* resources;
    size_t n_resources, cap_resources;
    mcp_prompt_t* prompts;
    size_t n_prompts, cap_prompts;
} mcp_server_t;

static mcp_server_t* mcp_server_ref(mcp_server_t* s)
{
    if (s)
        s->refs++;
    return s;
}

static void mcp_server_free_js(JSRuntime* rt, mcp_server_t* s)
{
    size_t i;
    for (i = 0; i < s->n_tools; i++) {
        JS_FreeValueRT(rt, s->tools[i].input_schema);
        JS_FreeValueRT(rt, s->tools[i].handler);
        s->tools[i].input_schema = JS_UNDEFINED;
        s->tools[i].handler = JS_UNDEFINED;
    }
    for (i = 0; i < s->n_resources; i++) {
        JS_FreeValueRT(rt, s->resources[i].read_fn);
        s->resources[i].read_fn = JS_UNDEFINED;
    }
    for (i = 0; i < s->n_prompts; i++) {
        JS_FreeValueRT(rt, s->prompts[i].arguments);
        JS_FreeValueRT(rt, s->prompts[i].get_fn);
        s->prompts[i].arguments = JS_UNDEFINED;
        s->prompts[i].get_fn = JS_UNDEFINED;
    }
}

static void mcp_server_unref(mcp_server_t* s)
{
    size_t i;
    if (!s || --s->refs > 0)
        return;
    mcp_pipe_close(s->wake_pipe);
    free(s->name);
    free(s->version);
    free(s->instructions);
    for (i = 0; i < s->n_tools; i++) {
        free(s->tools[i].name);
        free(s->tools[i].description);
    }
    free(s->tools);
    for (i = 0; i < s->n_resources; i++) {
        free(s->resources[i].uri);
        free(s->resources[i].name);
        free(s->resources[i].description);
        free(s->resources[i].mime_type);
    }
    free(s->resources);
    for (i = 0; i < s->n_prompts; i++) {
        free(s->prompts[i].name);
        free(s->prompts[i].description);
    }
    free(s->prompts);
    free(s);
}

static void mcp_server_finalizer(JSRuntime* rt, JSValue val)
{
    mcp_server_t* s = (mcp_server_t*)JS_GetOpaque(val, ai_mcp_server_class_id);
    if (!s)
        return;
    s->closed = 1;
    mcp_pipe_wake(s->wake_pipe[1]);
    mcp_server_free_js(rt, s);
    mcp_server_unref(s);
}

static void mcp_server_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    mcp_server_t* s = (mcp_server_t*)JS_GetOpaque(val, ai_mcp_server_class_id);
    size_t i;
    if (!s)
        return;
    for (i = 0; i < s->n_tools; i++) {
        JS_MarkValue(rt, s->tools[i].input_schema, mark);
        JS_MarkValue(rt, s->tools[i].handler, mark);
    }
    for (i = 0; i < s->n_resources; i++)
        JS_MarkValue(rt, s->resources[i].read_fn, mark);
    for (i = 0; i < s->n_prompts; i++) {
        JS_MarkValue(rt, s->prompts[i].arguments, mark);
        JS_MarkValue(rt, s->prompts[i].get_fn, mark);
    }
}

static JSClassDef ai_mcp_server_class = {
    "MCPServer", mcp_server_finalizer, mcp_server_mark, NULL, NULL
};

static mcp_server_t* mcp_server_this(JSContext* ctx, JSValueConst this_val, int allow_closed)
{
    mcp_server_t* s = (mcp_server_t*)JS_GetOpaque2(ctx, this_val, ai_mcp_server_class_id);
    if (!s)
        return NULL;
    if (!allow_closed && s->closed) {
        JS_ThrowTypeError(ctx, "MCPServer: server is closed");
        return NULL;
    }
    return s;
}

static const char* const mcp_server_opts_keys[] = { "name", "version", "instructions" };

static JSValue mcp_server_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    mcp_server_t* s;
    JSValue proto, obj;
    int err = 0;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "MCPServer: must be called with new");
    if (!JS_IsObject(opts) || JS_IsArray(ctx, opts))
        return JS_ThrowTypeError(ctx, "MCPServer: options object is required");
    if (ai_opts_check(ctx, opts, "MCPServer", mcp_server_opts_keys, (int)countof(mcp_server_opts_keys)) < 0)
        return JS_EXCEPTION;
    s = (mcp_server_t*)calloc(1, sizeof *s);
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->refs = 1;
    s->wake_pipe[0] = -1;
    s->wake_pipe[1] = -1;
    s->name = ai_opt_str(ctx, opts, "name", "MCPServer", &err);
    if (!err)
        s->version = ai_opt_str(ctx, opts, "version", "MCPServer", &err);
    if (!err)
        s->instructions = ai_opt_str(ctx, opts, "instructions", "MCPServer", &err);
    if (err)
        goto fail;
    if (!s->name || !*s->name) {
        JS_ThrowTypeError(ctx, "MCPServer: name must be a non-empty string");
        goto fail;
    }
    if (!s->version || !*s->version) {
        JS_ThrowTypeError(ctx, "MCPServer: version must be a non-empty string");
        goto fail;
    }
    if (mcp_pipe_init(s->wake_pipe) < 0) {
        JS_ThrowInternalError(ctx, "MCPServer: failed to create wakeup pipe");
        goto fail;
    }
    proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        goto fail;
    obj = JS_NewObjectProtoClass(ctx, proto, ai_mcp_server_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, s);
    return obj;
fail:
    mcp_server_unref(s);
    return JS_EXCEPTION;
}

static const char* const mcp_tool_spec_keys[] = { "description", "inputSchema", "handler" };

static JSValue mcp_server_tool(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 0);
    const char* name_s;
    char *name_d = NULL, *desc = NULL;
    JSValue schema = JS_UNDEFINED, handler = JS_UNDEFINED;
    size_t i;
    int err = 0;

    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MCPServer.tool: name must be a non-empty string");
    name_s = dyn_nat_cstring_nonul(ctx, argv[0], "name");
    if (!name_s)
        return JS_EXCEPTION;
    if (!*name_s) {
        JS_FreeCString(ctx, name_s);
        return JS_ThrowTypeError(ctx, "MCPServer.tool: name must be a non-empty string");
    }
    name_d = strdup(name_s);
    JS_FreeCString(ctx, name_s);
    if (!name_d)
        return JS_ThrowOutOfMemory(ctx);
    if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1])) {
        free(name_d);
        return JS_ThrowTypeError(ctx, "MCPServer.tool: spec must be an object");
    }
    if (ai_opts_check(ctx, argv[1], "MCPServer.tool", mcp_tool_spec_keys, (int)countof(mcp_tool_spec_keys)) < 0) {
        free(name_d);
        return JS_EXCEPTION;
    }
    desc = ai_opt_str(ctx, argv[1], "description", "MCPServer.tool", &err);
    if (err)
        goto fail;
    schema = JS_GetPropertyStr(ctx, argv[1], "inputSchema");
    if (JS_IsException(schema))
        goto fail;
    if (!JS_IsObject(schema) || JS_IsArray(ctx, schema)) {
        JS_ThrowTypeError(ctx, "MCPServer.tool: inputSchema must be an object");
        goto fail;
    }
    handler = JS_GetPropertyStr(ctx, argv[1], "handler");
    if (JS_IsException(handler))
        goto fail;
    if (!JS_IsFunction(ctx, handler)) {
        JS_ThrowTypeError(ctx, "MCPServer.tool: handler must be a function");
        goto fail;
    }
    for (i = 0; i < s->n_tools; i++) {
        if (strcmp(s->tools[i].name, name_d) == 0) {
            free(name_d);
            free(s->tools[i].description);
            JS_FreeValue(ctx, s->tools[i].input_schema);
            JS_FreeValue(ctx, s->tools[i].handler);
            s->tools[i].description = desc;
            s->tools[i].input_schema = schema;
            s->tools[i].handler = handler;
            return JS_DupValue(ctx, this_val);
        }
    }
    if (s->n_tools == s->cap_tools) {
        size_t nc = s->cap_tools ? s->cap_tools * 2 : 8;
        mcp_tool_t* nt = (mcp_tool_t*)realloc(s->tools, nc * sizeof *nt);
        if (!nt) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        s->tools = nt;
        s->cap_tools = nc;
    }
    s->tools[s->n_tools].name = name_d;
    s->tools[s->n_tools].description = desc;
    s->tools[s->n_tools].input_schema = schema;
    s->tools[s->n_tools].handler = handler;
    s->n_tools++;
    return JS_DupValue(ctx, this_val);
fail:
    free(name_d);
    free(desc);
    JS_FreeValue(ctx, schema);
    JS_FreeValue(ctx, handler);
    return JS_EXCEPTION;
}

static const char* const mcp_res_spec_keys[] = { "name", "description", "mimeType", "read" };

static JSValue mcp_server_resource(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 0);
    const char* uri_s;
    char *uri_d = NULL, *name = NULL, *desc = NULL, *mime = NULL;
    JSValue read_fn = JS_UNDEFINED;
    size_t i;
    int err = 0;

    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MCPServer.resource: uri must be a non-empty string");
    uri_s = dyn_nat_cstring_nonul(ctx, argv[0], "uri");
    if (!uri_s)
        return JS_EXCEPTION;
    if (!*uri_s) {
        JS_FreeCString(ctx, uri_s);
        return JS_ThrowTypeError(ctx, "MCPServer.resource: uri must be a non-empty string");
    }
    uri_d = strdup(uri_s);
    JS_FreeCString(ctx, uri_s);
    if (!uri_d)
        return JS_ThrowOutOfMemory(ctx);
    if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1])) {
        free(uri_d);
        return JS_ThrowTypeError(ctx, "MCPServer.resource: spec must be an object");
    }
    if (ai_opts_check(ctx, argv[1], "MCPServer.resource", mcp_res_spec_keys, (int)countof(mcp_res_spec_keys)) < 0) {
        free(uri_d);
        return JS_EXCEPTION;
    }
    name = ai_opt_str(ctx, argv[1], "name", "MCPServer.resource", &err);
    if (!err)
        desc = ai_opt_str(ctx, argv[1], "description", "MCPServer.resource", &err);
    if (!err)
        mime = ai_opt_str(ctx, argv[1], "mimeType", "MCPServer.resource", &err);
    if (err)
        goto fail;
    read_fn = JS_GetPropertyStr(ctx, argv[1], "read");
    if (JS_IsException(read_fn))
        goto fail;
    if (!JS_IsFunction(ctx, read_fn)) {
        JS_ThrowTypeError(ctx, "MCPServer.resource: read must be a function");
        goto fail;
    }
    for (i = 0; i < s->n_resources; i++) {
        if (strcmp(s->resources[i].uri, uri_d) == 0) {
            free(uri_d);
            free(s->resources[i].name);
            free(s->resources[i].description);
            free(s->resources[i].mime_type);
            JS_FreeValue(ctx, s->resources[i].read_fn);
            s->resources[i].name = name;
            s->resources[i].description = desc;
            s->resources[i].mime_type = mime;
            s->resources[i].read_fn = read_fn;
            return JS_DupValue(ctx, this_val);
        }
    }
    if (s->n_resources == s->cap_resources) {
        size_t nc = s->cap_resources ? s->cap_resources * 2 : 8;
        mcp_resource_t* nr = (mcp_resource_t*)realloc(s->resources, nc * sizeof *nr);
        if (!nr) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        s->resources = nr;
        s->cap_resources = nc;
    }
    s->resources[s->n_resources].uri = uri_d;
    s->resources[s->n_resources].name = name;
    s->resources[s->n_resources].description = desc;
    s->resources[s->n_resources].mime_type = mime;
    s->resources[s->n_resources].read_fn = read_fn;
    s->n_resources++;
    return JS_DupValue(ctx, this_val);
fail:
    free(uri_d);
    free(name);
    free(desc);
    free(mime);
    JS_FreeValue(ctx, read_fn);
    return JS_EXCEPTION;
}

static const char* const mcp_prompt_spec_keys[] = { "description", "arguments", "get" };
static const char* const mcp_prompt_arg_keys[] = { "name", "description", "required" };

static JSValue mcp_server_prompt(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 0);
    const char* name_s;
    char *name_d = NULL, *desc = NULL;
    JSValue args_v = JS_UNDEFINED, get_fn = JS_UNDEFINED;
    size_t i;
    int err = 0;

    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MCPServer.prompt: name must be a non-empty string");
    name_s = dyn_nat_cstring_nonul(ctx, argv[0], "name");
    if (!name_s)
        return JS_EXCEPTION;
    if (!*name_s) {
        JS_FreeCString(ctx, name_s);
        return JS_ThrowTypeError(ctx, "MCPServer.prompt: name must be a non-empty string");
    }
    name_d = strdup(name_s);
    JS_FreeCString(ctx, name_s);
    if (!name_d)
        return JS_ThrowOutOfMemory(ctx);
    if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1])) {
        free(name_d);
        return JS_ThrowTypeError(ctx, "MCPServer.prompt: spec must be an object");
    }
    if (ai_opts_check(ctx, argv[1], "MCPServer.prompt", mcp_prompt_spec_keys, (int)countof(mcp_prompt_spec_keys)) < 0) {
        free(name_d);
        return JS_EXCEPTION;
    }
    desc = ai_opt_str(ctx, argv[1], "description", "MCPServer.prompt", &err);
    if (err)
        goto fail;
    args_v = JS_GetPropertyStr(ctx, argv[1], "arguments");
    if (JS_IsException(args_v))
        goto fail;
    if (!JS_IsUndefined(args_v) && !JS_IsNull(args_v)) {
        int64_t n = 0, k;
        if (!JS_IsArray(ctx, args_v) || ai_arr_len(ctx, args_v, &n) < 0) {
            JS_ThrowTypeError(ctx, "MCPServer.prompt: arguments must be an array");
            goto fail;
        }
        for (k = 0; k < n; k++) {
            JSValue item = JS_GetPropertyUint32(ctx, args_v, (uint32_t)k);
            JSValue an, rq;
            if (JS_IsException(item))
                goto fail;
            if (!JS_IsObject(item) || JS_IsArray(ctx, item)) {
                JS_ThrowTypeError(ctx, "MCPServer.prompt: each argument must be an object");
                JS_FreeValue(ctx, item);
                goto fail;
            }
            if (ai_opts_check(ctx, item, "MCPServer.prompt argument", mcp_prompt_arg_keys,
                    (int)countof(mcp_prompt_arg_keys))
                < 0) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            an = JS_GetPropertyStr(ctx, item, "name");
            if (JS_IsException(an) || !JS_IsString(an)) {
                if (!JS_IsException(an))
                    JS_ThrowTypeError(ctx, "MCPServer.prompt: argument name must be a string");
                JS_FreeValue(ctx, an);
                JS_FreeValue(ctx, item);
                goto fail;
            }
            JS_FreeValue(ctx, an);
            rq = JS_GetPropertyStr(ctx, item, "required");
            if (JS_IsException(rq) || (!JS_IsUndefined(rq) && !JS_IsBool(rq))) {
                if (!JS_IsException(rq))
                    JS_ThrowTypeError(ctx, "MCPServer.prompt: argument required must be a boolean");
                JS_FreeValue(ctx, rq);
                JS_FreeValue(ctx, item);
                goto fail;
            }
            JS_FreeValue(ctx, rq);
            JS_FreeValue(ctx, item);
        }
    }
    get_fn = JS_GetPropertyStr(ctx, argv[1], "get");
    if (JS_IsException(get_fn))
        goto fail;
    if (!JS_IsFunction(ctx, get_fn)) {
        JS_ThrowTypeError(ctx, "MCPServer.prompt: get must be a function");
        goto fail;
    }
    for (i = 0; i < s->n_prompts; i++) {
        if (strcmp(s->prompts[i].name, name_d) == 0) {
            free(name_d);
            free(s->prompts[i].description);
            JS_FreeValue(ctx, s->prompts[i].arguments);
            JS_FreeValue(ctx, s->prompts[i].get_fn);
            s->prompts[i].description = desc;
            s->prompts[i].arguments = args_v;
            s->prompts[i].get_fn = get_fn;
            return JS_DupValue(ctx, this_val);
        }
    }
    if (s->n_prompts == s->cap_prompts) {
        size_t nc = s->cap_prompts ? s->cap_prompts * 2 : 8;
        mcp_prompt_t* np = (mcp_prompt_t*)realloc(s->prompts, nc * sizeof *np);
        if (!np) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        s->prompts = np;
        s->cap_prompts = nc;
    }
    s->prompts[s->n_prompts].name = name_d;
    s->prompts[s->n_prompts].description = desc;
    s->prompts[s->n_prompts].arguments = args_v;
    s->prompts[s->n_prompts].get_fn = get_fn;
    s->n_prompts++;
    return JS_DupValue(ctx, this_val);
fail:
    free(name_d);
    free(desc);
    JS_FreeValue(ctx, args_v);
    JS_FreeValue(ctx, get_fn);
    return JS_EXCEPTION;
}

static JSValue mcp_server_dispatch_line(JSContext* ctx, mcp_server_t* s, const char* line, size_t len)
{
    JSValue req = JS_UNDEFINED, jrpc = JS_UNDEFINED, meth_v = JS_UNDEFINED;
    JSValue id = JS_UNDEFINED, params = JS_UNDEFINED, res = JS_UNDEFINED;
    int has_id = 0;
    const char* meth = NULL;
    size_t i;

    if (len > MCP_MAX_MSG)
        return mcp_jsonrpc_err(ctx, JS_NULL, MCP_ERR_INVALID_REQ, "Message exceeds maximum size");
    req = JS_ParseJSON(ctx, line, len, "<mcp>");
    if (JS_IsException(req)) {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        JS_FreeValue(ctx, JS_GetException(ctx));
        return mcp_jsonrpc_err(ctx, JS_NULL, MCP_ERR_PARSE, "Parse error");
    }
    if (!JS_IsObject(req) || JS_IsArray(ctx, req)) {
        JS_FreeValue(ctx, req);
        return mcp_jsonrpc_err(ctx, JS_NULL, MCP_ERR_INVALID_REQ, "Invalid Request");
    }
    has_id = mcp_has_prop(ctx, req, "id");
    if (has_id < 0)
        goto exc;
    if (has_id) {
        id = JS_GetPropertyStr(ctx, req, "id");
        if (JS_IsException(id))
            goto exc;
        if (!JS_IsString(id) && !JS_IsNumber(id) && !JS_IsNull(id)) {
            res = mcp_jsonrpc_err(ctx, JS_NULL, MCP_ERR_INVALID_REQ, "Invalid Request: bad id");
            goto done;
        }
    }
    jrpc = JS_GetPropertyStr(ctx, req, "jsonrpc");
    if (JS_IsException(jrpc))
        goto exc;
    if (!JS_IsString(jrpc)) {
        res = has_id ? mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_REQ, "Invalid Request: jsonrpc must be \"2.0\"")
                     : JS_NULL;
        goto done;
    }
    {
        const char* js = JS_ToCString(ctx, jrpc);
        int ok = js && strcmp(js, "2.0") == 0;
        JS_FreeCString(ctx, js);
        if (!ok) {
            res = has_id ? mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_REQ, "Invalid Request: jsonrpc must be \"2.0\"")
                         : JS_NULL;
            goto done;
        }
    }
    meth_v = JS_GetPropertyStr(ctx, req, "method");
    if (JS_IsException(meth_v))
        goto exc;
    if (!JS_IsString(meth_v)) {
        res = has_id ? mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_REQ, "Invalid Request: method must be a string")
                     : JS_NULL;
        goto done;
    }
    meth = JS_ToCString(ctx, meth_v);
    if (!meth)
        goto exc;
    params = JS_GetPropertyStr(ctx, req, "params");
    if (JS_IsException(params))
        goto exc;

    if (strcmp(meth, "notifications/initialized") == 0) {
        s->initialized = 1;
        res = has_id ? mcp_jsonrpc_ok(ctx, id, JS_NewObject(ctx)) : JS_NULL;
        goto done;
    }
    if (!has_id && strncmp(meth, "notifications/", 14) == 0) {
        res = JS_NULL;
        goto done;
    }
    if (!has_id) {
        res = JS_NULL;
        goto done;
    }

    if (strcmp(meth, "initialize") == 0) {
        JSValue r = JS_NewObject(ctx), caps = JS_NewObject(ctx), info = JS_NewObject(ctx);
        if (s->n_tools > 0)
            JS_SetPropertyStr(ctx, caps, "tools", JS_NewObject(ctx));
        if (s->n_resources > 0)
            JS_SetPropertyStr(ctx, caps, "resources", JS_NewObject(ctx));
        if (s->n_prompts > 0)
            JS_SetPropertyStr(ctx, caps, "prompts", JS_NewObject(ctx));
        JS_SetPropertyStr(ctx, info, "name", JS_NewString(ctx, s->name));
        JS_SetPropertyStr(ctx, info, "version", JS_NewString(ctx, s->version));
        JS_SetPropertyStr(ctx, r, "protocolVersion", JS_NewString(ctx, MCP_PROTOCOL_VERSION));
        JS_SetPropertyStr(ctx, r, "capabilities", caps);
        JS_SetPropertyStr(ctx, r, "serverInfo", info);
        if (s->instructions)
            JS_SetPropertyStr(ctx, r, "instructions", JS_NewString(ctx, s->instructions));
        res = mcp_jsonrpc_ok(ctx, id, r);
        goto done;
    }

    if (strcmp(meth, "ping") == 0) {
        res = mcp_jsonrpc_ok(ctx, id, JS_NewObject(ctx));
        goto done;
    }

    if (strcmp(meth, "tools/list") == 0) {
        JSValue r = JS_NewObject(ctx), arr = JS_NewArray(ctx);
        for (i = 0; i < s->n_tools; i++) {
            JSValue t = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, t, "name", JS_NewString(ctx, s->tools[i].name));
            if (s->tools[i].description)
                JS_SetPropertyStr(ctx, t, "description", JS_NewString(ctx, s->tools[i].description));
            JS_SetPropertyStr(ctx, t, "inputSchema", JS_DupValue(ctx, s->tools[i].input_schema));
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, t);
        }
        JS_SetPropertyStr(ctx, r, "tools", arr);
        res = mcp_jsonrpc_ok(ctx, id, r);
        goto done;
    }

    if (strcmp(meth, "tools/call") == 0) {
        JSValue nm_v, arg_v, call_arg, rv;
        const char* tname;
        mcp_tool_t* found = NULL;
        if (!JS_IsObject(params) || JS_IsArray(ctx, params)) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: object expected");
            goto done;
        }
        nm_v = JS_GetPropertyStr(ctx, params, "name");
        if (JS_IsException(nm_v))
            goto exc;
        if (!JS_IsString(nm_v)) {
            JS_FreeValue(ctx, nm_v);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: name must be a string");
            goto done;
        }
        tname = JS_ToCString(ctx, nm_v);
        JS_FreeValue(ctx, nm_v);
        if (!tname)
            goto exc;
        for (i = 0; i < s->n_tools; i++) {
            if (strcmp(s->tools[i].name, tname) == 0) {
                found = &s->tools[i];
                break;
            }
        }
        JS_FreeCString(ctx, tname);
        if (!found) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Unknown tool");
            goto done;
        }
        arg_v = JS_GetPropertyStr(ctx, params, "arguments");
        if (JS_IsException(arg_v))
            goto exc;
        if (JS_IsUndefined(arg_v) || JS_IsNull(arg_v)) {
            JS_FreeValue(ctx, arg_v);
            call_arg = JS_NewObject(ctx);
        } else if (!JS_IsObject(arg_v) || JS_IsArray(ctx, arg_v)) {
            JS_FreeValue(ctx, arg_v);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: arguments must be an object");
            goto done;
        } else {
            call_arg = arg_v;
        }
        {
            JSValue fn = JS_DupValue(ctx, found->handler);
            rv = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&call_arg);
            JS_FreeValue(ctx, fn);
            JS_FreeValue(ctx, call_arg);
        }
        if (!JS_IsException(rv))
            rv = dyn_fiber_await(ctx, rv);
        if (JS_IsException(rv)) {
            if (JS_HasUncatchableException(ctx)) {
                res = JS_EXCEPTION;
                goto done;
            }
            JSValue exc = JS_GetException(ctx);
            char* em = mcp_err_msg(ctx, exc);
            JSValue out = JS_NewObject(ctx), carr = JS_NewArray(ctx), blk = JS_NewObject(ctx);
            JS_FreeValue(ctx, exc);
            JS_SetPropertyStr(ctx, blk, "type", JS_NewString(ctx, "text"));
            JS_SetPropertyStr(ctx, blk, "text", JS_NewString(ctx, em ? em : "Internal error"));
            free(em);
            JS_SetPropertyUint32(ctx, carr, 0, blk);
            JS_SetPropertyStr(ctx, out, "content", carr);
            JS_SetPropertyStr(ctx, out, "isError", JS_TRUE);
            res = mcp_jsonrpc_ok(ctx, id, out);
            goto done;
        }
        if (JS_IsObject(rv) && !JS_IsArray(ctx, rv)) {
            JSValue cv = JS_GetPropertyStr(ctx, rv, "content");
            int has_content = !JS_IsException(cv) && JS_IsArray(ctx, cv);
            if (JS_IsException(cv)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, rv);
                    res = JS_EXCEPTION;
                    goto done;
                }
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            JS_FreeValue(ctx, cv);
            if (has_content) {
                res = mcp_jsonrpc_ok(ctx, id, rv);
                goto done;
            }
        }
        {
            JSValue out = JS_NewObject(ctx), carr = JS_NewArray(ctx), blk = JS_NewObject(ctx);
            JSValue txt;
            int is_err = 0;
            if (JS_IsString(rv)) {
                txt = rv;
            } else {
                txt = JS_JSONStringify(ctx, rv, JS_UNDEFINED, JS_UNDEFINED);
                JS_FreeValue(ctx, rv);
                if (JS_IsException(txt)) {
                    if (JS_HasUncatchableException(ctx)) {
                        JS_FreeValue(ctx, blk);
                        JS_FreeValue(ctx, carr);
                        JS_FreeValue(ctx, out);
                        res = JS_EXCEPTION;
                        goto done;
                    }
                    JSValue exc = JS_GetException(ctx);
                    char* em = mcp_err_msg(ctx, exc);
                    JS_FreeValue(ctx, exc);
                    txt = JS_NewString(ctx, em ? em : "Failed to serialize tool result");
                    free(em);
                    is_err = 1;
                } else if (JS_IsUndefined(txt)) {
                    txt = JS_NewString(ctx, "null");
                }
            }
            JS_SetPropertyStr(ctx, blk, "type", JS_NewString(ctx, "text"));
            JS_SetPropertyStr(ctx, blk, "text", txt);
            JS_SetPropertyUint32(ctx, carr, 0, blk);
            JS_SetPropertyStr(ctx, out, "content", carr);
            JS_SetPropertyStr(ctx, out, "isError", is_err ? JS_TRUE : JS_FALSE);
            res = mcp_jsonrpc_ok(ctx, id, out);
            goto done;
        }
    }

    if (strcmp(meth, "resources/list") == 0) {
        JSValue r = JS_NewObject(ctx), arr = JS_NewArray(ctx);
        for (i = 0; i < s->n_resources; i++) {
            JSValue item = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, item, "uri", JS_NewString(ctx, s->resources[i].uri));
            JS_SetPropertyStr(ctx, item, "name",
                JS_NewString(ctx, s->resources[i].name ? s->resources[i].name : s->resources[i].uri));
            if (s->resources[i].description)
                JS_SetPropertyStr(ctx, item, "description", JS_NewString(ctx, s->resources[i].description));
            if (s->resources[i].mime_type)
                JS_SetPropertyStr(ctx, item, "mimeType", JS_NewString(ctx, s->resources[i].mime_type));
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, item);
        }
        JS_SetPropertyStr(ctx, r, "resources", arr);
        res = mcp_jsonrpc_ok(ctx, id, r);
        goto done;
    }

    if (strcmp(meth, "resources/read") == 0) {
        JSValue uri_v, rv;
        const char* ruri;
        mcp_resource_t* found = NULL;
        char *furi = NULL, *fmime = NULL;
        if (!JS_IsObject(params) || JS_IsArray(ctx, params)) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: object expected");
            goto done;
        }
        uri_v = JS_GetPropertyStr(ctx, params, "uri");
        if (JS_IsException(uri_v))
            goto exc;
        if (!JS_IsString(uri_v)) {
            JS_FreeValue(ctx, uri_v);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: uri must be a string");
            goto done;
        }
        ruri = JS_ToCString(ctx, uri_v);
        JS_FreeValue(ctx, uri_v);
        if (!ruri)
            goto exc;
        for (i = 0; i < s->n_resources; i++) {
            if (strcmp(s->resources[i].uri, ruri) == 0) {
                found = &s->resources[i];
                break;
            }
        }
        JS_FreeCString(ctx, ruri);
        if (!found) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Unknown resource");
            goto done;
        }
        furi = strdup(found->uri);
        fmime = found->mime_type ? strdup(found->mime_type) : NULL;
        if (!furi || (found->mime_type && !fmime)) {
            free(furi);
            free(fmime);
            JS_ThrowOutOfMemory(ctx);
            goto exc;
        }
        {
            JSValue fn = JS_DupValue(ctx, found->read_fn);
            rv = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
            JS_FreeValue(ctx, fn);
        }
        if (!JS_IsException(rv))
            rv = dyn_fiber_await(ctx, rv);
        if (JS_IsException(rv)) {
            if (JS_HasUncatchableException(ctx)) {
                res = JS_EXCEPTION;
                goto done;
            }
            JSValue exc = JS_GetException(ctx);
            char* em = mcp_err_msg(ctx, exc);
            JS_FreeValue(ctx, exc);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, em);
            free(em);
            free(furi);
            free(fmime);
            goto done;
        }
        {
            JSValue out = JS_NewObject(ctx), arr = JS_NewArray(ctx), item = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, item, "uri", JS_NewString(ctx, furi));
            if (fmime)
                JS_SetPropertyStr(ctx, item, "mimeType", JS_NewString(ctx, fmime));
            free(furi);
            free(fmime);
            if (JS_IsString(rv)) {
                JS_SetPropertyStr(ctx, item, "text", rv);
            } else {
                size_t boff = 0, blen = 0, bpe = 0;
                JSValue ab = JS_GetTypedArrayBuffer(ctx, rv, &boff, &blen, &bpe);
                if (!JS_IsException(ab)) {
                    size_t ab_size = 0;
                    uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, ab);
                    JS_FreeValue(ctx, ab);
                    if (ptr && boff + blen <= ab_size) {
                        size_t cap = dyn_codec_base64_encode_cap(blen);
                        char* b64 = (char*)malloc(cap + 1);
                        if (!b64) {
                            JS_FreeValue(ctx, rv);
                            JS_FreeValue(ctx, item);
                            JS_FreeValue(ctx, arr);
                            JS_FreeValue(ctx, out);
                            JS_ThrowOutOfMemory(ctx);
                            goto exc;
                        }
                        size_t elen = dyn_codec_base64_encode(ptr + boff, blen, b64);
                        b64[elen] = 0;
                        JS_SetPropertyStr(ctx, item, "blob", JS_NewStringLen(ctx, b64, elen));
                        free(b64);
                        JS_FreeValue(ctx, rv);
                    } else {
                        JS_FreeValue(ctx, rv);
                        JS_FreeValue(ctx, item);
                        JS_FreeValue(ctx, arr);
                        JS_FreeValue(ctx, out);
                        res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, "Resource read returned invalid buffer");
                        goto done;
                    }
                } else {
                    if (JS_HasUncatchableException(ctx)) {
                        JS_FreeValue(ctx, rv);
                        JS_FreeValue(ctx, item);
                        JS_FreeValue(ctx, arr);
                        JS_FreeValue(ctx, out);
                        res = JS_EXCEPTION;
                        goto done;
                    }
                    JS_FreeValue(ctx, JS_GetException(ctx));
                    JS_FreeValue(ctx, rv);
                    JS_FreeValue(ctx, item);
                    JS_FreeValue(ctx, arr);
                    JS_FreeValue(ctx, out);
                    res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, "Resource read must return string or Uint8Array");
                    goto done;
                }
            }
            JS_SetPropertyUint32(ctx, arr, 0, item);
            JS_SetPropertyStr(ctx, out, "contents", arr);
            res = mcp_jsonrpc_ok(ctx, id, out);
            goto done;
        }
    }

    if (strcmp(meth, "prompts/list") == 0) {
        JSValue r = JS_NewObject(ctx), arr = JS_NewArray(ctx);
        for (i = 0; i < s->n_prompts; i++) {
            JSValue item = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, item, "name", JS_NewString(ctx, s->prompts[i].name));
            if (s->prompts[i].description)
                JS_SetPropertyStr(ctx, item, "description", JS_NewString(ctx, s->prompts[i].description));
            if (!JS_IsUndefined(s->prompts[i].arguments) && !JS_IsNull(s->prompts[i].arguments))
                JS_SetPropertyStr(ctx, item, "arguments", JS_DupValue(ctx, s->prompts[i].arguments));
            JS_SetPropertyUint32(ctx, arr, (uint32_t)i, item);
        }
        JS_SetPropertyStr(ctx, r, "prompts", arr);
        res = mcp_jsonrpc_ok(ctx, id, r);
        goto done;
    }

    if (strcmp(meth, "prompts/get") == 0) {
        JSValue nm_v, arg_v, call_arg, rv;
        const char* pname;
        mcp_prompt_t* found = NULL;
        char* fdesc = NULL;
        if (!JS_IsObject(params) || JS_IsArray(ctx, params)) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: object expected");
            goto done;
        }
        nm_v = JS_GetPropertyStr(ctx, params, "name");
        if (JS_IsException(nm_v))
            goto exc;
        if (!JS_IsString(nm_v)) {
            JS_FreeValue(ctx, nm_v);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: name must be a string");
            goto done;
        }
        pname = JS_ToCString(ctx, nm_v);
        JS_FreeValue(ctx, nm_v);
        if (!pname)
            goto exc;
        for (i = 0; i < s->n_prompts; i++) {
            if (strcmp(s->prompts[i].name, pname) == 0) {
                found = &s->prompts[i];
                break;
            }
        }
        JS_FreeCString(ctx, pname);
        if (!found) {
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Unknown prompt");
            goto done;
        }
        fdesc = found->description ? strdup(found->description) : NULL;
        arg_v = JS_GetPropertyStr(ctx, params, "arguments");
        if (JS_IsException(arg_v)) {
            free(fdesc);
            goto exc;
        }
        if (JS_IsUndefined(arg_v) || JS_IsNull(arg_v)) {
            JS_FreeValue(ctx, arg_v);
            call_arg = JS_NewObject(ctx);
        } else if (!JS_IsObject(arg_v) || JS_IsArray(ctx, arg_v)) {
            JS_FreeValue(ctx, arg_v);
            free(fdesc);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INVALID_PARAMS, "Invalid params: arguments must be an object");
            goto done;
        } else {
            call_arg = arg_v;
        }
        {
            JSValue fn = JS_DupValue(ctx, found->get_fn);
            rv = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&call_arg);
            JS_FreeValue(ctx, fn);
            JS_FreeValue(ctx, call_arg);
        }
        if (!JS_IsException(rv))
            rv = dyn_fiber_await(ctx, rv);
        if (JS_IsException(rv)) {
            if (JS_HasUncatchableException(ctx)) {
                free(fdesc);
                res = JS_EXCEPTION;
                goto done;
            }
            JSValue exc = JS_GetException(ctx);
            char* em = mcp_err_msg(ctx, exc);
            JS_FreeValue(ctx, exc);
            res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, em);
            free(em);
            free(fdesc);
            goto done;
        }
        if (JS_IsObject(rv) && !JS_IsArray(ctx, rv)) {
            JSValue mv = JS_GetPropertyStr(ctx, rv, "messages");
            int has_msgs = !JS_IsException(mv) && JS_IsArray(ctx, mv);
            if (JS_IsException(mv)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, rv);
                    free(fdesc);
                    res = JS_EXCEPTION;
                    goto done;
                }
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            JS_FreeValue(ctx, mv);
            if (has_msgs) {
                free(fdesc);
                res = mcp_jsonrpc_ok(ctx, id, rv);
                goto done;
            }
        }
        {
            JSValue out = JS_NewObject(ctx), marr = JS_NewArray(ctx), msg = JS_NewObject(ctx);
            JSValue content = JS_NewObject(ctx), txt;
            if (JS_IsString(rv)) {
                txt = rv;
            } else {
                txt = JS_JSONStringify(ctx, rv, JS_UNDEFINED, JS_UNDEFINED);
                JS_FreeValue(ctx, rv);
                if (JS_IsException(txt)) {
                    if (JS_HasUncatchableException(ctx)) {
                        JS_FreeValue(ctx, content);
                        JS_FreeValue(ctx, msg);
                        JS_FreeValue(ctx, marr);
                        JS_FreeValue(ctx, out);
                        free(fdesc);
                        res = JS_EXCEPTION;
                        goto done;
                    }
                    JSValue exc = JS_GetException(ctx);
                    char* em = mcp_err_msg(ctx, exc);
                    JS_FreeValue(ctx, exc);
                    JS_FreeValue(ctx, content);
                    JS_FreeValue(ctx, msg);
                    JS_FreeValue(ctx, marr);
                    JS_FreeValue(ctx, out);
                    free(fdesc);
                    res = mcp_jsonrpc_err(ctx, id, MCP_ERR_INTERNAL, em ? em : "Failed to serialize prompt");
                    free(em);
                    goto done;
                } else if (JS_IsUndefined(txt)) {
                    txt = JS_NewString(ctx, "null");
                }
            }
            JS_SetPropertyStr(ctx, content, "type", JS_NewString(ctx, "text"));
            JS_SetPropertyStr(ctx, content, "text", txt);
            JS_SetPropertyStr(ctx, msg, "role", JS_NewString(ctx, "user"));
            JS_SetPropertyStr(ctx, msg, "content", content);
            JS_SetPropertyUint32(ctx, marr, 0, msg);
            if (fdesc)
                JS_SetPropertyStr(ctx, out, "description", JS_NewString(ctx, fdesc));
            free(fdesc);
            JS_SetPropertyStr(ctx, out, "messages", marr);
            res = mcp_jsonrpc_ok(ctx, id, out);
            goto done;
        }
    }

    res = mcp_jsonrpc_err(ctx, id, MCP_ERR_METHOD_NOT_FOUND, "Method not found");
done:
    JS_FreeCString(ctx, meth);
    JS_FreeValue(ctx, params);
    JS_FreeValue(ctx, meth_v);
    JS_FreeValue(ctx, jrpc);
    JS_FreeValue(ctx, id);
    JS_FreeValue(ctx, req);
    return res;
exc:
    JS_FreeCString(ctx, meth);
    JS_FreeValue(ctx, params);
    JS_FreeValue(ctx, meth_v);
    JS_FreeValue(ctx, jrpc);
    JS_FreeValue(ctx, id);
    JS_FreeValue(ctx, req);
    return JS_EXCEPTION;
}

typedef struct {
    mcp_server_t* s;
    JSValue owner;
    char* line;
    size_t len;
} mcp_handle_job_t;

static JSValue mcp_handle_entry(JSContext* ctx, void* arg)
{
    mcp_handle_job_t* j = (mcp_handle_job_t*)arg;
    JSValue res = mcp_server_dispatch_line(ctx, j->s, j->line, j->len);
    free(j->line);
    JS_FreeValue(ctx, j->owner);
    mcp_server_unref(j->s);
    free(j);
    return res;
}

static JSValue mcp_server_handle_message(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 0);
    const char* ls;
    size_t len = 0;
    mcp_handle_job_t* j;
    JSValue p;

    if (!s)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "MCPServer.handleMessage: jsonLine must be a string");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    ls = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!ls)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    j = (mcp_handle_job_t*)calloc(1, sizeof *j);
    if (!j || !(j->line = (char*)malloc(len + 1))) {
        JS_FreeCString(ctx, ls);
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    memcpy(j->line, ls, len);
    j->line[len] = 0;
    j->len = len;
    JS_FreeCString(ctx, ls);
    j->s = mcp_server_ref(s);
    j->owner = JS_DupValue(ctx, this_val);
    p = dyn_fiber_start(ctx, mcp_handle_entry, j);
    if (JS_IsException(p)) {
        free(j->line);
        JS_FreeValue(ctx, j->owner);
        mcp_server_unref(j->s);
        free(j);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    return p;
}

typedef struct {
    mcp_server_t* s;
    JSValue owner;
} mcp_stdio_job_t;

static int mcp_read_line_fd(int fd, int wake_fd, dyn_sb_t* buf, char** out_line, size_t* out_len)
{
    for (;;) {
        char* nl = buf->p ? (char*)memchr(buf->p, '\n', buf->n) : NULL;
        if (nl) {
            size_t l = (size_t)(nl - buf->p);
            size_t keep = l;
            if (keep && buf->p[keep - 1] == '\r')
                keep--;
            char* line = (char*)malloc(keep + 1);
            if (!line)
                return MCP_W_OOM;
            if (keep)
                memcpy(line, buf->p, keep);
            line[keep] = 0;
            size_t rem = buf->n - (l + 1);
            if (rem)
                memmove(buf->p, nl + 1, rem);
            buf->n = rem;
            *out_line = line;
            *out_len = keep;
            return MCP_W_OK;
        }
        if (buf->n > MCP_MAX_MSG)
            return MCP_W_IO;
        struct pollfd pf[2];
        pf[0].fd = fd;
        pf[0].events = POLLIN;
        pf[0].revents = 0;
        pf[1].fd = wake_fd;
        pf[1].events = POLLIN;
        pf[1].revents = 0;
        int pr = poll(pf, wake_fd >= 0 ? 2 : 1, -1);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return MCP_W_IO;
        }
        if (wake_fd >= 0 && (pf[1].revents & (POLLIN | POLLHUP | POLLERR)))
            return MCP_W_CLOSED;
        if (pf[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            char tmp[4096];
            ssize_t r = read(fd, tmp, sizeof tmp);
            if (r > 0) {
                dyn_sb_put(buf, tmp, (size_t)r);
                if (buf->oom)
                    return MCP_W_OOM;
                continue;
            }
            if (r == 0) {
                if (buf->n > 0) {
                    size_t keep = buf->n;
                    if (keep && buf->p[keep - 1] == '\r')
                        keep--;
                    char* line = (char*)malloc(keep + 1);
                    if (!line)
                        return MCP_W_OOM;
                    memcpy(line, buf->p, keep);
                    line[keep] = 0;
                    buf->n = 0;
                    *out_line = line;
                    *out_len = keep;
                    return MCP_W_OK;
                }
                return MCP_W_CLOSED;
            }
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return MCP_W_IO;
        }
    }
}

static JSValue mcp_stdio_entry(JSContext* ctx, void* arg)
{
    mcp_stdio_job_t* j = (mcp_stdio_job_t*)arg;
    mcp_server_t* s = j->s;
    dyn_sb_t buf;
    dyn_sb_init(&buf);

    while (!s->closed) {
        char* line = NULL;
        size_t len = 0;
        int rc;
        dyn_fiber_offload();
        rc = mcp_read_line_fd(STDIN_FILENO, s->wake_pipe[0], &buf, &line, &len);
        dyn_fiber_onjs();
        if (rc != MCP_W_OK || s->closed) {
            free(line);
            break;
        }
        if (!len) {
            free(line);
            continue;
        }
        {
            JSValue resp = mcp_server_dispatch_line(ctx, s, line, len);
            free(line);
            if (JS_IsException(resp)) {
                if (JS_HasUncatchableException(ctx))
                    break;
                JS_FreeValue(ctx, JS_GetException(ctx));
                continue;
            }
            if (JS_IsString(resp)) {
                size_t rl = 0;
                const char* rs = JS_ToCStringLen(ctx, &rl, resp);
                if (rs) {
                    char* out = (char*)malloc(rl + 1);
                    if (out) {
                        memcpy(out, rs, rl);
                        out[rl] = '\n';
                        JS_FreeCString(ctx, rs);
                        JS_FreeValue(ctx, resp);
                        dyn_fiber_offload();
                        rc = mcp_write_all_fd(STDOUT_FILENO, out, rl + 1, s->wake_pipe[0], 0);
                        dyn_fiber_onjs();
                        free(out);
                        if (rc != MCP_W_OK)
                            break;
                        continue;
                    }
                    JS_FreeCString(ctx, rs);
                }
            }
            JS_FreeValue(ctx, resp);
        }
    }
    dyn_sb_free(&buf);
    s->serving = 0;
    JS_FreeValue(ctx, j->owner);
    mcp_server_unref(s);
    free(j);
    return JS_UNDEFINED;
}

static JSValue mcp_server_serve_stdio(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 0);
    mcp_stdio_job_t* j;
    JSValue p;
    (void)argc;
    (void)argv;

    if (!s)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (s->serving) {
        JS_ThrowTypeError(ctx, "MCPServer.serveStdio: already serving");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    j = (mcp_stdio_job_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    s->serving = 1;
    j->s = mcp_server_ref(s);
    j->owner = JS_DupValue(ctx, this_val);
    p = dyn_fiber_start(ctx, mcp_stdio_entry, j);
    if (JS_IsException(p)) {
        s->serving = 0;
        JS_FreeValue(ctx, j->owner);
        mcp_server_unref(s);
        free(j);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    return p;
}

static JSValue mcp_server_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 1);
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    if (!s->closed) {
        s->closed = 1;
        mcp_pipe_wake(s->wake_pipe[1]);
    }
    return JS_UNDEFINED;
}

static JSValue mcp_server_get_closed(JSContext* ctx, JSValueConst this_val)
{
    mcp_server_t* s = mcp_server_this(ctx, this_val, 1);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, s->closed);
}

static const JSCFunctionListEntry mcp_server_proto[] = {
    JS_CFUNC_DEF("tool", 2, mcp_server_tool),
    JS_CFUNC_DEF("resource", 2, mcp_server_resource),
    JS_CFUNC_DEF("prompt", 2, mcp_server_prompt),
    JS_CFUNC_DEF("handleMessage", 1, mcp_server_handle_message),
    JS_CFUNC_DEF("serveStdio", 0, mcp_server_serve_stdio),
    JS_CFUNC_DEF("close", 0, mcp_server_close),
    JS_CFUNC_DEF("dispose", 0, mcp_server_close),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, mcp_server_close),
    JS_CGETSET_DEF("closed", mcp_server_get_closed, NULL),
};

typedef struct mcp_waiter {
    int64_t id;
    int done;
    int err;
    char* line;
    char why[192];
    struct mcp_waiter* next;
} mcp_waiter_t;

typedef struct mcp_http_cancel {
    ai_cancel_t* c;
    struct mcp_http_cancel* next;
} mcp_http_cancel_t;

typedef struct mcp_client {
    char* client_name;
    char* client_version;
    int64_t timeout_ms;
    int64_t next_id;
    char* url;
    char* extra_headers;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls;
#endif
    char* command;
    char** argv;
    size_t argc;
    char** envp;
    size_t envc;
    char* cwd;
    dyn_sb_t read_buf;
    DynMutex write_mu;
    DynMutex mu;
    pthread_cond_t cv;
    char* session_id DYN_GUARDED_BY(mu);
    char* protocol_version DYN_GUARDED_BY(mu);
    mcp_waiter_t* waiters DYN_GUARDED_BY(mu);
    mcp_http_cancel_t* http_cancels DYN_GUARDED_BY(mu);
    int refs;
    int transport_kind;
    int wake_pipe[2];
    int state DYN_GUARDED_BY(mu);
    pid_t pid DYN_GUARDED_BY(mu);
    int to_child_fd DYN_GUARDED_BY(mu);
    int from_child_fd DYN_GUARDED_BY(mu);
    int active_stdio DYN_GUARDED_BY(mu);
    int reader_active DYN_GUARDED_BY(mu);
} mcp_client_t;

static int mcp_client_get_state(mcp_client_t* c)
{
    int st;
    dyn_mutex_lock(&c->mu);
    st = c->state;
    dyn_mutex_unlock(&c->mu);
    return st;
}

static void mcp_client_set_state(mcp_client_t* c, int st)
{
    dyn_mutex_lock(&c->mu);
    c->state = st;
    pthread_cond_broadcast(&c->cv);
    dyn_mutex_unlock(&c->mu);
}

static mcp_client_t* mcp_client_ref(mcp_client_t* c)
{
    if (c)
        c->refs++;
    return c;
}

static void mcp_client_free_strv(char** v, size_t n)
{
    size_t i;
    if (!v)
        return;
    for (i = 0; i < n; i++)
        free(v[i]);
    free(v);
}

static void mcp_client_kill_child(mcp_client_t* c, int graceful)
{
    pid_t pid;
    int to_fd = -1, from_fd = -1;

    dyn_mutex_lock(&c->mu);
    if (graceful) {
        int tries;
        for (tries = 0; tries < 20 && c->active_stdio > 0; tries++) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 10000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&c->cv, &c->mu.m, &ts);
        }
    }
    pid = c->pid;
    c->pid = -1;
    if (c->active_stdio == 0) {
        to_fd = c->to_child_fd;
        from_fd = c->from_child_fd;
        c->to_child_fd = -1;
        c->from_child_fd = -1;
    }
    dyn_mutex_unlock(&c->mu);

    if (to_fd >= 0)
        close(to_fd);
    if (from_fd >= 0)
        close(from_fd);
    if (pid <= 0)
        return;
    if (graceful) {
        int status = 0;
        int i;
        kill(-pid, SIGTERM);
        for (i = 0; i < 20; i++) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD))
                return;
            struct timespec ts = { 0, 10000000L };
            nanosleep(&ts, NULL);
        }
    }
    kill(-pid, SIGKILL);
    {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
}

static void mcp_client_abort_waiters(mcp_client_t* c)
{
    mcp_waiter_t* w;
    mcp_http_cancel_t* hc;

    dyn_mutex_lock(&c->mu);
    for (w = c->waiters; w; w = w->next) {
        if (!w->done) {
            w->done = 1;
            w->err = MCP_W_CLOSED;
            snprintf(w->why, sizeof w->why, "MCPClient closed");
        }
    }
    for (hc = c->http_cancels; hc; hc = hc->next) {
        dyn_mutex_lock(&hc->c->mu);
        hc->c->cancelled = 1;
        if (hc->c->fd >= 0)
            shutdown(hc->c->fd, SHUT_RDWR);
        dyn_mutex_unlock(&hc->c->mu);
    }
    pthread_cond_broadcast(&c->cv);
    dyn_mutex_unlock(&c->mu);
    mcp_pipe_wake(c->wake_pipe[1]);
}

static void mcp_client_unref(mcp_client_t* c)
{
    char *sid, *pv;
    if (!c || --c->refs > 0)
        return;
    mcp_client_kill_child(c, 0);
    dyn_mutex_lock(&c->mu);
    if (c->to_child_fd >= 0) {
        close(c->to_child_fd);
        c->to_child_fd = -1;
    }
    if (c->from_child_fd >= 0) {
        close(c->from_child_fd);
        c->from_child_fd = -1;
    }
    sid = c->session_id;
    pv = c->protocol_version;
    c->session_id = NULL;
    c->protocol_version = NULL;
    dyn_mutex_unlock(&c->mu);
    free(sid);
    free(pv);
    mcp_pipe_close(c->wake_pipe);
    dyn_sb_free(&c->read_buf);
    free(c->client_name);
    free(c->client_version);
    free(c->url);
    free(c->extra_headers);
    free(c->command);
    mcp_client_free_strv(c->argv, c->argc);
    mcp_client_free_strv(c->envp, c->envc);
    free(c->cwd);
#ifdef CONFIG_TLS
    if (c->tls)
        dyn_tls_ctx_free(c->tls);
#endif
    pthread_cond_destroy(&c->cv);
    pthread_mutex_destroy(&c->mu.m);
    pthread_mutex_destroy(&c->write_mu.m);
    free(c);
}

static void mcp_client_finalizer(JSRuntime* rt, JSValue val)
{
    mcp_client_t* c = (mcp_client_t*)JS_GetOpaque(val, ai_mcp_client_class_id);
    (void)rt;
    if (!c)
        return;
    mcp_client_set_state(c, MCP_STATE_CLOSED);
    mcp_client_abort_waiters(c);
    mcp_client_kill_child(c, 0);
    mcp_client_unref(c);
}

static JSClassDef ai_mcp_client_class = {
    "MCPClient", mcp_client_finalizer, NULL, NULL, NULL
};

static mcp_client_t* mcp_client_this(JSContext* ctx, JSValueConst this_val)
{
    return (mcp_client_t*)JS_GetOpaque2(ctx, this_val, ai_mcp_client_class_id);
}

static int mcp_build_envp(JSContext* ctx, JSValueConst env_obj, char*** out_envp, size_t* out_n)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    char** vec = NULL;
    size_t n = 0, cap = 0;

    if (JS_IsUndefined(env_obj) || JS_IsNull(env_obj))
        return 0;
    if (!JS_IsObject(env_obj) || JS_IsArray(ctx, env_obj)) {
        JS_ThrowTypeError(ctx, "MCPClient: env must be an object of strings");
        return -1;
    }
    if (environ) {
        size_t e;
        for (e = 0; environ[e]; e++) {
            if (n + 1 >= cap) {
                size_t nc = cap ? cap * 2 : 32;
                char** nv = (char**)realloc(vec, (nc + 1) * sizeof *nv);
                if (!nv) {
                    mcp_client_free_strv(vec, n);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                vec = nv;
                cap = nc;
            }
            vec[n] = strdup(environ[e]);
            if (!vec[n]) {
                mcp_client_free_strv(vec, n);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            n++;
        }
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, env_obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        mcp_client_free_strv(vec, n);
        return -1;
    }
    for (i = 0; i < len; i++) {
        JSValue v = JS_GetProperty(ctx, env_obj, tab[i].atom);
        const char* k = JS_IsException(v) ? NULL : dyn_nat_atom_key(ctx, tab[i].atom);
        const char* vs = NULL;
        size_t kl, vl, j;
        char* entry = NULL;
        if (!k || !JS_IsString(v)) {
            if (k)
                JS_ThrowTypeError(ctx, "MCPClient: env values must be strings");
            JS_FreeCString(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreePropertyEnum(ctx, tab, len);
            mcp_client_free_strv(vec, n);
            return -1;
        }
        kl = strlen(k);
        if (!kl || memchr(k, '=', kl)) {
            JS_ThrowTypeError(ctx, "MCPClient: invalid env key");
            JS_FreeCString(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreePropertyEnum(ctx, tab, len);
            mcp_client_free_strv(vec, n);
            return -1;
        }
        vs = dyn_nat_cstring_nonul(ctx, v, "env");
        if (!vs) {
            JS_FreeCString(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreePropertyEnum(ctx, tab, len);
            mcp_client_free_strv(vec, n);
            return -1;
        }
        vl = strlen(vs);
        entry = (char*)malloc(kl + 1 + vl + 1);
        if (!entry) {
            JS_FreeCString(ctx, vs);
            JS_FreeCString(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreePropertyEnum(ctx, tab, len);
            mcp_client_free_strv(vec, n);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(entry, k, kl);
        entry[kl] = '=';
        memcpy(entry + kl + 1, vs, vl + 1);
        JS_FreeCString(ctx, vs);
        JS_FreeCString(ctx, k);
        JS_FreeValue(ctx, v);
        for (j = 0; j < n; j++) {
            if (strncmp(vec[j], entry, kl + 1) == 0) {
                free(vec[j]);
                vec[j] = entry;
                entry = NULL;
                break;
            }
        }
        if (entry) {
            if (n + 1 >= cap) {
                size_t nc = cap ? cap * 2 : 32;
                char** nv = (char**)realloc(vec, (nc + 1) * sizeof *nv);
                if (!nv) {
                    free(entry);
                    JS_FreePropertyEnum(ctx, tab, len);
                    mcp_client_free_strv(vec, n);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                vec = nv;
                cap = nc;
            }
            vec[n++] = entry;
        }
    }
    JS_FreePropertyEnum(ctx, tab, len);
    if (vec)
        vec[n] = NULL;
    *out_envp = vec;
    *out_n = n;
    return 0;
}

static const char* const mcp_stdio_keys[] = { "command", "args", "env", "cwd" };
static const char* const mcp_http_keys[] = { "url", "headers" };
static const char* const mcp_client_opts_keys[] = { "name", "version", "timeoutMs" };

static JSValue mcp_client_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst tr = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    mcp_client_t* c;
    JSValue proto, obj, v;
    int has_cmd, has_url, err = 0;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "MCPClient: must be called with new");
    if (!JS_IsObject(tr) || JS_IsArray(ctx, tr))
        return JS_ThrowTypeError(ctx, "MCPClient: transport must be an object");
    has_cmd = mcp_has_prop(ctx, tr, "command");
    has_url = mcp_has_prop(ctx, tr, "url");
    if (has_cmd < 0 || has_url < 0)
        return JS_EXCEPTION;
    if ((has_cmd && has_url) || (!has_cmd && !has_url))
        return JS_ThrowTypeError(ctx, "MCPClient: transport must specify either command (stdio) or url (http)");
    if (has_cmd) {
        if (ai_opts_check(ctx, tr, "MCPClient transport", mcp_stdio_keys, (int)countof(mcp_stdio_keys)) < 0)
            return JS_EXCEPTION;
    } else {
        if (ai_opts_check(ctx, tr, "MCPClient transport", mcp_http_keys, (int)countof(mcp_http_keys)) < 0)
            return JS_EXCEPTION;
    }
    if (ai_opts_check(ctx, opts, "MCPClient options", mcp_client_opts_keys, (int)countof(mcp_client_opts_keys)) < 0)
        return JS_EXCEPTION;

    c = (mcp_client_t*)calloc(1, sizeof *c);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->refs = 1;
    c->transport_kind = has_cmd ? MCP_TR_STDIO : MCP_TR_HTTP;
    c->timeout_ms = MCP_DEFAULT_TIMEOUT_MS;
    c->next_id = 1;
    c->wake_pipe[0] = -1;
    c->wake_pipe[1] = -1;
    dyn_sb_init(&c->read_buf);
    pthread_mutex_init(&c->write_mu.m, NULL);
    pthread_mutex_init(&c->mu.m, NULL);
    pthread_cond_init(&c->cv, NULL);
    dyn_mutex_lock(&c->mu);
    c->state = MCP_STATE_IDLE;
    c->pid = -1;
    c->to_child_fd = -1;
    c->from_child_fd = -1;
    dyn_mutex_unlock(&c->mu);

    if (mcp_pipe_init(c->wake_pipe) < 0) {
        JS_ThrowInternalError(ctx, "MCPClient: failed to create wakeup pipe");
        goto fail;
    }
    c->client_name = ai_opt_str(ctx, opts, "name", "MCPClient", &err);
    if (!err)
        c->client_version = ai_opt_str(ctx, opts, "version", "MCPClient", &err);
    if (err)
        goto fail;
    if (!c->client_name)
        c->client_name = strdup("dynajs-mcp-client");
    if (!c->client_version)
        c->client_version = strdup("1.0.0");
    if (!c->client_name || !c->client_version) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (JS_IsObject(opts)) {
        v = JS_GetPropertyStr(ctx, opts, "timeoutMs");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            double d = 0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !(d >= 1 && d <= 86400000.0)) {
                JS_FreeValue(ctx, v);
                JS_ThrowRangeError(ctx, "MCPClient: timeoutMs must be a number in 1..86400000");
                goto fail;
            }
            c->timeout_ms = (int64_t)d;
        }
        JS_FreeValue(ctx, v);
    }

    if (has_cmd) {
        c->command = ai_opt_str(ctx, tr, "command", "MCPClient", &err);
        if (!err)
            c->cwd = ai_opt_str(ctx, tr, "cwd", "MCPClient", &err);
        if (err)
            goto fail;
        if (!c->command || !*c->command) {
            JS_ThrowTypeError(ctx, "MCPClient: command must be a non-empty string");
            goto fail;
        }
        v = JS_GetPropertyStr(ctx, tr, "args");
        if (JS_IsException(v))
            goto fail;
        {
            int64_t n = 0, k;
            if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
                if (!JS_IsArray(ctx, v) || ai_arr_len(ctx, v, &n) < 0) {
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "MCPClient: args must be an array of strings");
                    goto fail;
                }
            }
            c->argv = (char**)calloc((size_t)n + 2, sizeof(char*));
            if (!c->argv) {
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            c->argv[0] = strdup(c->command);
            if (!c->argv[0]) {
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            c->argc = 1;
            for (k = 0; k < n; k++) {
                JSValue el = JS_GetPropertyUint32(ctx, v, (uint32_t)k);
                const char* es;
                if (JS_IsException(el)) {
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                if (!JS_IsString(el)) {
                    JS_FreeValue(ctx, el);
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "MCPClient: args must be an array of strings");
                    goto fail;
                }
                es = dyn_nat_cstring_nonul(ctx, el, "args");
                JS_FreeValue(ctx, el);
                if (!es || !(c->argv[c->argc] = strdup(es))) {
                    if (es)
                        JS_ThrowOutOfMemory(ctx);
                    JS_FreeCString(ctx, es);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                JS_FreeCString(ctx, es);
                c->argc++;
            }
            c->argv[c->argc] = NULL;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, tr, "env");
        if (JS_IsException(v))
            goto fail;
        if (mcp_build_envp(ctx, v, &c->envp, &c->envc) < 0) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);
    } else {
        httpk_url_t u;
        dyn_sb_t sb;
        c->url = ai_opt_str(ctx, tr, "url", "MCPClient", &err);
        if (err)
            goto fail;
        if (!c->url || httpk_url_split(c->url, strlen(c->url), &u) < 0) {
            JS_ThrowTypeError(ctx, "MCPClient: url must be an absolute http(s) URL");
            goto fail;
        }
        dyn_sb_init(&sb);
        v = JS_GetPropertyStr(ctx, tr, "headers");
        if (JS_IsException(v) || ai_hdr_block(ctx, v, "MCPClient", &sb) < 0 || sb.oom) {
            JS_FreeValue(ctx, v);
            dyn_sb_free(&sb);
            goto fail;
        }
        JS_FreeValue(ctx, v);
        if (sb.n) {
            dyn_sb_putc(&sb, 0);
            c->extra_headers = sb.p;
        } else {
            dyn_sb_free(&sb);
        }
#ifdef CONFIG_TLS
        if (u.https) {
            char why[192];
            why[0] = 0;
            c->tls = hc_tls_client_ctx(NULL, why, sizeof why);
            if (!c->tls) {
                JS_ThrowTypeError(ctx, "MCPClient: TLS setup failed: %s", why[0] ? why : "unknown error");
                goto fail;
            }
        }
#endif
    }

    proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        goto fail;
    obj = JS_NewObjectProtoClass(ctx, proto, ai_mcp_client_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, c);
    return obj;
fail:
    mcp_client_unref(c);
    return JS_EXCEPTION;
}

static int mcp_json_ws(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static size_t mcp_skip_ws(const char* s, size_t n, size_t i)
{
    while (i < n && mcp_json_ws(s[i]))
        i++;
    return i;
}

static int mcp_parse_i64_tok(const char* s, size_t n, size_t i, int64_t* out_id)
{
    int neg = 0;
    uint64_t acc = 0, lim;
    size_t start;

    if (i < n && s[i] == '-') {
        neg = 1;
        i++;
    }
    start = i;
    lim = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        uint64_t d = (uint64_t)(s[i] - '0');
        if (acc > (lim - d) / 10u)
            return 0;
        acc = acc * 10u + d;
        i++;
    }
    if (i == start)
        return 0;
    if (i < n && !mcp_json_ws(s[i]) && s[i] != ',' && s[i] != '}')
        return 0;
    if (neg) {
        if (acc == (uint64_t)INT64_MAX + 1u)
            *out_id = INT64_MIN;
        else
            *out_id = -(int64_t)acc;
    } else {
        *out_id = (int64_t)acc;
    }
    return 1;
}

static int mcp_extract_id_fast(const char* line, size_t len, int64_t* out_id)
{
    size_t i = mcp_skip_ws(line, len, 0);
    int depth = 0;
    int expect_key = 0;

    if (i >= len || line[i] != '{')
        return 0;
    depth = 1;
    expect_key = 1;
    i++;

    while (i < len && depth > 0) {
        char ch = line[i];
        if (mcp_json_ws(ch)) {
            i++;
            continue;
        }
        if (ch == '"') {
            size_t kstart = i + 1;
            int has_esc = 0;
            i++;
            while (i < len) {
                if (line[i] == '\\') {
                    has_esc = 1;
                    i += 2;
                    continue;
                }
                if (line[i] == '"')
                    break;
                i++;
            }
            if (i >= len)
                return 0;
            size_t klen = i - kstart;
            i++;
            if (depth == 1 && expect_key) {
                size_t j = mcp_skip_ws(line, len, i);
                expect_key = 0;
                if (j < len && line[j] == ':') {
                    i = mcp_skip_ws(line, len, j + 1);
                    if (!has_esc && klen == 2 && line[kstart] == 'i' && line[kstart + 1] == 'd')
                        return mcp_parse_i64_tok(line, len, i, out_id);
                }
            }
            continue;
        }
        if (ch == '{' || ch == '[') {
            depth++;
            expect_key = (ch == '{' && depth == 1);
            i++;
            continue;
        }
        if (ch == '}' || ch == ']') {
            depth--;
            expect_key = 0;
            i++;
            continue;
        }
        if (ch == ',' && depth == 1) {
            expect_key = 1;
            i++;
            continue;
        }
        i++;
    }
    return 0;
}

static int mcp_stdio_spawn(mcp_client_t* c, char* why, size_t whyn)
{
    int p_in[2] = { -1, -1 }, p_out[2] = { -1, -1 };
    pid_t pid;

    if (pipe(p_in) < 0) {
        snprintf(why, whyn, "pipe failed: %s", strerror(errno));
        return -1;
    }
    if (mcp_set_cloexec(p_in[0]) < 0 || mcp_set_cloexec(p_in[1]) < 0) {
        snprintf(why, whyn, "fcntl failed: %s", strerror(errno));
        close(p_in[0]);
        close(p_in[1]);
        return -1;
    }
    if (pipe(p_out) < 0) {
        snprintf(why, whyn, "pipe failed: %s", strerror(errno));
        close(p_in[0]);
        close(p_in[1]);
        return -1;
    }
    if (mcp_set_cloexec(p_out[0]) < 0 || mcp_set_cloexec(p_out[1]) < 0) {
        snprintf(why, whyn, "fcntl failed: %s", strerror(errno));
        close(p_in[0]);
        close(p_in[1]);
        close(p_out[0]);
        close(p_out[1]);
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        snprintf(why, whyn, "fork failed: %s", strerror(errno));
        close(p_in[0]);
        close(p_in[1]);
        close(p_out[0]);
        close(p_out[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull;
        setsid();
        if (p_in[0] != STDIN_FILENO) {
            if (dup2(p_in[0], STDIN_FILENO) < 0)
                _exit(126);
            close(p_in[0]);
        } else {
            (void)fcntl(STDIN_FILENO, F_SETFD, 0);
        }
        if (p_out[1] != STDOUT_FILENO) {
            if (dup2(p_out[1], STDOUT_FILENO) < 0)
                _exit(126);
            close(p_out[1]);
        } else {
            (void)fcntl(STDOUT_FILENO, F_SETFD, 0);
        }
        if (p_in[1] != STDIN_FILENO && p_in[1] != STDOUT_FILENO)
            close(p_in[1]);
        if (p_out[0] != STDIN_FILENO && p_out[0] != STDOUT_FILENO)
            close(p_out[0]);
        devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            if (devnull != STDERR_FILENO) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
        }
        if (c->cwd && chdir(c->cwd) < 0)
            _exit(126);
        if (c->envp)
            environ = c->envp;
        execvp(c->command, c->argv);
        _exit(127);
    }
    close(p_in[0]);
    close(p_out[1]);
    mcp_set_nonblock(p_in[1]);
    mcp_set_nonblock(p_out[0]);
    dyn_mutex_lock(&c->mu);
    if (c->state >= MCP_STATE_CLOSING) {
        dyn_mutex_unlock(&c->mu);
        close(p_in[1]);
        close(p_out[0]);
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
            ;
        return -1;
    }
    c->pid = pid;
    c->to_child_fd = p_in[1];
    c->from_child_fd = p_out[0];
    dyn_mutex_unlock(&c->mu);
    return 0;
}

static void mcp_stdio_dispatch_buf(mcp_client_t* c)
{
    for (;;) {
        char* nl = c->read_buf.p ? (char*)memchr(c->read_buf.p, '\n', c->read_buf.n) : NULL;
        if (!nl)
            break;
        size_t l = (size_t)(nl - c->read_buf.p);
        size_t keep = l;
        if (keep && c->read_buf.p[keep - 1] == '\r')
            keep--;
        char* line = (char*)malloc(keep + 1);
        if (line) {
            if (keep)
                memcpy(line, c->read_buf.p, keep);
            line[keep] = 0;
        }
        size_t rem = c->read_buf.n - (l + 1);
        if (rem)
            memmove(c->read_buf.p, nl + 1, rem);
        c->read_buf.n = rem;
        if (!line || !keep) {
            free(line);
            continue;
        }
        int64_t rid = 0;
        if (mcp_extract_id_fast(line, keep, &rid)) {
            mcp_waiter_t* w;
            int matched = 0;
            dyn_mutex_lock(&c->mu);
            for (w = c->waiters; w; w = w->next) {
                if (!w->done && w->id == rid) {
                    w->line = line;
                    w->done = 1;
                    w->err = MCP_W_OK;
                    matched = 1;
                    break;
                }
            }
            if (matched)
                pthread_cond_broadcast(&c->cv);
            dyn_mutex_unlock(&c->mu);
            if (!matched)
                free(line);
        } else {
            free(line);
        }
    }
}

static void mcp_stdio_leave(mcp_client_t* c)
{
    int to_fd = -1, from_fd = -1;
    dyn_mutex_lock(&c->mu);
    c->active_stdio--;
    if (c->active_stdio == 0 && (c->state == MCP_STATE_CLOSING || c->state == MCP_STATE_CLOSED)) {
        to_fd = c->to_child_fd;
        from_fd = c->from_child_fd;
        c->to_child_fd = -1;
        c->from_child_fd = -1;
    }
    pthread_cond_broadcast(&c->cv);
    dyn_mutex_unlock(&c->mu);
    if (to_fd >= 0)
        close(to_fd);
    if (from_fd >= 0)
        close(from_fd);
}

static int mcp_stdio_rpc(mcp_client_t* c, int64_t req_id, int is_notif,
    const char* payload, size_t len, char** out_line, char* why, size_t whyn)
{
    uint64_t deadline = mcp_now_ms() + (uint64_t)c->timeout_ms;
    mcp_waiter_t waiter;
    char* framed;
    int rc, to_fd = -1, from_fd = -1;

    framed = (char*)malloc(len + 1);
    if (!framed) {
        snprintf(why, whyn, "out of memory");
        return MCP_W_OOM;
    }
    memcpy(framed, payload, len);
    framed[len] = '\n';

    memset(&waiter, 0, sizeof waiter);
    waiter.id = req_id;
    dyn_mutex_lock(&c->mu);
    if (c->state == MCP_STATE_CLOSING || c->state == MCP_STATE_CLOSED || c->to_child_fd < 0 || c->from_child_fd < 0) {
        dyn_mutex_unlock(&c->mu);
        free(framed);
        snprintf(why, whyn, "MCPClient closed");
        return MCP_W_CLOSED;
    }
    c->active_stdio++;
    to_fd = c->to_child_fd;
    from_fd = c->from_child_fd;
    if (!is_notif) {
        waiter.next = c->waiters;
        c->waiters = &waiter;
    }
    dyn_mutex_unlock(&c->mu);

    dyn_mutex_lock(&c->write_mu);
    rc = mcp_write_all_fd(to_fd, framed, len + 1, c->wake_pipe[0], deadline);
    dyn_mutex_unlock(&c->write_mu);
    free(framed);
    if (rc != MCP_W_OK) {
        if (!is_notif) {
            dyn_mutex_lock(&c->mu);
            mcp_waiter_t** pp = &c->waiters;
            while (*pp && *pp != &waiter)
                pp = &(*pp)->next;
            if (*pp)
                *pp = waiter.next;
            dyn_mutex_unlock(&c->mu);
            free(waiter.line);
        }
        mcp_stdio_leave(c);
        snprintf(why, whyn, rc == MCP_W_TIMEOUT ? "request timed out" : (rc == MCP_W_CLOSED ? "MCPClient closed" : "write to child failed"));
        return rc;
    }
    if (is_notif) {
        mcp_stdio_leave(c);
        return MCP_W_OK;
    }

    for (;;) {
        int become_reader = 0;
        dyn_mutex_lock(&c->mu);
        if (waiter.done) {
            mcp_waiter_t** pp = &c->waiters;
            while (*pp && *pp != &waiter)
                pp = &(*pp)->next;
            if (*pp)
                *pp = waiter.next;
            dyn_mutex_unlock(&c->mu);
            mcp_stdio_leave(c);
            if (waiter.err == MCP_W_OK) {
                *out_line = waiter.line;
                return MCP_W_OK;
            }
            free(waiter.line);
            snprintf(why, whyn, "%s", waiter.why[0] ? waiter.why : "request failed");
            return waiter.err;
        }
        if (c->state == MCP_STATE_CLOSING || c->state == MCP_STATE_CLOSED) {
            mcp_waiter_t** pp = &c->waiters;
            while (*pp && *pp != &waiter)
                pp = &(*pp)->next;
            if (*pp)
                *pp = waiter.next;
            dyn_mutex_unlock(&c->mu);
            mcp_stdio_leave(c);
            free(waiter.line);
            snprintf(why, whyn, "MCPClient closed");
            return MCP_W_CLOSED;
        }
        uint64_t now = mcp_now_ms();
        if (now >= deadline) {
            mcp_waiter_t** pp = &c->waiters;
            char cancel_msg[192];
            int cn;
            while (*pp && *pp != &waiter)
                pp = &(*pp)->next;
            if (*pp)
                *pp = waiter.next;
            dyn_mutex_unlock(&c->mu);
            free(waiter.line);
            cn = snprintf(cancel_msg, sizeof cancel_msg,
                "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":%lld,\"reason\":\"Request timed out\"}}\n",
                (long long)req_id);
            if (cn > 0 && (size_t)cn < sizeof cancel_msg) {
                dyn_mutex_lock(&c->write_mu);
                (void)mcp_write_all_fd(to_fd, cancel_msg, (size_t)cn, c->wake_pipe[0], mcp_now_ms() + 100u);
                dyn_mutex_unlock(&c->write_mu);
            }
            mcp_stdio_leave(c);
            snprintf(why, whyn, "request timed out");
            return MCP_W_TIMEOUT;
        }
        if (!c->reader_active) {
            c->reader_active = 1;
            become_reader = 1;
        } else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            uint64_t rem = deadline - now;
            if (rem > 50u)
                rem = 50u;
            ts.tv_nsec += (long)(rem * 1000000u);
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += ts.tv_nsec / 1000000000L;
                ts.tv_nsec %= 1000000000L;
            }
            pthread_cond_timedwait(&c->cv, &c->mu.m, &ts);
        }
        dyn_mutex_unlock(&c->mu);

        if (become_reader) {
            int io_err = 0;
            mcp_stdio_dispatch_buf(c);
            dyn_mutex_lock(&c->mu);
            int already = waiter.done || c->state == MCP_STATE_CLOSING || c->state == MCP_STATE_CLOSED;
            dyn_mutex_unlock(&c->mu);
            if (!already) {
                struct pollfd pf[2];
                uint64_t now2 = mcp_now_ms();
                int wait_ms = now2 >= deadline ? 0 : (int)(deadline - now2 > 100u ? 100u : deadline - now2);
                pf[0].fd = from_fd;
                pf[0].events = POLLIN;
                pf[0].revents = 0;
                pf[1].fd = c->wake_pipe[0];
                pf[1].events = POLLIN;
                pf[1].revents = 0;
                int pr = poll(pf, 2, wait_ms);
                if (pr > 0) {
                    if (pf[1].revents & (POLLIN | POLLHUP | POLLERR)) {
                        io_err = MCP_W_CLOSED;
                    } else if (pf[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                        char tmp[4096];
                        ssize_t r = read(from_fd, tmp, sizeof tmp);
                        if (r > 0) {
                            if (c->read_buf.n + (size_t)r > MCP_MAX_MSG) {
                                io_err = MCP_W_IO;
                            } else {
                                dyn_sb_put(&c->read_buf, tmp, (size_t)r);
                                if (c->read_buf.oom)
                                    io_err = MCP_W_OOM;
                                else
                                    mcp_stdio_dispatch_buf(c);
                            }
                        } else if (r == 0) {
                            io_err = MCP_W_IO;
                        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                            io_err = MCP_W_IO;
                        }
                    }
                }
            }
            dyn_mutex_lock(&c->mu);
            if (io_err != 0) {
                mcp_waiter_t* w;
                for (w = c->waiters; w; w = w->next) {
                    if (!w->done) {
                        w->done = 1;
                        w->err = io_err;
                        snprintf(w->why, sizeof w->why, io_err == MCP_W_CLOSED ? "MCPClient closed" : "child stdout closed or oversized frame");
                    }
                }
            }
            c->reader_active = 0;
            pthread_cond_broadcast(&c->cv);
            dyn_mutex_unlock(&c->mu);
        }
    }
}

typedef struct {
    int64_t want_id;
    char* matched;
    int oom;
} mcp_sse_pick_t;

static int mcp_sse_on_event(void* ud, const httpk_sse_event_t* ev)
{
    mcp_sse_pick_t* pk = (mcp_sse_pick_t*)ud;
    int64_t rid = 0;
    if (!ev->data || !ev->data_len)
        return 0;
    if (pk->want_id > 0 && mcp_extract_id_fast(ev->data, ev->data_len, &rid) && rid == pk->want_id) {
        free(pk->matched);
        pk->matched = (char*)malloc(ev->data_len + 1);
        if (!pk->matched) {
            pk->oom = 1;
            return 1;
        }
        memcpy(pk->matched, ev->data, ev->data_len);
        pk->matched[ev->data_len] = 0;
        return 1;
    }
    return 0;
}

static void mcp_http_delete_session(mcp_client_t* c)
{
    hc_call_req_t rq;
    hc_head_t hd;
    hc_stream_t* st = NULL;
    dyn_sb_t hdrs;
    char why[128];
    char *sid = NULL, *pv = NULL;
    int bad = 0;

    if (!c->url)
        return;
    dyn_mutex_lock(&c->mu);
    if (c->session_id)
        sid = strdup(c->session_id);
    if (c->protocol_version)
        pv = strdup(c->protocol_version);
    dyn_mutex_unlock(&c->mu);
    if (!sid) {
        free(pv);
        return;
    }
    memset(&rq, 0, sizeof rq);
    memset(&hd, 0, sizeof hd);
    dyn_sb_init(&hdrs);
    dyn_sb_puts(&hdrs, "User-Agent: dynajs-mcp\r\n");
    bad |= httpk_req_header(&hdrs, "Mcp-Session-Id", 14, sid, strlen(sid)) < 0;
    {
        const char* pvs = pv ? pv : MCP_PROTOCOL_VERSION;
        bad |= httpk_req_header(&hdrs, "MCP-Protocol-Version", 20, pvs, strlen(pvs)) < 0;
    }
    free(sid);
    free(pv);
    if (c->extra_headers)
        dyn_sb_puts(&hdrs, c->extra_headers);
    dyn_sb_putc(&hdrs, 0);
    if (bad || hdrs.oom) {
        dyn_sb_free(&hdrs);
        return;
    }
    rq.method = "DELETE";
    rq.url = c->url;
    rq.headers = hdrs.p;
    rq.timeout_ms = 2000;
    rq.max_body = 65536;
#ifdef CONFIG_TLS
    rq.tls = c->tls;
#endif
    if (hc_call_open(&rq, &hd, &st, why, sizeof why) == 0 && st)
        hc_stream_dispose(st);
    hc_head_free(&hd);
    dyn_sb_free(&hdrs);
}

static int mcp_http_rpc(mcp_client_t* c, int64_t req_id, int is_notif, const char* payload, size_t len,
    char** out_line, char* why, size_t whyn)
{
    hc_call_req_t rq;
    hc_head_t hd;
    hc_stream_t* st = NULL;
    dyn_sb_t hdrs, resp;
    ai_cancel_t* cancel = NULL;
    mcp_http_cancel_t node;
    char *sid_copy = NULL, *pv_copy = NULL;
    int rc, is_sse = 0, bad = 0;

    cancel = (ai_cancel_t*)calloc(1, sizeof *cancel);
    if (!cancel) {
        snprintf(why, whyn, "out of memory");
        return MCP_W_OOM;
    }
    pthread_mutex_init(&cancel->mu.m, NULL);
    dyn_mutex_lock(&cancel->mu);
    cancel->refs = 1;
    cancel->fd = -1;
    dyn_mutex_unlock(&cancel->mu);
    node.c = cancel;
    node.next = NULL;

    dyn_mutex_lock(&c->mu);
    if (c->state == MCP_STATE_CLOSING || c->state == MCP_STATE_CLOSED) {
        dyn_mutex_unlock(&c->mu);
        ai_cancel_unref(cancel);
        snprintf(why, whyn, "MCPClient closed");
        return MCP_W_CLOSED;
    }
    if (c->session_id)
        sid_copy = strdup(c->session_id);
    if (c->protocol_version)
        pv_copy = strdup(c->protocol_version);
    node.next = c->http_cancels;
    c->http_cancels = &node;
    dyn_mutex_unlock(&c->mu);

    memset(&rq, 0, sizeof rq);
    memset(&hd, 0, sizeof hd);
    dyn_sb_init(&hdrs);
    dyn_sb_init(&resp);
    dyn_sb_puts(&hdrs, "Content-Type: application/json\r\n");
    dyn_sb_puts(&hdrs, "Accept: application/json, text/event-stream\r\n");
    dyn_sb_puts(&hdrs, "User-Agent: dynajs-mcp\r\n");
    if (sid_copy)
        bad |= httpk_req_header(&hdrs, "Mcp-Session-Id", 14, sid_copy, strlen(sid_copy)) < 0;
    if (pv_copy)
        bad |= httpk_req_header(&hdrs, "MCP-Protocol-Version", 20, pv_copy, strlen(pv_copy)) < 0;
    free(sid_copy);
    free(pv_copy);
    if (c->extra_headers)
        dyn_sb_puts(&hdrs, c->extra_headers);
    dyn_sb_putc(&hdrs, 0);
    if (bad || hdrs.oom) {
        dyn_sb_free(&hdrs);
        dyn_mutex_lock(&c->mu);
        mcp_http_cancel_t** pp = &c->http_cancels;
        while (*pp && *pp != &node)
            pp = &(*pp)->next;
        if (*pp)
            *pp = node.next;
        dyn_mutex_unlock(&c->mu);
        ai_cancel_unref(cancel);
        snprintf(why, whyn, bad ? "invalid header value" : "out of memory");
        return bad ? MCP_W_IO : MCP_W_OOM;
    }

    rq.method = "POST";
    rq.url = c->url;
    rq.headers = hdrs.p;
    rq.body = (const uint8_t*)payload;
    rq.body_len = len;
    rq.timeout_ms = c->timeout_ms;
    rq.max_body = MCP_MAX_MSG;
    rq.on_fd = ai_cancel_on_fd;
    rq.fd_ud = cancel;
#ifdef CONFIG_TLS
    rq.tls = c->tls;
#endif
    rc = hc_call_open(&rq, &hd, &st, why, whyn);
    dyn_sb_free(&hdrs);
    if (rc < 0) {
        (void)ai_cancel_on_fd(cancel, -1);
        dyn_mutex_lock(&c->mu);
        mcp_http_cancel_t** pp = &c->http_cancels;
        while (*pp && *pp != &node)
            pp = &(*pp)->next;
        if (*pp)
            *pp = node.next;
        int st_now = c->state;
        dyn_mutex_unlock(&c->mu);
        ai_cancel_unref(cancel);
        hc_head_free(&hd);
        return st_now >= MCP_STATE_CLOSING ? MCP_W_CLOSED : MCP_W_IO;
    }
    {
        size_t sl = 0, ctl = 0;
        const char* sid = hc_head_get(&hd, "mcp-session-id", &sl);
        const char* ct = hc_head_get(&hd, "content-type", &ctl);
        if (sid && sl && httpk_value_ok(sid, sl)) {
            dyn_mutex_lock(&c->mu);
            if (!c->session_id) {
                char* ns = (char*)malloc(sl + 1);
                if (ns) {
                    memcpy(ns, sid, sl);
                    ns[sl] = 0;
                    c->session_id = ns;
                }
            }
            dyn_mutex_unlock(&c->mu);
        }
        if (ct && ctl >= 17 && httpk_ci_eq(ct, 17, "text/event-stream"))
            is_sse = 1;
    }
    if (hc_call_read_all(st, &resp, why, whyn) < 0) {
        (void)ai_cancel_on_fd(cancel, -1);
        hc_stream_dispose(st);
        dyn_mutex_lock(&c->mu);
        mcp_http_cancel_t** pp = &c->http_cancels;
        while (*pp && *pp != &node)
            pp = &(*pp)->next;
        if (*pp)
            *pp = node.next;
        int st_now = c->state;
        dyn_mutex_unlock(&c->mu);
        ai_cancel_unref(cancel);
        hc_head_free(&hd);
        dyn_sb_free(&resp);
        return st_now >= MCP_STATE_CLOSING ? MCP_W_CLOSED : MCP_W_IO;
    }
    (void)ai_cancel_on_fd(cancel, -1);
    hc_stream_dispose(st);
    dyn_mutex_lock(&c->mu);
    {
        mcp_http_cancel_t** pp = &c->http_cancels;
        while (*pp && *pp != &node)
            pp = &(*pp)->next;
        if (*pp)
            *pp = node.next;
    }
    dyn_mutex_unlock(&c->mu);
    ai_cancel_unref(cancel);
    {
        int status = hd.h.status;
        hc_head_free(&hd);
        if (status < 200 || status >= 300) {
            snprintf(why, whyn, "HTTP %d", status);
            dyn_sb_free(&resp);
            return MCP_W_IO;
        }
    }
    if (is_notif || !resp.n) {
        dyn_sb_free(&resp);
        *out_line = NULL;
        return MCP_W_OK;
    }
    if (is_sse) {
        httpk_sse_t sse;
        mcp_sse_pick_t pk;
        memset(&pk, 0, sizeof pk);
        pk.want_id = req_id;
        httpk_sse_init(&sse, mcp_sse_on_event, &pk, MCP_MAX_MSG);
        (void)httpk_sse_feed(&sse, resp.p, resp.n);
        (void)httpk_sse_feed(&sse, "\n\n", 2);
        httpk_sse_free(&sse);
        dyn_sb_free(&resp);
        if (pk.oom) {
            free(pk.matched);
            snprintf(why, whyn, "out of memory");
            return MCP_W_OOM;
        }
        if (pk.matched) {
            *out_line = pk.matched;
            return MCP_W_OK;
        }
        snprintf(why, whyn, "SSE stream contained no matching JSON-RPC response");
        return MCP_W_IO;
    }
    dyn_sb_putc(&resp, 0);
    if (resp.oom) {
        dyn_sb_free(&resp);
        snprintf(why, whyn, "out of memory");
        return MCP_W_OOM;
    }
    *out_line = resp.p;
    return MCP_W_OK;
}

typedef struct {
    mcp_client_t* c;
    JSValue owner;
    char* method;
    char* payload;
    size_t payload_len;
    int64_t req_id;
    int kind;
    int is_notif;
} mcp_client_job_t;

enum {
    MCP_JOB_CONNECT = 0,
    MCP_JOB_PING = 1,
    MCP_JOB_LIST_TOOLS = 2,
    MCP_JOB_CALL_TOOL = 3,
    MCP_JOB_LIST_RESOURCES = 4,
    MCP_JOB_READ_RESOURCE = 5,
    MCP_JOB_LIST_PROMPTS = 6,
    MCP_JOB_GET_PROMPT = 7,
    MCP_JOB_CLOSE = 8
};

static JSValue mcp_parse_rpc_result(JSContext* ctx, const char* line)
{
    JSValue obj, err_v, res_v;
    if (!line)
        return JS_ThrowTypeError(ctx, "MCPClient: empty response from server");
    obj = JS_ParseJSON(ctx, line, strlen(line), "<mcp response>");
    if (JS_IsException(obj))
        return obj;
    if (!JS_IsObject(obj) || JS_IsArray(ctx, obj)) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowTypeError(ctx, "MCPClient: invalid JSON-RPC response");
    }
    err_v = JS_GetPropertyStr(ctx, obj, "error");
    if (JS_IsException(err_v)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_IsObject(err_v)) {
        JSValue mv = JS_GetPropertyStr(ctx, err_v, "message");
        if (JS_IsException(mv)) {
            JS_FreeValue(ctx, err_v);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        JSValue cv = JS_GetPropertyStr(ctx, err_v, "code");
        if (JS_IsException(cv)) {
            JS_FreeValue(ctx, mv);
            JS_FreeValue(ctx, err_v);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        int32_t code = 0;
        const char* ms = JS_IsString(mv) ? JS_ToCString(ctx, mv) : NULL;
        if (JS_ToInt32(ctx, &code, cv) < 0)
            dyn_exc_drop(ctx);
        mcp_throw_err(ctx, "MCP error %d: %s", (int)code, ms ? ms : "unknown error");
        JS_FreeCString(ctx, ms);
        JS_FreeValue(ctx, mv);
        JS_FreeValue(ctx, cv);
        JS_FreeValue(ctx, err_v);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, err_v);
    res_v = JS_GetPropertyStr(ctx, obj, "result");
    JS_FreeValue(ctx, obj);
    return res_v;
}

static JSValue mcp_client_job_entry(JSContext* ctx, void* arg)
{
    mcp_client_job_t* j = (mcp_client_job_t*)arg;
    mcp_client_t* c = j->c;
    char why[256];
    char* line = NULL;
    int rc = MCP_W_OK;
    JSValue ret = JS_UNDEFINED;

    why[0] = 0;
    if (j->kind == MCP_JOB_CLOSE) {
        mcp_client_abort_waiters(c);
        dyn_fiber_offload();
        if (c->transport_kind == MCP_TR_HTTP)
            mcp_http_delete_session(c);
        else
            mcp_client_kill_child(c, 1);
        dyn_fiber_onjs();
        mcp_client_set_state(c, MCP_STATE_CLOSED);
        goto cleanup;
    }

    if (j->kind == MCP_JOB_CONNECT) {
        if (c->transport_kind == MCP_TR_STDIO) {
            dyn_fiber_offload();
            rc = mcp_stdio_spawn(c, why, sizeof why) < 0 ? MCP_W_IO : MCP_W_OK;
            dyn_fiber_onjs();
            if (rc != MCP_W_OK) {
                mcp_client_set_state(c, MCP_STATE_CLOSED);
                ret = mcp_throw_err(ctx, "MCPClient.connect: %s", why);
                goto cleanup;
            }
        }
        dyn_fiber_offload();
        rc = c->transport_kind == MCP_TR_STDIO
            ? mcp_stdio_rpc(c, j->req_id, 0, j->payload, j->payload_len, &line, why, sizeof why)
            : mcp_http_rpc(c, j->req_id, 0, j->payload, j->payload_len, &line, why, sizeof why);
        dyn_fiber_onjs();
        if (rc != MCP_W_OK || mcp_client_get_state(c) != MCP_STATE_INITIALIZING) {
            free(line);
            if (mcp_client_get_state(c) == MCP_STATE_INITIALIZING) {
                mcp_client_set_state(c, MCP_STATE_CLOSED);
                dyn_fiber_offload();
                mcp_client_kill_child(c, 0);
                dyn_fiber_onjs();
            }
            ret = mcp_throw_err(ctx, "MCPClient.connect: %s", why[0] ? why : "connection failed");
            goto cleanup;
        }
        ret = mcp_parse_rpc_result(ctx, line);
        free(line);
        line = NULL;
        if (JS_IsException(ret)) {
            mcp_client_set_state(c, MCP_STATE_CLOSED);
            dyn_fiber_offload();
            mcp_client_kill_child(c, 0);
            dyn_fiber_onjs();
            goto cleanup;
        }
        {
            char* pv_new = NULL;
            if (JS_IsObject(ret)) {
                JSValue pv = JS_GetPropertyStr(ctx, ret, "protocolVersion");
                if (!JS_IsException(pv) && JS_IsString(pv)) {
                    size_t pl = 0;
                    const char* ps = JS_ToCStringLen(ctx, &pl, pv);
                    if (ps && pl && httpk_value_ok(ps, pl))
                        pv_new = strdup(ps);
                    JS_FreeCString(ctx, ps);
                } else if (JS_IsException(pv)) {
                    if (JS_HasUncatchableException(ctx)) {
                        JS_FreeValue(ctx, ret);
                        ret = JS_EXCEPTION;
                        mcp_client_set_state(c, MCP_STATE_CLOSED);
                        dyn_fiber_offload();
                        mcp_client_kill_child(c, 0);
                        dyn_fiber_onjs();
                        goto cleanup;
                    }
                    JS_FreeValue(ctx, JS_GetException(ctx));
                }
                JS_FreeValue(ctx, pv);
            }
            if (!pv_new)
                pv_new = strdup(MCP_PROTOCOL_VERSION);
            dyn_mutex_lock(&c->mu);
            free(c->protocol_version);
            c->protocol_version = pv_new;
            dyn_mutex_unlock(&c->mu);
        }
        {
            static const char notif[] = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
            char* dummy = NULL;
            dyn_fiber_offload();
            rc = c->transport_kind == MCP_TR_STDIO
                ? mcp_stdio_rpc(c, 0, 1, notif, sizeof(notif) - 1, &dummy, why, sizeof why)
                : mcp_http_rpc(c, 0, 1, notif, sizeof(notif) - 1, &dummy, why, sizeof why);
            dyn_fiber_onjs();
            free(dummy);
            if (rc != MCP_W_OK || mcp_client_get_state(c) != MCP_STATE_INITIALIZING) {
                JS_FreeValue(ctx, ret);
                if (mcp_client_get_state(c) == MCP_STATE_INITIALIZING) {
                    mcp_client_set_state(c, MCP_STATE_CLOSED);
                    dyn_fiber_offload();
                    mcp_client_kill_child(c, 0);
                    dyn_fiber_onjs();
                }
                ret = mcp_throw_err(ctx, "MCPClient.connect: %s", why[0] ? why : "handshake failed");
                goto cleanup;
            }
        }
        mcp_client_set_state(c, MCP_STATE_READY);
        goto cleanup;
    }

    dyn_fiber_offload();
    rc = c->transport_kind == MCP_TR_STDIO
        ? mcp_stdio_rpc(c, j->req_id, j->is_notif, j->payload, j->payload_len, &line, why, sizeof why)
        : mcp_http_rpc(c, j->req_id, j->is_notif, j->payload, j->payload_len, &line, why, sizeof why);
    dyn_fiber_onjs();
    if (rc != MCP_W_OK) {
        free(line);
        ret = mcp_throw_err(ctx, "MCPClient.%s: %s", j->method ? j->method : "call",
            why[0] ? why : "request failed");
        goto cleanup;
    }
    ret = mcp_parse_rpc_result(ctx, line);
    free(line);
    if (JS_IsException(ret))
        goto cleanup;

    if (j->kind == MCP_JOB_PING) {
        JS_FreeValue(ctx, ret);
        ret = JS_UNDEFINED;
    } else if (j->kind == MCP_JOB_LIST_TOOLS) {
        JSValue tv = JS_GetPropertyStr(ctx, ret, "tools");
        JS_FreeValue(ctx, ret);
        if (JS_IsException(tv) || !JS_IsArray(ctx, tv)) {
            if (!JS_IsException(tv)) {
                JS_FreeValue(ctx, tv);
                ret = JS_ThrowTypeError(ctx, "MCPClient.listTools: server response missing tools array");
            } else {
                ret = JS_EXCEPTION;
            }
        } else {
            ret = tv;
        }
    } else if (j->kind == MCP_JOB_LIST_RESOURCES) {
        JSValue rv = JS_GetPropertyStr(ctx, ret, "resources");
        JS_FreeValue(ctx, ret);
        if (JS_IsException(rv) || !JS_IsArray(ctx, rv)) {
            if (!JS_IsException(rv)) {
                JS_FreeValue(ctx, rv);
                ret = JS_ThrowTypeError(ctx, "MCPClient.listResources: server response missing resources array");
            } else {
                ret = JS_EXCEPTION;
            }
        } else {
            ret = rv;
        }
    } else if (j->kind == MCP_JOB_READ_RESOURCE) {
        JSValue cv = JS_GetPropertyStr(ctx, ret, "contents");
        JS_FreeValue(ctx, ret);
        if (JS_IsException(cv) || !JS_IsArray(ctx, cv)) {
            if (!JS_IsException(cv)) {
                JS_FreeValue(ctx, cv);
                ret = JS_ThrowTypeError(ctx, "MCPClient.readResource: server response missing contents array");
            } else {
                ret = JS_EXCEPTION;
            }
        } else {
            JSValue first = JS_GetPropertyUint32(ctx, cv, 0);
            JS_FreeValue(ctx, cv);
            ret = first;
        }
    } else if (j->kind == MCP_JOB_LIST_PROMPTS) {
        JSValue pv = JS_GetPropertyStr(ctx, ret, "prompts");
        JS_FreeValue(ctx, ret);
        if (JS_IsException(pv) || !JS_IsArray(ctx, pv)) {
            if (!JS_IsException(pv)) {
                JS_FreeValue(ctx, pv);
                ret = JS_ThrowTypeError(ctx, "MCPClient.listPrompts: server response missing prompts array");
            } else {
                ret = JS_EXCEPTION;
            }
        } else {
            ret = pv;
        }
    }

cleanup:
    free(j->method);
    free(j->payload);
    JS_FreeValue(ctx, j->owner);
    mcp_client_unref(c);
    free(j);
    return ret;
}

static JSValue mcp_client_start_rpc(JSContext* ctx, JSValueConst this_val, mcp_client_t* c,
    int kind, const char* method, JSValue params)
{
    JSValue req = JS_NewObject(ctx), js, p;
    const char* s;
    size_t len = 0;
    mcp_client_job_t* j;
    int64_t id = c->next_id++;

    if (JS_IsException(req)) {
        JS_FreeValue(ctx, params);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    JS_SetPropertyStr(ctx, req, "jsonrpc", JS_NewString(ctx, "2.0"));
    JS_SetPropertyStr(ctx, req, "id", JS_NewInt64(ctx, id));
    JS_SetPropertyStr(ctx, req, "method", JS_NewString(ctx, method));
    if (!JS_IsUndefined(params))
        JS_SetPropertyStr(ctx, req, "params", params);
    js = JS_JSONStringify(ctx, req, JS_UNDEFINED, JS_UNDEFINED);
    JS_FreeValue(ctx, req);
    if (JS_IsException(js))
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    s = JS_ToCStringLen(ctx, &len, js);
    JS_FreeValue(ctx, js);
    if (!s)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    j = (mcp_client_job_t*)calloc(1, sizeof *j);
    if (!j || !(j->payload = (char*)malloc(len + 1)) || !(j->method = strdup(method))) {
        JS_FreeCString(ctx, s);
        if (j) {
            free(j->payload);
            free(j->method);
            free(j);
        }
        JS_ThrowOutOfMemory(ctx);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    memcpy(j->payload, s, len + 1);
    j->payload_len = len;
    JS_FreeCString(ctx, s);
    j->c = mcp_client_ref(c);
    j->owner = JS_DupValue(ctx, this_val);
    j->kind = kind;
    j->req_id = id;
    p = dyn_fiber_start(ctx, mcp_client_job_entry, j);
    if (JS_IsException(p)) {
        free(j->method);
        free(j->payload);
        JS_FreeValue(ctx, j->owner);
        mcp_client_unref(c);
        free(j);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    return p;
}

static JSValue mcp_client_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_this(ctx, this_val);
    JSValue params, info;
    int st;
    (void)argc;
    (void)argv;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    st = mcp_client_get_state(c);
    if (st != MCP_STATE_IDLE) {
        JS_ThrowTypeError(ctx, "MCPClient.connect: client must be idle (state=%d)", st);
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    mcp_client_set_state(c, MCP_STATE_INITIALIZING);
    params = JS_NewObject(ctx);
    info = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, info, "name", JS_NewString(ctx, c->client_name));
    JS_SetPropertyStr(ctx, info, "version", JS_NewString(ctx, c->client_version));
    JS_SetPropertyStr(ctx, params, "protocolVersion", JS_NewString(ctx, MCP_PROTOCOL_VERSION));
    JS_SetPropertyStr(ctx, params, "capabilities", JS_NewObject(ctx));
    JS_SetPropertyStr(ctx, params, "clientInfo", info);
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_CONNECT, "initialize", params);
}

static mcp_client_t* mcp_client_ready(JSContext* ctx, JSValueConst this_val, const char* who)
{
    mcp_client_t* c = mcp_client_this(ctx, this_val);
    if (!c)
        return NULL;
    if (mcp_client_get_state(c) != MCP_STATE_READY) {
        JS_ThrowTypeError(ctx, "MCPClient.%s: client is not connected", who);
        return NULL;
    }
    return c;
}

static JSValue mcp_client_ping(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "ping");
    (void)argc;
    (void)argv;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_PING, "ping", JS_UNDEFINED);
}

static const char* const mcp_list_opts_keys[] = { "cursor" };

static JSValue mcp_list_params(JSContext* ctx, int argc, JSValueConst* argv, const char* who, int* err)
{
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    char* cur;
    JSValue params;
    *err = 0;
    if (JS_IsUndefined(opts))
        return JS_UNDEFINED;
    if (ai_opts_check(ctx, opts, who, mcp_list_opts_keys, (int)countof(mcp_list_opts_keys)) < 0) {
        *err = 1;
        return JS_UNDEFINED;
    }
    cur = ai_opt_str(ctx, opts, "cursor", who, err);
    if (*err)
        return JS_UNDEFINED;
    if (!cur)
        return JS_UNDEFINED;
    params = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, params, "cursor", JS_NewString(ctx, cur));
    free(cur);
    return params;
}

static JSValue mcp_client_list_tools(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "listTools");
    int err = 0;
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    params = mcp_list_params(ctx, argc, argv, "MCPClient.listTools", &err);
    if (err)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_LIST_TOOLS, "tools/list", params);
}

static JSValue mcp_client_call_tool(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "callTool");
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "MCPClient.callTool: name must be a non-empty string");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    {
        const char* s = dyn_nat_cstring_nonul(ctx, argv[0], "name");
        if (!s)
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        int empty = !*s;
        JS_FreeCString(ctx, s);
        if (empty) {
            JS_ThrowTypeError(ctx, "MCPClient.callTool: name must be a non-empty string");
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        }
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1]))) {
        JS_ThrowTypeError(ctx, "MCPClient.callTool: args must be an object");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    params = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, params, "name", JS_DupValue(ctx, argv[0]));
    JS_SetPropertyStr(ctx, params, "arguments",
        (argc > 1 && !JS_IsUndefined(argv[1])) ? JS_DupValue(ctx, argv[1]) : JS_NewObject(ctx));
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_CALL_TOOL, "tools/call", params);
}

static JSValue mcp_client_list_resources(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "listResources");
    int err = 0;
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    params = mcp_list_params(ctx, argc, argv, "MCPClient.listResources", &err);
    if (err)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_LIST_RESOURCES, "resources/list", params);
}

static JSValue mcp_client_read_resource(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "readResource");
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "MCPClient.readResource: uri must be a non-empty string");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    {
        const char* s = dyn_nat_cstring_nonul(ctx, argv[0], "uri");
        if (!s)
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        int empty = !*s;
        JS_FreeCString(ctx, s);
        if (empty) {
            JS_ThrowTypeError(ctx, "MCPClient.readResource: uri must be a non-empty string");
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        }
    }
    params = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, params, "uri", JS_DupValue(ctx, argv[0]));
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_READ_RESOURCE, "resources/read", params);
}

static JSValue mcp_client_list_prompts(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "listPrompts");
    int err = 0;
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    params = mcp_list_params(ctx, argc, argv, "MCPClient.listPrompts", &err);
    if (err)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_LIST_PROMPTS, "prompts/list", params);
}

static JSValue mcp_client_get_prompt(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_ready(ctx, this_val, "getPrompt");
    JSValue params;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "MCPClient.getPrompt: name must be a non-empty string");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    {
        const char* s = dyn_nat_cstring_nonul(ctx, argv[0], "name");
        if (!s)
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        int empty = !*s;
        JS_FreeCString(ctx, s);
        if (empty) {
            JS_ThrowTypeError(ctx, "MCPClient.getPrompt: name must be a non-empty string");
            return hc_promise_rejected(ctx, JS_EXCEPTION);
        }
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1]))) {
        JS_ThrowTypeError(ctx, "MCPClient.getPrompt: args must be an object");
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    }
    params = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, params, "name", JS_DupValue(ctx, argv[0]));
    JS_SetPropertyStr(ctx, params, "arguments",
        (argc > 1 && !JS_IsUndefined(argv[1])) ? JS_DupValue(ctx, argv[1]) : JS_NewObject(ctx));
    return mcp_client_start_rpc(ctx, this_val, c, MCP_JOB_GET_PROMPT, "prompts/get", params);
}

static JSValue mcp_client_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_this(ctx, this_val);
    mcp_client_job_t* j;
    JSValue p;
    int st;
    (void)argc;
    (void)argv;
    if (!c)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    dyn_mutex_lock(&c->mu);
    st = c->state;
    if (st == MCP_STATE_CLOSED || st == MCP_STATE_CLOSING) {
        dyn_mutex_unlock(&c->mu);
        return hc_promise_resolved(ctx, JS_UNDEFINED);
    }
    c->state = MCP_STATE_CLOSING;
    pthread_cond_broadcast(&c->cv);
    dyn_mutex_unlock(&c->mu);
    mcp_client_abort_waiters(c);
    j = (mcp_client_job_t*)calloc(1, sizeof *j);
    if (!j) {
        mcp_client_kill_child(c, 0);
        mcp_client_set_state(c, MCP_STATE_CLOSED);
        return hc_promise_resolved(ctx, JS_UNDEFINED);
    }
    j->c = mcp_client_ref(c);
    j->owner = JS_DupValue(ctx, this_val);
    j->kind = MCP_JOB_CLOSE;
    p = dyn_fiber_start(ctx, mcp_client_job_entry, j);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, j->owner);
        free(j);
        mcp_client_kill_child(c, 0);
        mcp_client_set_state(c, MCP_STATE_CLOSED);
        mcp_client_unref(c);
        return hc_promise_resolved(ctx, JS_UNDEFINED);
    }
    return p;
}

static JSValue mcp_client_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mcp_client_t* c = mcp_client_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!c)
        return JS_EXCEPTION;
    if (mcp_client_get_state(c) != MCP_STATE_CLOSED) {
        mcp_client_set_state(c, MCP_STATE_CLOSED);
        mcp_client_abort_waiters(c);
        mcp_client_kill_child(c, 0);
    }
    return JS_UNDEFINED;
}

static JSValue mcp_client_get_closed(JSContext* ctx, JSValueConst this_val)
{
    mcp_client_t* c = mcp_client_this(ctx, this_val);
    int st;
    if (!c)
        return JS_EXCEPTION;
    st = mcp_client_get_state(c);
    return JS_NewBool(ctx, st == MCP_STATE_CLOSING || st == MCP_STATE_CLOSED);
}

static const JSCFunctionListEntry mcp_client_proto[] = {
    JS_CFUNC_DEF("connect", 0, mcp_client_connect),
    JS_CFUNC_DEF("ping", 0, mcp_client_ping),
    JS_CFUNC_DEF("listTools", 0, mcp_client_list_tools),
    JS_CFUNC_DEF("callTool", 2, mcp_client_call_tool),
    JS_CFUNC_DEF("listResources", 0, mcp_client_list_resources),
    JS_CFUNC_DEF("readResource", 1, mcp_client_read_resource),
    JS_CFUNC_DEF("listPrompts", 0, mcp_client_list_prompts),
    JS_CFUNC_DEF("getPrompt", 2, mcp_client_get_prompt),
    JS_CFUNC_DEF("close", 0, mcp_client_close),
    JS_CFUNC_DEF("dispose", 0, mcp_client_dispose),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, mcp_client_dispose),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, mcp_client_close),
    JS_CGETSET_DEF("closed", mcp_client_get_closed, NULL),
};

int ai_mcp_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &ai_mcp_server_class_id, &ai_mcp_server_class,
            mcp_server_proto, (int)countof(mcp_server_proto),
            (JSCFunction*)mcp_server_ctor, "MCPServer")
        < 0)
        return -1;
    return dyn_register_class(ctx, m, &ai_mcp_client_class_id, &ai_mcp_client_class,
        mcp_client_proto, (int)countof(mcp_client_proto),
        (JSCFunction*)mcp_client_ctor, "MCPClient");
}

#endif

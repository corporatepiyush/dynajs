#ifndef DYNAJS_LIBC_H
#define DYNAJS_LIBC_H

#include <stdio.h>
#include <stdlib.h>

#include "dynajs.h"

#ifdef __cplusplus
extern "C" {
#endif

void dyn_wmsg_set_allocator(void* (*alloc_fn)(size_t),
    void (*free_fn)(void*));
int js_std_add_helpers(JSContext* ctx, int argc, char** argv);
int js_std_loop(JSContext* ctx);
void js_std_set_io_reactor(JSContext* ctx, int fd,
    void (*drain)(void* udata), void* udata);
void js_std_set_io_reactor_weak_rt(JSRuntime* rt, int weak);
void js_std_set_io_reactor_detach(JSContext* ctx, void (*detach)(JSRuntime* rt));
void js_std_set_job_error_rt(JSRuntime* rt, JSValue exc);
int js_std_job_error_pending_rt(JSRuntime* rt);
int js_std_take_job_error_ctx(JSContext* ctx);
void js_std_set_io_reactor_rt(JSRuntime* rt, int fd,
    void (*drain)(void* udata), void* udata);
void js_std_set_io_reactor_wait(JSContext* ctx,
    int (*wait)(void* udata, int timeout_ms));
void js_std_set_io_reactor_wait_rt(JSRuntime* rt,
    int (*wait)(void* udata, int timeout_ms));
void js_std_set_io_reactor_wait_us(JSContext* ctx,
    int (*wait)(void* udata, int64_t timeout_us));
void js_std_set_io_reactor_watch(JSContext* ctx,
    int (*watch)(void* udata, int fd, void (*ready)(void* arg), void* arg),
    int (*unwatch)(void* udata, int fd));
JSValue js_std_await(JSContext* ctx, JSValue obj);
int js_fetch_install(JSContext* ctx, JSValueConst global_obj);
int js_fetch_is_response(JSValueConst v);
int js_fetch_response_parts(JSContext* ctx, JSValueConst v, int* status, JSValue* body,
    int (*hdr)(JSContext* ctx, void* ud, const char* name, size_t nlen, JSValueConst value), void* ud);
JSValue js_streams_ns(JSContext* ctx);
JSValue js_dom_exception(JSContext* ctx, const char* name, const char* msg);
JSValue js_throw_dom_exception(JSContext* ctx, const char* name, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
int js_is_dom_exception(JSValueConst v);
int js_streams_kind(JSValueConst x);
JSValue js_streams_reader_open(JSContext* ctx, JSValueConst rs);
JSValue js_streams_reader_read(JSContext* ctx, JSValueConst reader);
void js_streams_reader_close(JSContext* ctx, JSValueConst reader, int cancel);
JSValue js_streams_transfer_prepare(JSContext* ctx, JSValueConst msg, JSValueConst transfer);
JSValue js_streams_transfer_revive(JSContext* ctx, JSValue data);
JSValue js_dom_exception_copy(JSContext* ctx, JSValueConst v);
JSValue js_streams_call(JSContext* ctx, const char* name, int argc, JSValueConst* argv);
typedef struct DynSockStreamOps {
    int64_t (*buffered)(JSContext* ctx, JSValueConst conn);
    int (*write_bytes)(JSContext* ctx, JSValueConst conn, const uint8_t* p, size_t len);
    int (*pause_resume)(JSContext* ctx, JSValueConst conn, int resume);
    int (*end_close)(JSContext* ctx, JSValueConst conn, int is_close);
} DynSockStreamOps;
void js_streams_register_sock_ops(const DynSockStreamOps* ops);
JSValue js_streams_file(JSContext* ctx, const char* path, int writable, JSValueConst opts);
JSValue js_streams_lines(JSContext* ctx, int argc, JSValueConst* argv, int ndjson);
typedef struct JSLoopPost {
    struct JSLoopPost* next;
    void (*fn)(JSContext* ctx, void* udata);
    void* udata;
} JSLoopPost;
void* js_std_loop_hold(JSContext* ctx);
void js_std_loop_release(JSContext* ctx);
void js_std_loop_post(void* handle, JSLoopPost* node);
void js_std_loop_unpost(void* handle, JSLoopPost* node);
int js_std_loop_wait_posts(JSContext* ctx);
void js_std_set_shutdown_hook(JSContext* ctx, void (*hook)(JSRuntime* rt));
void js_std_init_handlers(JSRuntime* rt);
void js_std_free_handlers(JSRuntime* rt);
void js_std_dump_error(JSContext* ctx);
int js_std_runtime_is_main(JSRuntime* rt);
uint8_t* js_load_file(JSContext* ctx, size_t* pbuf_len, const char* filename);
int js_module_set_import_meta(JSContext* ctx, JSValueConst func_val,
    JS_BOOL use_realpath, JS_BOOL is_main);
int js_module_test_json(JSContext* ctx, JSValueConst attributes);
int js_module_check_attributes(JSContext* ctx, void* opaque, JSValueConst attributes);
JSModuleDef* js_module_loader(JSContext* ctx,
    const char* module_name, void* opaque,
    JSValueConst attributes);
int dyna_repl_eval(JSContext* ctx);
JSValue js_eval_script(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue js_loadScript(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
void js_std_promise_rejection_tracker(JSContext* ctx, JSValueConst promise,
    JSValueConst reason,
    JS_BOOL is_handled, void* opaque);
void js_std_set_worker_new_context_func(JSContext* (*func)(JSRuntime* rt));
#define JS_PX_KILL_ALL 1
#define JS_PX_KILL_SIG 2
#define JS_PX_SIG_HANDLER 0
#define JS_PX_SIG_DEFAULT 1
#define JS_PX_SIG_IGNORE 2
int js_px_open(const char* path, int flags, int mode);
int64_t js_px_rw(int fd, int is_write, uint8_t* buf, size_t len, int64_t pos);
int64_t js_px_seek(int fd, int64_t off, int whence);
int js_px_close(JSContext* ctx, int fd);
int js_px_dup(int fd);
int js_px_dup2(JSContext* ctx, int fd, int fd2);
int js_px_pipe(int fds[2]);
int js_px_waitpid(int pid, int* status, int options);
int js_px_kill(int pid, int sig);
int js_px_isatty(int fd);
int js_px_winsize(int fd, int* cols, int* rows);
int js_px_tty_raw(int fd, int raw);
double js_px_now_ms(void);
int js_px_signal_pending(JSContext* ctx);
int js_px_sleep(JSContext* ctx, double ms, int stop_on_signal);
int js_px_set_fd_handler(JSContext* ctx, int fd, int is_write, JSValueConst func, const char* who);
int js_px_set_signal(JSContext* ctx, uint32_t sig_num, int mode, JSValueConst func, const char* who);
void js_px_loop_stats(JSContext* ctx, uint64_t vals[9]);
JSValue js_px_loop_stats_object(JSContext* ctx);
void js_px_exit(int status);
JSValue js_blob_open_file(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue js_worker_constructor(JSContext* ctx);
extern int js_std_test_hooks_enabled;
int js_std_add_test_hooks(JSContext* ctx, JSValueConst global_obj);

#ifdef __cplusplus
}
#endif

#endif

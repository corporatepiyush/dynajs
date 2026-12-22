#ifndef DYN_CHILDREG_H
#define DYN_CHILDREG_H

#include <signal.h>
#include <sys/types.h>

#define DYN_CHILDREG_MAX 4096
#define DYN_CHILDREG_GRACE_MS 2000

void dyn_childreg_block(sigset_t* old);
void dyn_childreg_unblock(const sigset_t* old);
void dyn_childreg_add(pid_t pgid);
void dyn_childreg_del(pid_t pgid);
int dyn_childreg_is_handler(const struct sigaction* sa);
void dyn_childreg_kill_all(int grace_ms);
void dyn_childreg_kill_now(void);

/* Hook run first by dyn_childreg_kill_all, in signal context: it must be async-signal-safe. */
void dyn_childreg_set_prekill(void (*fn)(void));

/* Hook run by dyn_childreg_kill_now just before the hard-stop _exit, from the watchdog thread: it must be async-signal-safe. */
void dyn_childreg_set_exit_hook(void (*fn)(void));
int dyn_proc_exit_fd(pid_t pid);

/* Marks a termination handler that cleans up and re-raises to the default action: a later dyn_childreg_add hooks over it. */
void dyn_childreg_set_chain(void (*fn)(int));

#endif

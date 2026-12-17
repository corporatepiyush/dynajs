#ifndef CRON_INTERNAL_H
#define CRON_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CRON)

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-cronk.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

JSClassID cron_schedule_class_id(void);
JSValue cron_schedule_construct(JSContext* ctx, JSValueConst expression, JSValueConst options);
int cron_schedule_reboot(JSValueConst v);
int cron_scheduler_register(JSContext* ctx, JSModuleDef* m);

#endif

#endif

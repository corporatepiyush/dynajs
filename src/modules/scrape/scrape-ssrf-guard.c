#include "scrape-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SCRAPE)
#define FE_MAX_HOSTS 256

// Returns a pointer into f->hosts: valid only until the next fe_host call (realloc or recycling of slot 0)
fe_host_t* fe_host(fe_t* f, const char* host)
{
    size_t i;
    for (i = 0; i < f->n_hosts; i++)
        if (!strcmp(f->hosts[i].host, host))
            return &f->hosts[i];
    if (f->n_hosts >= FE_MAX_HOSTS) {
        fe_host_t* v = &f->hosts[0];
        char* dup = strdup(host);
        if (!dup)
            return NULL;
        char* old = v->host;
        rb_t* orb = v->robots;
        memset(v, 0, sizeof(*v));
        v->host = dup;
        free(old);
        if (orb)
            rb_free(orb);
        return v;
    }
    if (f->n_hosts == f->cap_hosts) {
        size_t nc = f->cap_hosts ? f->cap_hosts * 2 : 8;
        fe_host_t* nh = (fe_host_t*)realloc(f->hosts, nc * sizeof(*nh));
        if (!nh)
            return NULL;
        f->hosts = nh;
        f->cap_hosts = nc;
    }
    {
        fe_host_t* slot = &f->hosts[f->n_hosts];
        memset(slot, 0, sizeof(*slot));
        slot->host = strdup(host);
        if (!slot->host)
            return NULL;
        f->n_hosts++;
        return slot;
    }
}

double fe_host_floor_ms(const fe_t* f, const fe_host_t* h)
{
    double floor_ms = f->min_delay_ms;
    if (h->robots && h->robots->delay > 0) {
        double cd = h->robots->delay * 1000.0;
        if (cd > floor_ms)
            floor_ms = cd;
    }
    return floor_ms;
}
#endif

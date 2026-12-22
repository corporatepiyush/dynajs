#include <stdlib.h>
#include <string.h>

#include "../dyn-s3k.h"
#include "../xmlscan/xmlscan.h"

void s3k_doc_free(s3k_doc_t* d)
{
    free(d->v);
    d->v = NULL;
    d->n = d->cap = 0;
    dyn_sb_free(&d->pool);
}

static const char* s3k_local(const char* name, size_t* n)
{
    const char* colon = (const char*)memchr(name, ':', *n);
    if (colon) {
        *n -= (size_t)(colon + 1 - name);
        return colon + 1;
    }
    return name;
}

static int32_t s3k_add(s3k_doc_t* d, int32_t parent, const char* name, size_t nn, uint32_t max_nodes)
{
    s3k_node_t* x;
    if (d->n >= max_nodes)
        return -1;
    if (d->n == d->cap) {
        uint32_t nc = d->cap ? d->cap * 2 : 32;
        s3k_node_t* nv = (s3k_node_t*)realloc(d->v, (size_t)nc * sizeof *nv);
        if (!nv)
            return -2;
        d->v = nv;
        d->cap = nc;
    }
    x = &d->v[d->n];
    memset(x, 0, sizeof *x);
    x->parent = parent;
    x->child = x->next = x->last = -1;
    name = s3k_local(name, &nn);
    x->name = (uint32_t)d->pool.n;
    x->name_len = (uint32_t)nn;
    dyn_sb_put(&d->pool, name, nn);
    dyn_sb_putc(&d->pool, 0);
    x->text = (uint32_t)d->pool.n;
    if (parent >= 0) {
        s3k_node_t* p = &d->v[parent];
        if (p->last < 0)
            p->child = (int32_t)d->n;
        else
            d->v[p->last].next = (int32_t)d->n;
        p->last = (int32_t)d->n;
        p->text_len = 0;
    }
    return (int32_t)d->n++;
}

static void s3k_close_node(s3k_doc_t* d, int32_t at)
{
    s3k_node_t* x = &d->v[at];
    if (x->child < 0)
        dyn_sb_putc(&d->pool, 0);
    else
        x->text = x->name + x->name_len;
}

static int s3k_walk(s3k_doc_t* d, xml_scan_t* s, xml_ev_t* ev, uint32_t max_nodes)
{
    int32_t top = -1;
    int depth = 0, roots = 0;
    for (;;) {
        int r = xml_step(s, ev);
        if (r == XS_END)
            break;
        if (r != XS_EVENT)
            return ev->text.oom || ev->abuf.oom ? S3K_XML_OOM : S3K_XML_BAD;
        if (ev->kind == XEV_OPEN) {
            int32_t at;
            if ((top < 0 && roots++) || depth >= XML_MAX_DEPTH)
                return S3K_XML_BAD;
            at = s3k_add(d, top, ev->name, ev->nlen, max_nodes);
            if (at < 0)
                return at == -2 ? S3K_XML_OOM : S3K_XML_BAD;
            if (ev->selfclose) {
                s3k_close_node(d, at);
            } else {
                top = at;
                depth++;
            }
        } else if (ev->kind == XEV_CLOSE) {
            size_t nn = ev->nlen;
            const char* name = s3k_local(ev->name, &nn);
            if (top < 0 || nn != d->v[top].name_len || memcmp(d->pool.p + d->v[top].name, name, nn))
                return S3K_XML_BAD;
            s3k_close_node(d, top);
            top = d->v[top].parent;
            depth--;
        } else if (ev->kind == XEV_TEXT || ev->kind == XEV_CDATA) {
            if (top < 0) {
                if (ev->kind != XEV_TEXT || !xml_all_space(ev->text.p, ev->text.n))
                    return S3K_XML_BAD;
            } else if (d->v[top].child < 0 && ev->text.n) {
                dyn_sb_put(&d->pool, (const char*)ev->text.p, ev->text.n);
                d->v[top].text_len += (uint32_t)ev->text.n;
            }
        } else if (ev->kind == XEV_SKIP) {
            return S3K_XML_BAD;
        }
        if (d->pool.oom)
            return S3K_XML_OOM;
    }
    return top < 0 && roots == 1 ? S3K_XML_OK : S3K_XML_BAD;
}

int s3k_xml_parse(s3k_doc_t* d, const char* xml, size_t n, uint32_t max_nodes)
{
    xml_scan_t s;
    xml_ev_t* ev;
    int rc;
    memset(d, 0, sizeof *d);
    dyn_sb_init(&d->pool);
    if (n >= XML_MAX_INPUT)
        return S3K_XML_BAD;
    if (n >= 3 && !memcmp(xml, "\xEF\xBB\xBF", 3)) {
        xml += 3;
        n -= 3;
    }
    ev = (xml_ev_t*)calloc(1, sizeof *ev);
    if (!ev)
        return S3K_XML_OOM;
    memset(&s, 0, sizeof s);
    s.buf.p = (uint8_t*)(uintptr_t)xml;
    s.buf.n = n;
    s.final = 1;
    s.bom_done = 1;
    rc = s3k_walk(d, &s, ev, max_nodes);
    xb_free(&ev->text);
    xb_free(&ev->abuf);
    free(ev);
    if (rc != S3K_XML_OK)
        s3k_doc_free(d);
    return rc;
}

int s3k_name_is(const s3k_doc_t* d, int32_t node, const char* name)
{
    size_t n = strlen(name);
    return node >= 0 && (uint32_t)node < d->n && d->v[node].name_len == n
        && !memcmp(d->pool.p + d->v[node].name, name, n);
}

static int32_t s3k_seek(const s3k_doc_t* d, int32_t at, const char* name)
{
    while (at >= 0 && !s3k_name_is(d, at, name))
        at = d->v[at].next;
    return at;
}

int32_t s3k_child(const s3k_doc_t* d, int32_t node, const char* name)
{
    if (node < 0 || (uint32_t)node >= d->n)
        return -1;
    return s3k_seek(d, d->v[node].child, name);
}

int32_t s3k_sibling(const s3k_doc_t* d, int32_t node, const char* name)
{
    if (node < 0 || (uint32_t)node >= d->n)
        return -1;
    return s3k_seek(d, d->v[node].next, name);
}

const char* s3k_text(const s3k_doc_t* d, int32_t node, size_t* len)
{
    if (node < 0 || (uint32_t)node >= d->n) {
        *len = 0;
        return "";
    }
    *len = d->v[node].text_len;
    return d->v[node].text_len ? d->pool.p + d->v[node].text : "";
}

const char* s3k_child_text(const s3k_doc_t* d, int32_t node, const char* name, size_t* len)
{
    return s3k_text(d, s3k_child(d, node, name), len);
}

void s3k_xml_elem(dyn_sb_t* out, const char* name, const char* value, size_t n)
{
    size_t i, run = 0;
    dyn_sb_putc(out, '<');
    dyn_sb_puts(out, name);
    dyn_sb_putc(out, '>');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        const char* e = c == '&' ? "&amp;" : c == '<' ? "&lt;"
            : c == '>'                               ? "&gt;"
            : c == '"'                               ? "&quot;"
                                                     : NULL;
        char num[8];
        if (!e && c >= 0x20)
            continue;
        dyn_sb_put(out, value + run, i - run);
        run = i + 1;
        if (!e) {
            static const char hex[] = "0123456789ABCDEF";
            num[0] = '&';
            num[1] = '#';
            num[2] = 'x';
            num[3] = hex[c >> 4];
            num[4] = hex[c & 15];
            num[5] = ';';
            num[6] = 0;
            e = num;
        }
        dyn_sb_puts(out, e);
    }
    dyn_sb_put(out, value + run, n - run);
    dyn_sb_puts(out, "</");
    dyn_sb_puts(out, name);
    dyn_sb_putc(out, '>');
}

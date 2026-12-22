#ifndef DYN_MARKDOWN_MARKDOWN_H
#define DYN_MARKDOWN_MARKDOWN_H

#include "../htmlkit/htmlkit.h"

#define MD_MAX_INPUT (16u << 20)
#define MD_NEST_MAX 100

int dyn_md_render_html(const char* s, size_t n, int allow_html, int heading_ids,
    hb_t* out);

/* dyn_md_render_html plus GFM extended autolinks: bare www., http(s):// and email addresses become links. */
int dyn_md_render_html_autolinks(const char* s, size_t n, int allow_html, int heading_ids,
    hb_t* out);

/* dyn_md_render_html without raw HTML or ids, with link URLs unfiltered and <ol start="N">: not safe HTML,
   only for a renderer that applies its own URL allowlist and escaping. */
int dyn_md_render_html_raw_urls(const char* s, size_t n, hb_t* out);

#endif

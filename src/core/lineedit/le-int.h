#ifndef LE_INT_H
#define LE_INT_H

#include <stdlib.h>
#include <string.h>

#include "../dyn-lineedit.h"
#include "../dyn-unicode-width.h"

#define LE_GAP_MIN 16
#define LE_CHUNK_MAX 4096
#define LE_KIND_TYPE 1
#define LE_KIND_BS 2
#define LE_KIND_DEL 3

enum {
    C_NONE,
    C_ENTER,
    C_ENTER_ALT,
    C_CANCEL,
    C_EOF_OR_DELETE,
    C_BOL,
    C_EOL,
    C_FWD_CHAR,
    C_BACK_CHAR,
    C_FWD_WORD,
    C_BACK_WORD,
    C_PREV_LINE,
    C_NEXT_LINE,
    C_HIST_FIRST,
    C_HIST_LAST,
    C_HSEARCH_BACK,
    C_HSEARCH_FWD,
    C_ISEARCH_BACK,
    C_ISEARCH_FWD,
    C_DEL_CHAR,
    C_BACK_DEL_CHAR,
    C_KILL_LINE,
    C_KILL_BACK_LINE,
    C_WORD_RUBOUT,
    C_KILL_WORD,
    C_BACK_KILL_WORD,
    C_YANK,
    C_YANK_POP,
    C_TRANSPOSE_CHARS,
    C_TRANSPOSE_WORDS,
    C_UPCASE,
    C_DOWNCASE,
    C_CAPITALIZE,
    C_UNDO,
    C_REDO,
    C_NEWLINE,
    C_COMPLETE,
    C_MENU,
    C_MENU_BACK,
    C_CLEAR,
    C_ABORT,
    C_VI_NORMAL,
    C_PREFIX_ESC,
    C_PREFIX_CX,
    C_SELF,
    C_COUNT
};

enum {
    KB_SPACE = 0x200000,
    KB_ENTER,
    KB_TAB,
    KB_BACKSPACE,
    KB_DELETE,
    KB_ESC,
    KB_LEFT,
    KB_RIGHT,
    KB_UP,
    KB_DOWN,
    KB_HOME,
    KB_END,
    KB_PAGEUP,
    KB_PAGEDOWN,
    KB_INSERT,
    KB_FN,
    KB_N
};

#define MOD_C 1u
#define MOD_M 2u
#define MOD_S 4u

typedef struct {
    uint32_t mods, base;
    uint8_t text[LE_KEY_NAME_MAX];
    size_t ntext;
} le_keyspec;

typedef struct {
    size_t pos, ndel, nins, off, cur0, cur1;
    uint8_t kind;
} le_urec;

typedef struct {
    uint8_t* p;
    size_t n;
} le_blob;

typedef struct {
    uint32_t mods, base;
    uint8_t cmd;
} le_bindent;

typedef struct {
    uint32_t id, n;
    uint8_t* p;
} le_hedit;

struct le_comp {
    le_t* e;
    size_t replace;
    int nomem;
};

struct le {
    le_cfg_t c;
    uint8_t* mask;
    size_t mask_len;
    uint8_t secure, busy;
    uw_opts uo;
    uint8_t* b;
    size_t cap, gap, gend, nl;
    size_t cols, prompt_w, goal;
    uint8_t goal_ok;
    uint8_t* ua;
    size_t ua_n, ua_cap;
    le_urec* ur;
    size_t ur_n, ur_cap, ur_cur;
    le_blob* kr;
    size_t kr_n, kr_cap, kr_bytes;
    size_t y_start, y_len, y_idx;
    uint8_t last_cmd, this_cmd, kprev, knext, pend;
    uint8_t vi_norm, vi_wait;
    uint32_t vi_count, vi_op, vi_opcount, vi_fc, vi_ft;
    uint8_t* ha;
    size_t ha_n, ha_cap, ha_dead;
    size_t* ho;
    uint32_t *hl, *hh, *hid;
    size_t hs, he, hcap, h_bytes;
    uint32_t next_id;
    uint64_t* ht;
    size_t ht_cap, ht_used;
    size_t h_pos;
    uint8_t* h_cur;
    size_t h_cur_n, h_cur_cur, s_h0;
    uint8_t h_cur_ok, h_view, s_view;
    le_hedit* hx;
    size_t hx_n, hx_cap, hx_bytes;
    uint8_t* h_prefix;
    size_t h_prefix_n;
    uint8_t s_on, s_back, s_fail;
    uint8_t* sq;
    size_t sq_n, sq_cap, s_pos, s_save_cur, s_hit;
    uint8_t* s_save;
    size_t s_save_n;
    uint8_t s_save_ok;
    uint8_t* cb;
    size_t cb_n, cb_cap;
    size_t* cl;
    size_t cl_n, cl_cap;
    size_t c_replace, c_idx, cur_row, cur_col, mask_w;
    uint8_t c_shown, c_menu;
    uint8_t* c_orig;
    size_t c_orig_n, c_ins_n;
    le_row_t* rows;
    size_t rows_n, rows_cap;
    uint8_t* disp;
    size_t disp_n, disp_cap;
    le_bindent* bind;
    size_t bind_n;
};

void* le_alloc(le_t* e, void* p, size_t n);
int le_grow(le_t* e, void** p, size_t* cap, size_t need, size_t esz);
void le_free_buf(le_t* e, void* p, size_t n, int wipe);

size_t le_len(const le_t* e);
int le_ensure(le_t* e, size_t need);
void le_gap_to(le_t* e, size_t pos);
int le_load(le_t* e, const uint8_t* s, size_t n, size_t cursor);
int le_edit(le_t* e, size_t pos, size_t ndel, const uint8_t* ins, size_t nins, int kind, int record);
void le_undo_reset(le_t* e);
int le_undo(le_t* e);
int le_redo(le_t* e);
void le_begin(le_t* e);
int le_insert_clean(le_t* e, const uint8_t* s, size_t n, size_t limit, int kind);
int le_insert_raw(le_t* e, const uint8_t* s, size_t n, size_t limit, int kind);
uint8_t* le_dup_range(le_t* e, size_t from, size_t to, size_t* n);
int le_kill_push(le_t* e, const uint8_t* s, size_t n, int forward, int append);
int le_yank(le_t* e);
int le_yank_pop(le_t* e);
void le_kill_free(le_t* e);

int le_cp_at(const uint8_t* s, size_t n, uint32_t* cp, size_t* len);
size_t le_next_len(const le_t* e, const uint8_t* s, size_t n);
size_t le_prev_start(const le_t* e, const uint8_t* s, size_t p);
void le_fix_junction(le_t* e);
size_t le_pos_round(const le_t* e, size_t pos);
uint32_t le_cluster_width(const le_t* e, const uint8_t* s, size_t n);
int le_class(const le_t* e, const uint8_t* s, size_t n, int mode);
int le_is_space(const uint8_t* s, size_t n);
const uint8_t* le_at(const le_t* e, size_t pos, size_t* avail);
size_t le_left_start(const le_t* e, size_t p);
size_t le_fwd_char(const le_t* e, size_t p);
size_t le_fwd_word(const le_t* e, size_t p, int mode, int endpos);
size_t le_back_word(const le_t* e, size_t p, int mode);
size_t le_line_start(const le_t* e, size_t p);
size_t le_line_end(const le_t* e, size_t p);
int le_poll(le_t* e, size_t* acc, size_t add);
size_t le_count_lf(const uint8_t* s, size_t n);

int le_hist_init(le_t* e);
void le_hist_free(le_t* e);
int le_hist_prev(le_t* e);
int le_hist_next(le_t* e);
int le_hist_edge(le_t* e, int last);
int le_hist_prefix(le_t* e, int back);
int le_search_start(le_t* e, int back);
int le_search_key(le_t* e, const le_keyspec* k, int cmd, unsigned* ev);
int le_search_text(le_t* e, const uint8_t* s, size_t n, unsigned* ev);
void le_search_end(le_t* e, int keep);
void le_hist_leave(le_t* e);

int le_layout(le_t* e, size_t cols, size_t prompt_w, int text);
int le_vmove(le_t* e, int down, unsigned* ev);

int le_cmd_run(le_t* e, int cmd, unsigned* ev);
int le_comp_run(le_t* e, int dir, unsigned* ev);
void le_comp_reset(le_t* e);
int le_vi_key(le_t* e, const le_keyspec* k, unsigned* ev);
int le_do_key(le_t* e, const le_keyspec* k, unsigned* ev);
int le_parse_key(const char* s, size_t n, le_keyspec* k);
int le_cmd_by_name(const char* s, size_t n);
int le_move_cursor(le_t* e, size_t pos);
int le_case_word(le_t* e, int mode);
int le_transpose_chars(le_t* e);
int le_transpose_words(le_t* e);
int le_kill_range(le_t* e, size_t from, size_t to, int forward);

#endif

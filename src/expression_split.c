// expression_split.c
// 「表情分割」の中身。パーツ上書き(パーツ上書き@PSDToolKit・パーツ上書き@<名前>.ptk)と
// 表情パレット(<キャラ>@表情パレット)を、同じキャラクターID のセリフ準備@PSDToolKit の頭と、立ち絵が出直す所で分割する。
// AviUtl2 の編集の関数(SDK)だけを使い、AviUtl2 の中で動く。
//
// 分ける位置の決まり:
//   - 前後 2 フレーム以内に、同じキャラの同じ種類のオブジェクトの頭か、同じオブジェクトの中で前に分けた所があれば、分けてあるとみなす
//   - オブジェクトの外・終わりの間際(終わりまで 2 フレーム未満)・中間点や動きのあるもの は分けない
//   - 立ち絵(PSDファイル@PSDToolKit)が出直す所(キャラごとに範囲をつなぎ、間が 2 フレームを超えて空いた所。最初に出る所は除く)でも分ける
//     (セリフの頭と前後 2 フレームで重なるものは、セリフの頭として 1 回だけ分ける)
//   - 中間点のある立ち絵を持つキャラは、立ち絵が出直す所を探さない / 相手のセリフの頭(反応)では分けない
//   - 分ける所を決めるときは、選んでいないものも含めて、今のシーンの同じキャラ・同じ種類のオブジェクトをすべて見る。分けるのは選んだものだけ
//   - 種類は 3 つ(パーツ上書き@PSDToolKit / パーツ上書き@<名前>.ptk / 表情パレット)。ほかの種類の頭は、分けてあるかの判断に使わない
//   - 分けたものは、すべて元の値のまま。見るのは今のシーンだけ(AviUtl2 の編集の関数は今のシーンしか見ない)
//   - キャラクターID は大文字と小文字を区別する。キャラクターID が空のパーツ上書きは、キャラが決まらないので分けない
//     (表情パレットは、キャラクターID が空なら、名前の @ の前をキャラとする)
//   この決まりは、作者が前から使っている PowerShell の道具(公開していない)と同じにしてあり、AviUtl2 を使わない試しで結果を比べている
//
// 分け方: オブジェクトの中身の文(get_object_alias)の見出しの部分の frame= を区間の長さ(0,長さ-1)に書き換え、layer=・scene=・focus= を除いて、
//   元を消してから区間ごとに create_object_from_alias で作る。作ったものは、位置と効果 0 の値を読み直して確かめる。
//   1 つでも作れない・合わないときは、そこで止め、2 つ目の編集でそのオブジェクトを消す前の形に作り直す(ss_run_restore)
//
// 「表情分割(中間点)」(0.4.0 から。ss_run_use_midpoints): パーツ上書き@PSDToolKit だけを、分けずに、上の決まりで分ける所と同じ所に
//   中間点を打つ(create_object_section)。パーツ1〜16 は、どの点も元の値のまま瞬間移動にする(区間ごとに表情を変えられる)。
//   分けると、PSDToolKit の sub-ぼよん・sub-ずいっ が、分けた頭ごとに動き直す(オブジェクトの頭からの時間で動くため)。中間点なら頭は 1 つのまま。
//   パーツ上書き@<名前>.ptk と表情パレットは、値が一覧から選ぶもの(--select)で、中間点ごとに変えられないので、そのままにする。
//   打ったあと、中間点の数と位置・パーツ1〜16 の値・ほかの値が変わっていないことを読み直して確かめる。合わないときは、そこで止め、
//   同じ編集の中で、そのオブジェクトを消して元の文から作り直す(作ったものは消さないので、SDK の決まりに合う)

#include "expression_split.h"

#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <aviutl2_plugin2.h>

enum { TOL = 2 }; // 前後 2 フレーム
enum { MAX_OBJECTS = 1000000 };

enum kind {
  kind_other = 0,
  kind_palette = 1, // <キャラ>@表情パレット
  kind_ptk = 2,     // パーツ上書き@<名前>.ptk(PSDToolKit anm2 Editor が作るもの)
  kind_line = 3,    // セリフ準備@PSDToolKit
  kind_stand = 4,   // PSDファイル@PSDToolKit
  kind_ptk_psd = 5, // パーツ上書き@PSDToolKit(PSDToolKit2 に元からあるもの。0.3.0 から)
};

// 分割するもの(パーツ上書き 2 種類と、表情パレット)
static bool is_target_kind(int kind) { return kind == kind_palette || kind == kind_ptk || kind == kind_ptk_psd; }

// パーツ上書き(キャラクターID が空なら分けない)
static bool is_ptk_kind(int kind) { return kind == kind_ptk || kind == kind_ptk_psd; }

enum fail_reason {
  fail_none = 0,
  fail_build = 1,    // 中身の文を書き換えられなかった(何も変えていない)
  fail_delete = 2,   // 元を消せなかった(何も変えていない)
  fail_create = 3,   // 作れなかった
  fail_position = 4, // 作ったものの位置が違った
  fail_value = 5,    // 作ったものの値が違った(中間点: パーツ1〜16 を瞬間移動にできなかった)
  fail_other = 6,    // 中間点: パーツ1〜16 のほかの値が変わった
  fail_api = 7,      // 中間点: 中間点を打つ関数などが無い(何も変えていない)
};

enum { NPARTS = 16 }; // パーツ上書き@PSDToolKit のパーツ1〜16

static char const s_palette_suffix[] = "@表情パレット";
static char const s_ptk_prefix[] = "パーツ上書き@";
static char const s_ptk_suffix[] = ".ptk";
static char const s_ptk_psd_effect[] = "パーツ上書き@PSDToolKit";
static char const s_line_effect[] = "セリフ準備@PSDToolKit";
static char const s_stand_effect[] = "PSDファイル@PSDToolKit";
static char const s_key_effect[] = "effect.name";
static char const s_key_chara[] = "キャラクターID";
static wchar_t const s_ptk_psd_effect_w[] = L"パーツ上書き@PSDToolKit";
static char const s_instant[] = "瞬間移動";

// ---------------------------------------------------------------- 文字列

struct sbuf {
  char *p;
  size_t len;
  size_t cap;
  bool oom;
};

static bool sb_grow(struct sbuf *b, size_t add) {
  if (b->oom) {
    return false;
  }
  if (b->len + add + 1 <= b->cap) {
    return true;
  }
  size_t cap = b->cap ? b->cap : 256;
  while (cap < b->len + add + 1) {
    cap *= 2;
  }
  char *np = (char *)realloc(b->p, cap);
  if (!np) {
    b->oom = true;
    return false;
  }
  b->p = np;
  b->cap = cap;
  return true;
}

static void sb_addn(struct sbuf *b, char const *s, size_t n) {
  if (!sb_grow(b, n)) {
    return;
  }
  memcpy(b->p + b->len, s, n);
  b->len += n;
  b->p[b->len] = '\0';
}

static void sb_add(struct sbuf *b, char const *s) { sb_addn(b, s, strlen(s)); }

static void sb_addf(struct sbuf *b, char const *fmt, ...) {
  char tmp[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  if ((size_t)n < sizeof(tmp)) {
    sb_addn(b, tmp, (size_t)n);
    return;
  }
  if (!sb_grow(b, (size_t)n)) {
    return;
  }
  va_start(ap, fmt);
  vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
  va_end(ap);
  b->len += (size_t)n;
}

// 中身を取り出す(足りなくなっていたら NULL)
static char *sb_take(struct sbuf *b) {
  if (b->oom) {
    free(b->p);
    b->p = NULL;
    return NULL;
  }
  if (!b->p) {
    char *e = (char *)malloc(1);
    if (e) {
      e[0] = '\0';
    }
    return e;
  }
  char *p = b->p;
  b->p = NULL;
  b->len = b->cap = 0;
  return p;
}

static char *dup_n(char const *s, size_t n) {
  char *p = (char *)malloc(n + 1);
  if (!p) {
    return NULL;
  }
  memcpy(p, s, n);
  p[n] = '\0';
  return p;
}

static char *dup_s(char const *s) { return dup_n(s, strlen(s)); }

static wchar_t *dup_w(wchar_t const *s) {
  size_t n = wcslen(s);
  wchar_t *p = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
  if (!p) {
    return NULL;
  }
  memcpy(p, s, (n + 1) * sizeof(wchar_t));
  return p;
}

static bool starts_with(char const *s, size_t n, char const *prefix) {
  size_t m = strlen(prefix);
  return n >= m && memcmp(s, prefix, m) == 0;
}

static bool ends_with_z(char const *s, char const *suffix) {
  size_t n = strlen(s);
  size_t m = strlen(suffix);
  return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

// ---------------------------------------------------------------- 中身の文(エイリアス)を行で読む

struct liter {
  char const *p;
  char const *end;
};

// 次の 1 行(改行と、その前の \r は含めない)
static bool next_line(struct liter *it, char const **ls, size_t *ln) {
  if (it->p >= it->end) {
    return false;
  }
  char const *s = it->p;
  char const *nl = (char const *)memchr(s, '\n', (size_t)(it->end - s));
  char const *e = nl ? nl : it->end;
  it->p = nl ? nl + 1 : it->end;
  size_t n = (size_t)(e - s);
  if (n > 0 && s[n - 1] == '\r') {
    n--;
  }
  *ls = s;
  *ln = n;
  return true;
}

enum sec_kind {
  sec_none = 0,   // 見出しではない
  sec_head = 1,   // [Object] / [0]   オブジェクトの見出し
  sec_effect = 2, // [Object.N] / [0.N]   効果
  sec_other = 3,  // ほかの見出し
};

static int line_section(char const *s, size_t n, int *eff_index) {
  if (n < 2 || s[0] != '[' || s[n - 1] != ']') {
    return sec_none;
  }
  char const *in = s + 1;
  size_t m = n - 2;
  static char const obj[] = "Object";
  size_t const ol = sizeof(obj) - 1;
  char const *rest;
  size_t rl;
  if (m >= ol && memcmp(in, obj, ol) == 0) {
    rest = in + ol;
    rl = m - ol;
  } else {
    size_t k = 0;
    while (k < m && in[k] >= '0' && in[k] <= '9') {
      k++;
    }
    if (k == 0) {
      return sec_other;
    }
    rest = in + k;
    rl = m - k;
  }
  if (rl == 0) {
    return sec_head;
  }
  if (rest[0] != '.' || rl < 2) {
    return sec_other;
  }
  int v = 0;
  for (size_t k = 1; k < rl; k++) {
    if (rest[k] < '0' || rest[k] > '9') {
      return sec_other;
    }
    v = v * 10 + (rest[k] - '0');
    if (v > 100000) {
      return sec_other;
    }
  }
  *eff_index = v;
  return sec_effect;
}

// 数字か「.」(全角の ０〜９ も数える。前からの道具の正規表現 [\d.] に合わせた。.NET の \d は全角の数字も含む)
static size_t digit_or_dot_len(char const *s, size_t n) {
  unsigned char c = (unsigned char)s[0];
  if ((c >= '0' && c <= '9') || c == '.') {
    return 1;
  }
  if (n >= 3 && c == 0xEF && (unsigned char)s[1] == 0xBC && (unsigned char)s[2] >= 0x90 && (unsigned char)s[2] <= 0x99) {
    return 3;
  }
  return 0;
}

// -?[\d.]+ を読む(読めた長さ。読めなければ 0)
static size_t match_number(char const *s, size_t n) {
  size_t i = 0;
  if (i < n && s[i] == '-') {
    i++;
  }
  size_t start = i;
  while (i < n) {
    size_t k = digit_or_dot_len(s + i, n - i);
    if (!k) {
      break;
    }
    i += k;
  }
  return i > start ? i : 0;
}

// 動きのある値(例: X=0.00,100.00,直線移動,0)。正規表現で書くと '^[^=]+=-?[\d.]+,-?[\d.]+,'
static bool is_moving_line(char const *s, size_t n) {
  char const *eq = (char const *)memchr(s, '=', n);
  if (!eq || eq == s) {
    return false;
  }
  size_t i = (size_t)(eq - s) + 1;
  size_t k = match_number(s + i, n - i);
  if (!k) {
    return false;
  }
  i += k;
  if (i >= n || s[i] != ',') {
    return false;
  }
  i++;
  k = match_number(s + i, n - i);
  if (!k) {
    return false;
  }
  i += k;
  return i < n && s[i] == ',';
}

// frame= の値が「数,数」か(正規表現で書くと '^frame=(\d+),(\d+)$')
static bool frame_is_two_numbers(char const *v, size_t n) {
  int parts = 0;
  size_t i = 0;
  for (;;) {
    size_t st = i;
    while (i < n && v[i] >= '0' && v[i] <= '9') {
      i++;
    }
    if (i == st) {
      return false;
    }
    parts++;
    if (i == n) {
      break;
    }
    if (v[i] != ',') {
      return false;
    }
    i++;
  }
  return parts == 2;
}

struct ainfo {
  bool ok;         // 見出しが 1 つで、効果 0 がある
  char *effect0;   // 効果 0 の effect.name
  char *chara;     // 効果 0 の キャラクターID
  bool frame_seen; // 見出しの部分に frame= がある
  bool frame_two;  // frame= が「数,数」
  bool moving;     // 動きのある値がある
};

static void ainfo_free(struct ainfo *a) {
  free(a->effect0);
  free(a->chara);
  a->effect0 = NULL;
  a->chara = NULL;
}

static bool parse_alias(char const *alias, struct ainfo *a) {
  memset(a, 0, sizeof(*a));
  struct liter it = {alias, alias + strlen(alias)};
  int cur = -2; // -2: 見出しの前 / -1: 見出しの部分 / -3: 知らない見出しの中 / 0〜: 効果
  int heads = 0;
  bool eff0 = false;
  char const *s;
  size_t n;
  while (next_line(&it, &s, &n)) {
    int ei = 0;
    int k = line_section(s, n, &ei);
    if (k == sec_head) {
      heads++;
      cur = -1;
      continue;
    }
    if (k == sec_effect) {
      cur = ei;
      if (ei == 0) {
        eff0 = true;
      }
      continue;
    }
    if (k == sec_other) {
      cur = -3;
      continue;
    }
    if (cur == -1) {
      if (starts_with(s, n, "frame=")) {
        a->frame_seen = true;
        a->frame_two = frame_is_two_numbers(s + 6, n - 6);
      }
      continue;
    }
    if (cur < 0) {
      continue;
    }
    if (is_moving_line(s, n)) {
      a->moving = true;
    }
    if (cur == 0) {
      size_t const ek = sizeof(s_key_effect) - 1;
      size_t const ck = sizeof(s_key_chara) - 1;
      if (n > ek && memcmp(s, s_key_effect, ek) == 0 && s[ek] == '=') {
        free(a->effect0);
        a->effect0 = dup_n(s + ek + 1, n - ek - 1);
      } else if (n > ck && memcmp(s, s_key_chara, ck) == 0 && s[ck] == '=') {
        free(a->chara);
        a->chara = dup_n(s + ck + 1, n - ck - 1);
      }
    }
  }
  if (!a->effect0) {
    a->effect0 = dup_s("");
  }
  if (!a->chara) {
    a->chara = dup_s("");
  }
  a->ok = heads == 1 && eff0 && a->effect0 && a->chara;
  return a->ok;
}

// 種類と、まとめるキャラ(表情パレットは、キャラクターID が空なら名前の @ の前)
static int kind_of(char const *eff, char const *chara, char **group_chara) {
  *group_chara = NULL;
  size_t el = strlen(eff);
  size_t const ps = sizeof(s_palette_suffix) - 1;
  if (ends_with_z(eff, s_palette_suffix)) {
    *group_chara = chara[0] ? dup_s(chara) : dup_n(eff, el - ps);
    return kind_palette;
  }
  size_t const pp = sizeof(s_ptk_prefix) - 1;
  size_t const pk = sizeof(s_ptk_suffix) - 1;
  if (el > pp + pk && memcmp(eff, s_ptk_prefix, pp) == 0 && ends_with_z(eff, s_ptk_suffix)) {
    *group_chara = dup_s(chara);
    return kind_ptk;
  }
  if (strcmp(eff, s_ptk_psd_effect) == 0) {
    *group_chara = dup_s(chara);
    return kind_ptk_psd;
  }
  if (strcmp(eff, s_line_effect) == 0 && chara[0]) {
    *group_chara = dup_s(chara);
    return kind_line;
  }
  if (strcmp(eff, s_stand_effect) == 0 && chara[0]) {
    *group_chara = dup_s(chara);
    return kind_stand;
  }
  return kind_other;
}

// ---------------------------------------------------------------- オブジェクトと、分ける所

struct cut {
  int f;
};

struct obj {
  aviutl2_object_handle h;
  int layer, start, end; // 本当の位置(get_object_layer_frame)
  int b, e;              // 分ける所を決めるときの頭と終わり(中間点があれば -1)
  int kind;
  char *chara;
  bool mid;      // 中間点がある
  bool plain;    // 中間点も動きのある値も無い
  bool selected; // 選んであり、分ける対象
  char *alias;   // 選んだ表情パレット・パーツ上書きだけ写す
  wchar_t *name; // オブジェクトの名前(標準の名前なら NULL)
  struct cut *cuts;
  int ncut, capcut;
};

struct grp {
  int kind;
  char *chara;
  int sel;                                    // 選んだものの数
  int made;                                   // 実際に分けた所
  int cut, already, near_end, moving;         // セリフの頭(選んだものの中)
  int s_cut, s_already, s_near_end, s_moving; // 立ち絵が出直す所(選んだものの中)
  bool stand_unknown;                        // 中間点のある立ち絵があるので、出直す所を探さなかった
};

struct piece {
  int layer, start, end;
};

struct ss_run {
  bool ran;
  bool oom;
  bool mid_mode; // 「表情分割(中間点)」(ss_run_use_midpoints)
  double fps;
  int scene_objects;  // 今のシーンのオブジェクトの数
  int unreadable;     // 中身を読めなかったオブジェクト
  int selected_total; // 選んだ数(何も選ばれていなければ、設定の画面のオブジェクト)
  bool used_focus;    // 選んだものが無く、設定の画面のオブジェクトを使った
  int not_target;     // 選んだものの中の、表情パレット・パーツ上書き ではないもの
  int no_chara;       // キャラクターID が空のパーツ上書き
  int mid_list;       // 中間点: 選んだものの中の、パーツ上書き@<名前>.ptk・表情パレット(値が一覧から選ぶもので、区切れない)
  int has_mid;        // 中間点: 選んだものの中の、もう中間点のあるパーツ上書き@PSDToolKit
  struct grp *grps;
  int ngrp, capgrp;
  int total_cut, objects_split, objects_planned;

  int fail; // enum fail_reason
  int fail_kind;
  char *fail_chara;
  int fail_layer, fail_start, fail_end;
  int fail_piece, fail_npiece; // 何個目で止まったか(1 から)・分けると何個(中間点: 何か所目か、パーツの番号・打つと何か所)
  char *fail_detail;           // 中間点: 合わなかった中身(結果の文に添える。無ければ NULL)
  bool fail_changed;           // 中間点: 止めたオブジェクトを変えていた(作り直しが要った)
  int left_unsplit;            // 止めたので分けなかったオブジェクト
  char *restore_alias;         // 消す前の形の文(長さだけ書き換えたもの)。作り直しが要るときだけ
  wchar_t *restore_name;
  bool restore_focus;
  struct piece *created;
  int ncreated, capcreated;
  bool restore_ran, restore_ok, restore_unavailable;
  bool restore_recreated; // 元が無かったので作り直した(2 つ目の編集で変えたものがある)
  int restore_missing;    // 作ったはずの所に見つからなかった数
};

struct ss_run *ss_run_create(void) { return (struct ss_run *)calloc(1, sizeof(struct ss_run)); }

void ss_run_use_midpoints(struct ss_run *run) {
  if (run) {
    run->mid_mode = true;
  }
}

void ss_run_destroy(struct ss_run *run) {
  if (!run) {
    return;
  }
  for (int i = 0; i < run->ngrp; i++) {
    free(run->grps[i].chara);
  }
  free(run->grps);
  free(run->fail_chara);
  free(run->fail_detail);
  free(run->restore_alias);
  free(run->restore_name);
  free(run->created);
  free(run);
}

static void obj_free(struct obj *o) {
  free(o->chara);
  free(o->alias);
  free(o->name);
  free(o->cuts);
}

static bool obj_add_cut(struct obj *o, int f) {
  if (o->ncut == o->capcut) {
    int cap = o->capcut ? o->capcut * 2 : 8;
    struct cut *np = (struct cut *)realloc(o->cuts, (size_t)cap * sizeof(struct cut));
    if (!np) {
      return false;
    }
    o->cuts = np;
    o->capcut = cap;
  }
  o->cuts[o->ncut].f = f;
  o->ncut++;
  return true;
}

struct objv {
  struct obj *v;
  int n, cap;
};

static struct obj *objv_push(struct objv *a) {
  if (a->n == a->cap) {
    int cap = a->cap ? a->cap * 2 : 256;
    struct obj *np = (struct obj *)realloc(a->v, (size_t)cap * sizeof(struct obj));
    if (!np) {
      return NULL;
    }
    a->v = np;
    a->cap = cap;
  }
  struct obj *o = &a->v[a->n++];
  memset(o, 0, sizeof(*o));
  return o;
}

static void objv_free(struct objv *a) {
  for (int i = 0; i < a->n; i++) {
    obj_free(&a->v[i]);
  }
  free(a->v);
  a->v = NULL;
  a->n = a->cap = 0;
}

struct ivec {
  int *v;
  int n, cap;
  bool oom;
};

static void iv_push(struct ivec *a, int x) {
  if (a->oom) {
    return;
  }
  if (a->n == a->cap) {
    int cap = a->cap ? a->cap * 2 : 64;
    int *np = (int *)realloc(a->v, (size_t)cap * sizeof(int));
    if (!np) {
      a->oom = true;
      return;
    }
    a->v = np;
    a->cap = cap;
  }
  a->v[a->n++] = x;
}

static void iv_sort_unique(struct ivec *a) {
  for (int i = 1; i < a->n; i++) {
    int x = a->v[i];
    int j = i - 1;
    while (j >= 0 && a->v[j] > x) {
      a->v[j + 1] = a->v[j];
      j--;
    }
    a->v[j + 1] = x;
  }
  int w = 0;
  for (int i = 0; i < a->n; i++) {
    if (w == 0 || a->v[w - 1] != a->v[i]) {
      a->v[w++] = a->v[i];
    }
  }
  a->n = w;
}

static struct grp *find_grp(struct ss_run *run, int kind, char const *chara, bool create) {
  for (int i = 0; i < run->ngrp; i++) {
    if (run->grps[i].kind == kind && strcmp(run->grps[i].chara, chara) == 0) {
      return &run->grps[i];
    }
  }
  if (!create) {
    return NULL;
  }
  if (run->ngrp == run->capgrp) {
    int cap = run->capgrp ? run->capgrp * 2 : 8;
    struct grp *np = (struct grp *)realloc(run->grps, (size_t)cap * sizeof(struct grp));
    if (!np) {
      run->oom = true;
      return NULL;
    }
    run->grps = np;
    run->capgrp = cap;
  }
  struct grp *g = &run->grps[run->ngrp];
  memset(g, 0, sizeof(*g));
  g->kind = kind;
  g->chara = dup_s(chara);
  if (!g->chara) {
    run->oom = true;
    return NULL;
  }
  run->ngrp++;
  return g;
}

struct cand {
  int f;
  bool stand;
};

static void count_skip(struct grp *g, bool count, bool stand, int *line_count, int *stand_count) {
  (void)g;
  if (!count) {
    return;
  }
  if (stand) {
    (*stand_count)++;
  } else {
    (*line_count)++;
  }
}

// 1 つのキャラ・種類について、どのオブジェクトをどこで分けるかを決める
static bool plan_group(struct ss_run *run, struct objv *objs, struct grp *g) {
  bool ok = false;
  struct ivec ti = {0}; // このキャラ・種類のオブジェクト(頭の順)
  struct ivec ts = {0}; // セリフの頭
  struct ivec si = {0}; // 立ち絵
  struct ivec hs = {0}; // 立ち絵が出直す所
  struct cand *cand = NULL;

  for (int i = 0; i < objs->n; i++) {
    struct obj *o = &objs->v[i];
    if (!o->chara || strcmp(o->chara, g->chara) != 0) {
      continue;
    }
    if (o->kind == g->kind) {
      iv_push(&ti, i);
    } else if (o->kind == kind_line) {
      iv_push(&ts, o->b);
    } else if (o->kind == kind_stand) {
      iv_push(&si, i);
      if (o->mid) {
        g->stand_unknown = true;
      }
    }
  }
  if (ti.oom || ts.oom || si.oom) {
    goto cleanup;
  }
  // オブジェクトを頭の順に(同じ頭ならレイヤーの順)
  for (int i = 1; i < ti.n; i++) {
    int x = ti.v[i];
    int j = i - 1;
    while (j >= 0 && (objs->v[ti.v[j]].b > objs->v[x].b ||
                      (objs->v[ti.v[j]].b == objs->v[x].b && objs->v[ti.v[j]].layer > objs->v[x].layer))) {
      ti.v[j + 1] = ti.v[j];
      j--;
    }
    ti.v[j + 1] = x;
  }
  iv_sort_unique(&ts);
  // 立ち絵の範囲をつなぎ、2 つ目からの範囲の頭を、出直す所にする
  if (!g->stand_unknown && si.n > 0) {
    for (int i = 1; i < si.n; i++) {
      int x = si.v[i];
      int j = i - 1;
      while (j >= 0 && (objs->v[si.v[j]].b > objs->v[x].b ||
                        (objs->v[si.v[j]].b == objs->v[x].b && objs->v[si.v[j]].e > objs->v[x].e))) {
        si.v[j + 1] = si.v[j];
        j--;
      }
      si.v[j + 1] = x;
    }
    bool have_end = false;
    int end = 0;
    for (int i = 0; i < si.n; i++) {
      struct obj *o = &objs->v[si.v[i]];
      if (have_end && o->b > end + 1 + TOL) {
        iv_push(&hs, o->b);
      }
      if (!have_end || o->e > end) {
        end = o->e;
        have_end = true;
      }
    }
  }
  if (hs.oom) {
    goto cleanup;
  }

  // 分ける候補: セリフの頭と、立ち絵が出直す所(セリフの頭と前後 2 フレームで重なるものは、セリフの頭として 1 回だけ)
  cand = (struct cand *)calloc((size_t)(ts.n + hs.n + 1), sizeof(struct cand));
  if (!cand) {
    goto cleanup;
  }
  int nc = 0;
  for (int i = 0; i < ts.n; i++) {
    cand[nc].f = ts.v[i];
    nc++;
  }
  int const nline = nc;
  for (int i = 0; i < hs.n; i++) {
    int h = hs.v[i];
    bool hit = false;
    for (int k = 0; k < nline; k++) {
      if (abs(cand[k].f - h) <= TOL) {
        hit = true;
        break;
      }
    }
    if (hit) {
      continue;
    }
    cand[nc].f = h;
    cand[nc].stand = true;
    nc++;
  }
  for (int i = 1; i < nc; i++) {
    struct cand x = cand[i];
    int j = i - 1;
    while (j >= 0 && cand[j].f > x.f) {
      cand[j + 1] = cand[j];
      j--;
    }
    cand[j + 1] = x;
  }

  for (int c = 0; c < nc; c++) {
    int const t = cand[c].f;
    bool const st = cand[c].stand;
    struct obj *p = NULL;
    for (int k = 0; k < ti.n; k++) {
      struct obj *o = &objs->v[ti.v[k]];
      if (o->b <= t && o->e >= t) {
        p = o;
        break;
      }
    }
    if (!p) {
      continue; // オブジェクトの外
    }
    bool const count = p->selected;
    bool already = false;
    for (int k = 0; k < ti.n; k++) {
      if (abs(objs->v[ti.v[k]].b - t) <= TOL) {
        already = true;
        break;
      }
    }
    if (already) {
      count_skip(g, count, st, &g->already, &g->s_already);
      continue;
    }
    if (p->e - t < TOL) {
      count_skip(g, count, st, &g->near_end, &g->s_near_end);
      continue;
    }
    if (!p->plain) {
      count_skip(g, count, st, &g->moving, &g->s_moving);
      continue;
    }
    if (p->ncut > 0 && t - p->cuts[p->ncut - 1].f <= TOL) {
      count_skip(g, count, st, &g->already, &g->s_already);
      continue;
    }
    if (!obj_add_cut(p, t)) {
      goto cleanup;
    }
    if (count) {
      if (st) {
        g->s_cut++;
      } else {
        g->cut++;
      }
    }
  }
  ok = true;

cleanup:
  if (!ok) {
    run->oom = true;
  }
  free(ti.v);
  free(ts.v);
  free(si.v);
  free(hs.v);
  free(cand);
  return ok;
}

// ---------------------------------------------------------------- 分けた 1 つ分の文

// 見出しの部分の layer=・scene=・focus=・frame= を除き、見出しのすぐ下に frame=0,<長さ-1> を書く。効果の値は元のまま。
// 位置(レイヤー・頭)は create_object_from_alias の引数で渡し、シーンは今のシーンなので、文には残さない。
// 改行は元の文と同じ(\r\n か \n)。オブジェクトが 1 つだけの文でなければ NULL
static char *build_piece_alias(char const *alias, int len) {
  size_t total = strlen(alias);
  char const *nl = strstr(alias, "\r\n") ? "\r\n" : "\n";
  size_t const nll = strlen(nl);
  bool ends_nl = total > 0 && alias[total - 1] == '\n';
  struct sbuf b = {0};
  struct liter it = {alias, alias + total};
  int cur = -2;
  int heads = 0;
  bool eff0 = false;
  char const *s;
  size_t n;
  while (next_line(&it, &s, &n)) {
    int ei = 0;
    int k = line_section(s, n, &ei);
    if (k == sec_head) {
      heads++;
      cur = -1;
      sb_addn(&b, s, n);
      sb_add(&b, nl);
      sb_addf(&b, "frame=0,%d", len - 1);
      sb_add(&b, nl);
      continue;
    }
    if (k == sec_effect) {
      cur = ei;
      if (ei == 0) {
        eff0 = true;
      }
    } else if (k == sec_other) {
      cur = -3;
    } else if (cur == -1) {
      if (starts_with(s, n, "layer=") || starts_with(s, n, "scene=") || starts_with(s, n, "focus=") ||
          starts_with(s, n, "frame=")) {
        continue;
      }
    }
    sb_addn(&b, s, n);
    sb_add(&b, nl);
  }
  if (heads != 1 || !eff0 || len <= 0) {
    free(b.p);
    return NULL;
  }
  if (!ends_nl && !b.oom && b.len >= nll) {
    b.len -= nll;
    b.p[b.len] = '\0';
  }
  return sb_take(&b);
}

// 効果 0 の「キー=値」が、作ったものにそのまま入ったか(作ったものの文に、同じキーで同じ値があるか)
static bool effect0_same(char const *want, char const *got) {
  struct liter wi = {want, want + strlen(want)};
  int wcur = -2;
  char const *s;
  size_t n;
  while (next_line(&wi, &s, &n)) {
    int ei = 0;
    int k = line_section(s, n, &ei);
    if (k != sec_none) {
      wcur = k == sec_effect ? ei : (k == sec_head ? -1 : -3);
      continue;
    }
    if (wcur != 0) {
      continue;
    }
    char const *eq = (char const *)memchr(s, '=', n);
    if (!eq || eq == s) {
      continue;
    }
    size_t kl = (size_t)(eq - s) + 1; // = まで
    bool found = false;
    bool same = false;
    struct liter gi = {got, got + strlen(got)};
    int gcur = -2;
    char const *g;
    size_t gn;
    while (next_line(&gi, &g, &gn)) {
      int gei = 0;
      int gk = line_section(g, gn, &gei);
      if (gk != sec_none) {
        gcur = gk == sec_effect ? gei : (gk == sec_head ? -1 : -3);
        continue;
      }
      if (gcur != 0 || gn < kl || memcmp(g, s, kl) != 0) {
        continue;
      }
      found = true;
      same = gn == n && memcmp(g, s, n) == 0;
      break;
    }
    if (!found || !same) {
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------- 1 つ目の編集

static bool same_lf(struct aviutl2_object_layer_frame a, int layer, int start, int end) {
  return a.layer == layer && a.start == start && a.end == end;
}

static void record_created(struct ss_run *run, struct aviutl2_object_layer_frame lf) {
  if (run->ncreated == run->capcreated) {
    int cap = run->capcreated ? run->capcreated * 2 : 16;
    struct piece *np = (struct piece *)realloc(run->created, (size_t)cap * sizeof(struct piece));
    if (!np) {
      run->oom = true;
      return;
    }
    run->created = np;
    run->capcreated = cap;
  }
  run->created[run->ncreated].layer = lf.layer;
  run->created[run->ncreated].start = lf.start;
  run->created[run->ncreated].end = lf.end;
  run->ncreated++;
}

static void set_name_if_needed(struct aviutl2_edit_section *edit, aviutl2_object_handle h, wchar_t const *name) {
  if (!name || !name[0]) {
    return;
  }
  wchar_t const *cur = edit->get_object_name(h);
  if (!cur || wcscmp(cur, name) != 0) {
    edit->set_object_name(h, name);
  }
}

static void set_fail(struct ss_run *run, struct obj const *o, int reason, int piece, int npiece, bool is_focus) {
  run->fail = reason;
  run->fail_kind = o->kind;
  free(run->fail_chara);
  run->fail_chara = dup_s(o->chara ? o->chara : "");
  run->fail_layer = o->layer;
  run->fail_start = o->start;
  run->fail_end = o->end;
  run->fail_piece = piece;
  run->fail_npiece = npiece;
  run->restore_focus = is_focus;
  free(run->restore_name);
  run->restore_name = o->name ? dup_w(o->name) : NULL;
}

// 1 つのオブジェクトを分ける。止めるとき(書き換えられない・消せない・作れない・合わない)は false
static bool split_one(struct ss_run *run,
                      struct aviutl2_edit_section *edit,
                      struct obj *o,
                      bool is_focus,
                      aviutl2_object_handle *new_focus) {
  int const np = o->ncut + 1;
  bool ok = false;
  char *restore = NULL;
  run->ncreated = 0; // 作り直すときに消すのは、このオブジェクトから作ったものだけ(前に分け終えたものは残す)
  char **aliases = (char **)calloc((size_t)np, sizeof(char *));
  struct piece *pieces = (struct piece *)calloc((size_t)np, sizeof(struct piece));
  if (!aliases || !pieces) {
    run->oom = true;
    set_fail(run, o, fail_build, 0, np, is_focus);
    goto cleanup;
  }
  {
    for (int i = 0; i < np; i++) {
      int const b = i > 0 ? o->cuts[i - 1].f : o->start;
      int const e = i < o->ncut ? o->cuts[i].f - 1 : o->end;
      pieces[i].layer = o->layer;
      pieces[i].start = b;
      pieces[i].end = e;
      aliases[i] = e >= b ? build_piece_alias(o->alias, e - b + 1) : NULL;
      if (!aliases[i]) {
        set_fail(run, o, fail_build, i + 1, np, is_focus);
        goto cleanup;
      }
    }
    restore = build_piece_alias(o->alias, o->end - o->start + 1);
    if (!restore) {
      set_fail(run, o, fail_build, 0, np, is_focus);
      goto cleanup;
    }
  }

  edit->delete_object(o->h);
  {
    aviutl2_object_handle left = edit->find_object(o->layer, o->start);
    if (left) {
      struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(left);
      if (lf.layer == o->layer && lf.start <= o->end) {
        // 消えていない。消すのが編集の終わりまで遅れる作りかもしれないので、2 つ目の編集で、元が残っているかを見て、無ければ作り直す
        set_fail(run, o, fail_delete, 0, np, is_focus);
        run->restore_alias = restore;
        restore = NULL;
        goto cleanup;
      }
    }
  }
  for (int i = 0; i < np; i++) {
    int const len = pieces[i].end - pieces[i].start + 1;
    aviutl2_object_handle h = edit->create_object_from_alias(aliases[i], o->layer, pieces[i].start, len);
    int reason = fail_none;
    if (!h) {
      reason = fail_create;
    } else {
      struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(h);
      record_created(run, lf);
      if (!same_lf(lf, pieces[i].layer, pieces[i].start, pieces[i].end)) {
        reason = fail_position;
      } else {
        char const *got = edit->get_object_alias(h);
        if (!got || !effect0_same(aliases[i], got)) {
          reason = fail_value;
        }
      }
    }
    if (reason != fail_none) {
      set_fail(run, o, reason, i + 1, np, is_focus);
      run->restore_alias = restore; // 2 つ目の編集で作り直す
      restore = NULL;
      goto cleanup;
    }
    set_name_if_needed(edit, h, o->name);
    if (i == 0 && is_focus) {
      *new_focus = h;
    }
  }
  ok = true;

cleanup:
  if (aliases) {
    for (int i = 0; i < np; i++) {
      free(aliases[i]);
    }
  }
  free(aliases);
  free(pieces);
  free(restore);
  return ok;
}

// ---------------------------------------------------------------- 中間点で区切る(「表情分割(中間点)」)

static void fmt_time(char *buf, size_t sz, int frame, double fps);

static void set_detail(struct ss_run *run, char const *fmt, ...) {
  char tmp[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) {
    return;
  }
  free(run->fail_detail);
  run->fail_detail = dup_s(tmp);
}

// 文の一部を、結果の文に添えるために短くする(UTF-8 の文字の途中では切らない。改行の前まで。切ったら「…」を付ける)
static void clip_utf8(char *dst, size_t cap, char const *s, size_t n) {
  size_t const limit = cap > 4 ? cap - 4 : 0;
  size_t k = 0;
  size_t i = 0;
  while (i < n && s[i] != '\r' && s[i] != '\n') {
    unsigned char c = (unsigned char)s[i];
    size_t w = c < 0x80 ? 1 : (c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1)));
    if (i + w > n || k + w > limit) {
      break;
    }
    memcpy(dst + k, s + i, w);
    k += w;
    i += w;
  }
  if (i < n && s[i] != '\r' && s[i] != '\n' && k + 3 < cap) {
    memcpy(dst + k, "\xE2\x80\xA6", 3);
    k += 3;
  }
  dst[k] = '\0';
}

// 数(-?数字[.数字])を読む。C の strtod は、AviUtl2 が決めた地域の書き方で小数点が変わるかもしれないので使わない
static bool parse_num(char const *s, char const **end, double *out) {
  char const *p = s;
  bool neg = false;
  if (*p == '-') {
    neg = true;
    p++;
  }
  double v = 0.0;
  bool any = false;
  while (*p >= '0' && *p <= '9') {
    v = v * 10.0 + (double)(*p - '0');
    p++;
    any = true;
  }
  if (*p == '.') {
    p++;
    double f = 0.1;
    while (*p >= '0' && *p <= '9') {
      v += (double)(*p - '0') * f;
      f *= 0.1;
      p++;
      any = true;
    }
  }
  if (!any) {
    return false;
  }
  *out = neg ? -v : v;
  *end = p;
  return true;
}

static bool num_eq(double a, double b) {
  double d = a - b;
  return d < 1e-9 && d > -1e-9;
}

// 値が「v,v,…,v,瞬間移動[,…]」(v が count 個で、どれも元の値 want と同じ数)か
static bool instant_same(char const *got, char const *want, int count) {
  char const *e = NULL;
  double w = 0.0;
  if (!parse_num(want, &e, &w) || *e != '\0') {
    return false;
  }
  char const *p = got;
  for (int i = 0; i < count; i++) {
    double v = 0.0;
    if (!parse_num(p, &e, &v) || *e != ',' || !num_eq(v, w)) {
      return false;
    }
    p = e + 1;
  }
  size_t const il = sizeof(s_instant) - 1;
  return strncmp(p, s_instant, il) == 0 && (p[il] == ',' || p[il] == '\0');
}

// 「パーツ1=」〜「パーツ16=」の行か
static bool is_part_line(char const *s, size_t n) {
  static char const pk[] = "パーツ";
  size_t const pl = sizeof(pk) - 1;
  if (n <= pl || memcmp(s, pk, pl) != 0) {
    return false;
  }
  size_t i = pl;
  int v = 0;
  while (i < n && s[i] >= '0' && s[i] <= '9') {
    v = v * 10 + (s[i] - '0');
    if (v > NPARTS) {
      return false;
    }
    i++;
  }
  return i > pl && i < n && s[i] == '=' && v >= 1;
}

// 中身の文の、比べる行を順に出す(見出しの部分は frame= などが変わるので除く。効果 0 のパーツ1〜16 も除く。効果の見出しは含める)
struct cmp_iter {
  struct liter it;
  int cur;
};

static bool cmp_next(struct cmp_iter *c, char const **ls, size_t *ln) {
  char const *s;
  size_t n;
  while (next_line(&c->it, &s, &n)) {
    int ei = 0;
    int k = line_section(s, n, &ei);
    if (k == sec_head) {
      c->cur = -1;
      continue;
    }
    if (k == sec_effect || k == sec_other) {
      c->cur = k == sec_effect ? ei : -3;
    } else if (c->cur == -1 || c->cur == -2 || (c->cur == 0 && is_part_line(s, n))) {
      continue;
    }
    *ls = s;
    *ln = n;
    return true;
  }
  return false;
}

// 区切る前と後の中身の文で、パーツ1〜16 と見出しの部分のほかが、同じ順に同じか。違えば、最初の違いを結果の文に添える
static bool others_same(struct ss_run *run, char const *before, char const *after) {
  struct cmp_iter a = {{before, before + strlen(before)}, -2};
  struct cmp_iter b = {{after, after + strlen(after)}, -2};
  for (;;) {
    char const *s1 = NULL;
    char const *s2 = NULL;
    size_t n1 = 0;
    size_t n2 = 0;
    bool const h1 = cmp_next(&a, &s1, &n1);
    bool const h2 = cmp_next(&b, &s2, &n2);
    if (!h1 && !h2) {
      return true;
    }
    if (h1 && h2 && n1 == n2 && memcmp(s1, s2, n1) == 0) {
      continue;
    }
    static char const none[] = "(無い)";
    char c1[96];
    char c2[96];
    clip_utf8(c1, sizeof(c1), h1 ? s1 : none, h1 ? n1 : sizeof(none) - 1);
    clip_utf8(c2, sizeof(c2), h2 ? s2 : none, h2 ? n2 : sizeof(none) - 1);
    set_detail(run, "「%s」が「%s」に", c1, c2);
    return false;
  }
}

// 中間点を打ったオブジェクトを、区切る前の形に戻す: 消して、元の文から作り直す(同じ編集の中。作ったものは消さないので、SDK の決まりに合う)。
// 消しても残っているとき(消すのが編集の終わりまで遅れる作りか、消えない)は、2 つ目の編集(ss_run_restore)に回す
static void mid_undo(struct ss_run *run,
                     struct aviutl2_edit_section *edit,
                     struct obj const *o,
                     bool is_focus,
                     aviutl2_object_handle *new_focus,
                     char **restore) {
  run->fail_changed = true;
  edit->delete_object(o->h);
  aviutl2_object_handle left = edit->find_object(o->layer, o->start);
  if (left) {
    struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(left);
    if (lf.layer == o->layer && lf.start <= o->end) {
      run->restore_alias = *restore;
      *restore = NULL;
      return;
    }
  }
  run->restore_ran = true;
  run->restore_recreated = true;
  int const len = o->end - o->start + 1;
  aviutl2_object_handle h = edit->create_object_from_alias(*restore, o->layer, o->start, len);
  if (!h || !same_lf(edit->get_object_layer_frame(h), o->layer, o->start, o->end)) {
    return;
  }
  char const *got = edit->get_object_alias(h);
  if (!got || !effect0_same(*restore, got)) {
    return;
  }
  set_name_if_needed(edit, h, o->name);
  if (is_focus) {
    *new_focus = h;
  }
  run->restore_ok = true;
}

static void part_item(wchar_t *item, size_t cap, int p) {
  _snwprintf(item, cap, L"パーツ%d", p + 1);
  item[cap - 1] = L'\0';
}

// 1 つのパーツ上書き@PSDToolKit に中間点を打ち、パーツ1〜16 を瞬間移動にする。止めるとき(打てない・合わない)は false
// (変えていたら、mid_undo で区切る前の形に戻す)
static bool mid_one(struct ss_run *run,
                    struct aviutl2_edit_section *edit,
                    struct obj *o,
                    bool is_focus,
                    aviutl2_object_handle *new_focus) {
  int const nk = o->ncut;
  int const npt = nk + 2; // 点の数(頭・中間点・終わり)
  bool ok = false;
  char *restore = NULL;
  char *vals[NPARTS] = {0};
  char *want = NULL;
  char t1[32];
  char t2[32];
  char c1[96];
  char c2[96];
  wchar_t item[16];
  run->ncreated = 0;
  if (!edit->create_object_section || !edit->get_object_section_frame || !edit->get_object_item_value ||
      !edit->set_object_item_value || !edit->get_object_section_num) {
    set_fail(run, o, fail_api, 0, nk, is_focus);
    goto cleanup;
  }
  restore = build_piece_alias(o->alias, o->end - o->start + 1);
  if (!restore) {
    set_fail(run, o, fail_build, 0, nk, is_focus);
    goto cleanup;
  }
  // 打つ前の、パーツ1〜16 の値(動きのあるものは、区切る所を決めるときに外してある)
  for (int p = 0; p < NPARTS; p++) {
    part_item(item, sizeof(item) / sizeof(item[0]), p);
    char const *v = edit->get_object_item_value(o->h, s_ptk_psd_effect_w, item);
    char const *e = NULL;
    double x = 0.0;
    if (!v || !parse_num(v, &e, &x) || *e != '\0') {
      set_fail(run, o, fail_build, p + 1, nk, is_focus);
      goto cleanup;
    }
    vals[p] = dup_s(v);
    if (!vals[p]) {
      run->oom = true;
      set_fail(run, o, fail_build, p + 1, nk, is_focus);
      goto cleanup;
    }
  }
  // get_object_section_frame の数え方: 0 番の区間の頭がオブジェクトの頭と同じならシーンのフレーム、0 ならオブジェクトの頭から数えたもの
  int const f0 = edit->get_object_section_frame(o->h, 0);
  int const base = f0 == o->start ? 0 : (f0 == 0 ? o->start : INT_MIN);
  if (base == INT_MIN) {
    set_fail(run, o, fail_position, 0, nk, is_focus);
    set_detail(run, "打つ前の最初の区間の頭が %d(オブジェクトの頭は %d)", f0, o->start);
    goto cleanup; // まだ何も変えていない
  }
  // 中間点を、頭の順に打つ。打つたびに、その中間点の位置を確かめる(違えば、どれだけずれたかを知らせる)
  for (int k = 0; k < nk; k++) {
    if (!edit->create_object_section(o->h, o->cuts[k].f)) {
      set_fail(run, o, fail_create, k + 1, nk, is_focus);
      fmt_time(t1, sizeof(t1), o->cuts[k].f, run->fps);
      set_detail(run, "%s", t1);
      if (k == 0 && edit->get_object_section_num(o->h) == 1) {
        goto cleanup; // まだ何も変わっていない
      }
      goto undo;
    }
    int const num = edit->get_object_section_num(o->h);
    int const f = edit->get_object_section_frame(o->h, k + 1);
    if (num == k + 2 && f >= 0 && f + base == o->cuts[k].f) {
      continue;
    }
    set_fail(run, o, fail_position, k + 1, nk, is_focus);
    fmt_time(t1, sizeof(t1), o->cuts[k].f, run->fps);
    if (num != k + 2) {
      set_detail(run, "%s に打つと、区間が %d(%d のはず)", t1, num, k + 2);
    } else if (f < 0) {
      set_detail(run, "%s に打った中間点の位置が読めない", t1);
    } else {
      fmt_time(t2, sizeof(t2), f + base, run->fps);
      set_detail(run, "%s に打つと %s に", t1, t2);
    }
    goto undo;
  }
  // 打ち終えたあと、オブジェクトの位置・区間の数・すべての中間点の位置をもう一度確かめる
  {
    struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(o->h);
    if (!same_lf(lf, o->layer, o->start, o->end)) {
      set_fail(run, o, fail_position, 0, nk, is_focus);
      set_detail(run, "オブジェクトの位置が変わった");
      goto undo;
    }
    int const num = edit->get_object_section_num(o->h);
    if (num != nk + 1) {
      set_fail(run, o, fail_position, 0, nk, is_focus);
      set_detail(run, "%d か所に打つと、区間が %d", nk, num);
      goto undo;
    }
    for (int k = 1; k <= nk; k++) {
      int const f = edit->get_object_section_frame(o->h, k);
      if (f >= 0 && f + base == o->cuts[k - 1].f) {
        continue;
      }
      set_fail(run, o, fail_position, k, nk, is_focus);
      fmt_time(t1, sizeof(t1), o->cuts[k - 1].f, run->fps);
      if (f < 0) {
        set_detail(run, "%s に打った中間点の位置が読めない", t1);
      } else {
        fmt_time(t2, sizeof(t2), f + base, run->fps);
        set_detail(run, "%s に打つと %s に", t1, t2);
      }
      goto undo;
    }
  }
  // パーツ1〜16 を、どの点も元の値のまま瞬間移動に
  for (int p = 0; p < NPARTS; p++) {
    struct sbuf wb = {0};
    for (int i = 0; i < npt; i++) {
      sb_add(&wb, vals[p]);
      sb_add(&wb, ",");
    }
    sb_add(&wb, s_instant);
    sb_add(&wb, ",0");
    free(want);
    want = sb_take(&wb);
    if (!want) {
      run->oom = true;
      set_fail(run, o, fail_value, p + 1, nk, is_focus);
      goto undo;
    }
    part_item(item, sizeof(item) / sizeof(item[0]), p);
    bool const set = edit->set_object_item_value(o->h, s_ptk_psd_effect_w, item, want);
    char const *got = set ? edit->get_object_item_value(o->h, s_ptk_psd_effect_w, item) : NULL;
    if (set && got && instant_same(got, vals[p], npt)) {
      continue;
    }
    set_fail(run, o, fail_value, p + 1, nk, is_focus);
    clip_utf8(c1, sizeof(c1), want, strlen(want));
    if (!set) {
      set_detail(run, "「%s」を書けなかった", c1);
    } else if (!got) {
      set_detail(run, "「%s」と書いたあと、読めなかった", c1);
    } else {
      clip_utf8(c2, sizeof(c2), got, strlen(got));
      set_detail(run, "「%s」と書くと「%s」に", c1, c2);
    }
    goto undo;
  }
  // ほかの値(パーツ1〜16 と、見出しの部分のほか)が変わっていないか
  {
    char const *after = edit->get_object_alias(o->h);
    if (!after) {
      set_fail(run, o, fail_other, 0, nk, is_focus);
      set_detail(run, "区切ったあとの中身を読めなかった");
      goto undo;
    }
    if (!others_same(run, o->alias, after)) {
      set_fail(run, o, fail_other, 0, nk, is_focus);
      goto undo;
    }
  }
  ok = true;
  goto cleanup;

undo:
  mid_undo(run, edit, o, is_focus, new_focus, &restore);

cleanup:
  for (int p = 0; p < NPARTS; p++) {
    free(vals[p]);
  }
  free(want);
  free(restore);
  return ok;
}

void ss_run_split(struct ss_run *run, struct aviutl2_edit_section *edit) {
  struct objv objs = {0};
  struct piece *sel = NULL;
  int nsel = 0;
  run->ran = true;
  if (edit->info && edit->info->rate > 0 && edit->info->scale > 0) {
    run->fps = (double)edit->info->rate / (double)edit->info->scale;
  } else {
    run->fps = 60.0;
  }

  // 選んであるもの(無ければ、設定の画面のオブジェクト)の位置
  {
    int n = edit->get_selected_object_num();
    if (n < 0) {
      n = 0;
    }
    sel = (struct piece *)calloc((size_t)n + 1, sizeof(struct piece));
    if (!sel) {
      run->oom = true;
      goto cleanup;
    }
    for (int i = 0; i < n; i++) {
      aviutl2_object_handle h = edit->get_selected_object(i);
      if (!h) {
        continue;
      }
      struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(h);
      sel[nsel].layer = lf.layer;
      sel[nsel].start = lf.start;
      sel[nsel].end = lf.end;
      nsel++;
    }
    if (nsel == 0) {
      aviutl2_object_handle h = edit->get_focus_object();
      if (h) {
        struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(h);
        sel[0].layer = lf.layer;
        sel[0].start = lf.start;
        sel[0].end = lf.end;
        nsel = 1;
        run->used_focus = true;
      }
    }
  }

  // 今のシーンのオブジェクトを、レイヤーごとに頭から読む(layer_max は「オブジェクトのある最大のレイヤー番号」。念のため 1 つ先まで見る)
  {
    int const layer_max = edit->info ? edit->info->layer_max : -1;
    for (int layer = 0; layer <= layer_max + 1; layer++) {
      int f = 0;
      for (;;) {
        aviutl2_object_handle h = edit->find_object(layer, f);
        if (!h) {
          break;
        }
        struct aviutl2_object_layer_frame lf = edit->get_object_layer_frame(h);
        if (lf.layer != layer || lf.end < f || lf.start > lf.end || objs.n >= MAX_OBJECTS) {
          break;
        }
        struct obj *o = objv_push(&objs);
        if (!o) {
          run->oom = true;
          goto cleanup;
        }
        o->h = h;
        o->layer = lf.layer;
        o->start = lf.start;
        o->end = lf.end;
        bool selected = false;
        for (int i = 0; i < nsel; i++) {
          if (sel[i].layer == lf.layer && sel[i].start == lf.start) {
            selected = true;
          }
        }
        o->selected = selected;
        char const *alias = edit->get_object_alias(h);
        struct ainfo ai = {0};
        if (!alias || !parse_alias(alias, &ai)) {
          run->unreadable++;
          o->kind = kind_other;
        } else {
          o->kind = kind_of(ai.effect0, ai.chara, &o->chara);
          int const sections = edit->get_object_section_num(h);
          o->mid = (ai.frame_seen && !ai.frame_two) || sections > 1;
          o->plain = !o->mid && !ai.moving;
          if (o->selected && is_target_kind(o->kind)) {
            o->alias = dup_s(alias); // 次の文字列の関数を呼ぶ前に写す
            wchar_t const *name = edit->get_object_name(h);
            if (name && name[0]) {
              o->name = dup_w(name);
            }
            if (!o->alias) {
              run->oom = true;
            }
          }
        }
        ainfo_free(&ai);
        o->b = o->mid ? -1 : o->start;
        o->e = o->mid ? -1 : o->end;
        f = lf.end + 1;
      }
    }
    run->scene_objects = objs.n;
  }
  if (run->oom) {
    goto cleanup;
  }

  // 選んだものを数え、分けるキャラ・種類をまとめる
  for (int i = 0; i < objs.n; i++) {
    struct obj *o = &objs.v[i];
    if (!o->selected) {
      continue;
    }
    run->selected_total++;
    if (!is_target_kind(o->kind)) {
      run->not_target++;
      o->selected = false;
      continue;
    }
    if (run->mid_mode && o->kind != kind_ptk_psd) {
      run->mid_list++;
      o->selected = false; // 値が一覧から選ぶもの(--select)で、中間点ごとに変えられない
      continue;
    }
    if (!o->chara || !o->chara[0]) {
      if (is_ptk_kind(o->kind)) {
        run->no_chara++;
      }
      o->selected = false; // キャラが決まらないので分けない
      continue;
    }
    if (run->mid_mode && o->mid) {
      run->has_mid++;
      o->selected = false; // もう中間点がある
      continue;
    }
    struct grp *g = find_grp(run, o->kind, o->chara, true);
    if (!g) {
      goto cleanup;
    }
    g->sel++;
  }
  for (int i = 0; i < run->ngrp; i++) {
    if (!plan_group(run, &objs, &run->grps[i])) {
      goto cleanup;
    }
  }

  // 選んだものだけを、レイヤーと頭の順に分ける。止めたら、残りには触らない
  {
    aviutl2_object_handle focus = edit->get_focus_object();
    struct aviutl2_object_layer_frame flf = {-1, -1, -1};
    if (focus) {
      flf = edit->get_object_layer_frame(focus);
    }
    aviutl2_object_handle new_focus = NULL;
    bool stopped = false;
    for (int i = 0; i < objs.n; i++) {
      struct obj *o = &objs.v[i];
      if (!o->selected || o->ncut == 0) {
        continue;
      }
      run->objects_planned++;
      if (stopped) {
        run->left_unsplit++;
        continue;
      }
      bool const is_focus = focus && flf.layer == o->layer && flf.start == o->start;
      bool const done =
          run->mid_mode ? mid_one(run, edit, o, is_focus, &new_focus) : split_one(run, edit, o, is_focus, &new_focus);
      if (!done) {
        stopped = true;
        continue;
      }
      run->objects_split++;
      run->total_cut += o->ncut;
      struct grp *g = find_grp(run, o->kind, o->chara, false);
      if (g) {
        g->made += o->ncut;
      }
    }
    if (new_focus) {
      edit->set_focus_object(new_focus);
    }
  }

cleanup:
  free(sel);
  objv_free(&objs);
}

// ---------------------------------------------------------------- 2 つ目の編集(作り直し)

static bool fail_needs_restore(int fail) {
  return fail == fail_delete || fail == fail_create || fail == fail_position || fail == fail_value || fail == fail_other;
}

bool ss_run_needs_restore(struct ss_run const *run) { return run->restore_alias != NULL && fail_needs_restore(run->fail); }

void ss_run_set_restore_unavailable(struct ss_run *run) { run->restore_unavailable = true; }

void ss_run_restore(struct ss_run *run, struct aviutl2_edit_section *edit) {
  if (!ss_run_needs_restore(run)) {
    return;
  }
  run->restore_ran = true;
  for (int i = 0; i < run->ncreated; i++) {
    struct piece const *p = &run->created[i];
    aviutl2_object_handle h = edit->find_object(p->layer, p->start);
    if (!h || !same_lf(edit->get_object_layer_frame(h), p->layer, p->start, p->end)) {
      run->restore_missing++;
      continue;
    }
    edit->delete_object(h);
  }
  // 元が、元の位置にそのまま残っていれば(消えていなかった)、作り直さない
  // (中間点のときは、残っているのは中間点を打ったものなので、戻せていない)
  {
    aviutl2_object_handle h = edit->find_object(run->fail_layer, run->fail_start);
    if (h && same_lf(edit->get_object_layer_frame(h), run->fail_layer, run->fail_start, run->fail_end)) {
      run->restore_ok = !run->mid_mode && run->restore_missing == 0;
      return;
    }
  }
  run->restore_recreated = true;
  int const len = run->fail_end - run->fail_start + 1;
  aviutl2_object_handle h = edit->create_object_from_alias(run->restore_alias, run->fail_layer, run->fail_start, len);
  if (!h || !same_lf(edit->get_object_layer_frame(h), run->fail_layer, run->fail_start, run->fail_end)) {
    return;
  }
  char const *got = edit->get_object_alias(h);
  if (!got || !effect0_same(run->restore_alias, got)) {
    return;
  }
  set_name_if_needed(edit, h, run->restore_name);
  if (run->restore_focus) {
    edit->set_focus_object(h);
  }
  run->restore_ok = true;
}

// ---------------------------------------------------------------- 結果の文

static void fmt_time(char *buf, size_t sz, int frame, double fps) {
  if (fps <= 0) {
    fps = 60.0;
  }
  double sec = frame / fps;
  int m = (int)(sec / 60.0);
  double s = sec - 60.0 * m;
  snprintf(buf, sz, "%d:%05.2f", m, s);
}

static char const *kind_label(int kind) {
  switch (kind) {
  case kind_ptk:
    return "パーツ上書き";
  case kind_ptk_psd:
    return "パーツ上書き@PSDToolKit";
  default:
    return "表情パレット";
  }
}

static void add_skip_list(struct sbuf *b, char const *head, int already, int near_end, int moving, bool mid) {
  if (!already && !near_end && !moving) {
    return;
  }
  sb_addf(b, "    %s: ", head);
  char const *sep = "";
  if (already) {
    sb_addf(b, "%s%s %d", sep, mid ? "もう区切りがある" : "もう分割してある", already);
    sep = "・";
  }
  if (near_end) {
    sb_addf(b, "%s終わりの間際 %d", sep, near_end);
    sep = "・";
  }
  if (moving) {
    sb_addf(b, "%s%s %d", sep, mid ? "動きのあるものなので区切らない" : "動きのあるものなので分割しない", moving);
  }
  sb_add(b, "\n");
}

static void add_groups(struct sbuf *b, struct ss_run const *run) {
  bool const mid = run->mid_mode;
  for (int i = 0; i < run->ngrp; i++) {
    struct grp const *g = &run->grps[i];
    sb_addf(b, "・%sの%s(選んだ %d 個", g->chara, kind_label(g->kind), g->sel);
    if (!mid && g->made > 0) {
      sb_addf(b, " → %d 個", g->sel + g->made);
    }
    sb_add(b, "): ");
    if (g->cut + g->s_cut == 0) {
      sb_add(b, mid ? "区切る所なし\n" : "分割する所なし\n");
    } else {
      sb_addf(b, "セリフの頭 %d か所", g->cut);
      if (g->s_cut) {
        sb_addf(b, "・立ち絵の頭 %d か所", g->s_cut);
      }
      sb_add(b, "\n");
    }
    add_skip_list(b, mid ? "区切らなかったセリフの頭" : "分割しなかったセリフの頭", g->already, g->near_end, g->moving, mid);
    add_skip_list(b, mid ? "区切らなかった立ち絵の頭" : "分割しなかった立ち絵の頭", g->s_already, g->s_near_end, g->s_moving,
                  mid);
    if (g->stand_unknown) {
      sb_add(b, mid ? "    中間点のある立ち絵があるので、立ち絵の頭では区切っていません\n"
                    : "    中間点のある立ち絵があるので、立ち絵の頭では分割していません\n");
    }
  }
}

static void add_notes(struct sbuf *b, struct ss_run const *run) {
  bool const mid = run->mid_mode;
  if (run->used_focus) {
    sb_add(b, "(選んであるオブジェクトが無かったので、設定の画面に出ているオブジェクトを使いました)\n");
  }
  if (run->mid_list) {
    sb_addf(b,
            "選んだもののうち、パーツ上書き@<名前>.ptk・表情パレット %d 個は、そのままにしました(値が一覧から選ぶもので、"
            "中間点ごとには変えられないため。分割するときは、右クリックの「表情分割」を使ってください)。\n",
            run->mid_list);
  }
  if (run->has_mid) {
    sb_addf(b, "もう中間点のあるパーツ上書き@PSDToolKit %d 個は、そのままにしました。\n", run->has_mid);
  }
  if (run->not_target) {
    sb_addf(b, "選んだもののうち、パーツ上書き・表情パレットではない %d 個は、そのままにしました。\n", run->not_target);
  }
  if (run->no_chara) {
    sb_addf(b, "キャラクターID が空のパーツ上書き %d 個は、キャラが決まらないので%sいません。\n", run->no_chara,
            mid ? "区切って" : "分割して");
  }
  if (run->unreadable) {
    sb_addf(b, "中身を読めなかったオブジェクトが %d 個ありました(セリフの頭として数えていません)。\n", run->unreadable);
  }
}

// 中間点で止めたときの文
static void add_mid_fail(struct sbuf *b, struct ss_run const *run) {
  char t1[32];
  char t2[32];
  fmt_time(t1, sizeof(t1), run->fail_start, run->fps);
  fmt_time(t2, sizeof(t2), run->fail_end, run->fps);
  char const *d = run->fail_detail ? run->fail_detail : "";
  sb_add(b, "途中で止めました。\n\n");
  sb_addf(b, "%sの%s(レイヤー %d・%s〜%s)", run->fail_chara ? run->fail_chara : "", kind_label(run->fail_kind),
          run->fail_layer + 1, t1, t2);
  switch (run->fail) {
  case fail_api:
    sb_add(b, "に、中間点を打てませんでした(この AviUtl2 には、中間点を打つ関数がありません)。\n");
    break;
  case fail_build:
    if (run->fail_piece > 0) {
      sb_addf(b, "のパーツ%d の値を読めなかったので、区切らずに止めました。\n", run->fail_piece);
    } else {
      sb_add(b, "の中身を読めなかったので、区切らずに止めました。\n");
    }
    break;
  case fail_create:
    sb_addf(b, "に、%d か所のうち %d か所目(%s)の中間点を打てませんでした。\n", run->fail_npiece, run->fail_piece, d);
    break;
  case fail_position:
    sb_addf(b, "に打った中間点が、違う所にできました(%s)。\n", d);
    break;
  case fail_value:
    sb_addf(b, "のパーツ%d を瞬間移動にできませんでした(%s)。\n", run->fail_piece, d);
    break;
  case fail_other:
    sb_addf(b, "の、パーツ1〜16 のほかの値が変わりました(%s)。\n", d);
    break;
  default:
    sb_add(b, "で止まりました。\n");
    break;
  }
  if (!run->fail_changed) {
    sb_add(b, "このオブジェクトは変えていません。\n");
  } else if (run->restore_ok) {
    sb_add(b, "このオブジェクトは、区切る前の形に作り直しました。\n");
  } else if (run->restore_unavailable || !run->restore_ran) {
    sb_add(b, "作り直しを始められませんでした。元に戻す(Ctrl+Z)で、区切る前に戻してください。\n");
  } else {
    sb_add(b, "区切る前の形に戻せませんでした。元に戻す(Ctrl+Z)で、区切る前に戻してください。\n");
  }
  if (run->objects_split > 0) {
    sb_addf(b, "それまでに区切った %d 個(%d か所)は、区切ったままです。\n", run->objects_split, run->total_cut);
  }
  if (run->left_unsplit > 0) {
    sb_addf(b, "残りの %d 個は、区切っていません。\n", run->left_unsplit);
  }
  if (run->objects_split > 0 && (!run->fail_changed || run->restore_ok)) {
    // 作り直しが 2 つ目の編集なら、元に戻すも 2 回
    sb_addf(b, "すべてを区切る前に戻すときは、元に戻す(Ctrl+Z)を %d 回押してください。\n",
            run->fail_changed && run->restore_alias ? 2 : 1);
  }
}

wchar_t *ss_run_message(struct ss_run const *run, bool *warning) {
  struct sbuf b = {0};
  bool warn = false;
  bool const mid = run->mid_mode;
  char t1[32];
  char t2[32];
  if (!run->ran) {
    sb_add(&b, mid ? "中間点で区切る処理が動きませんでした。何も変えていません。\n"
                   : "分割の処理が動きませんでした。何も変えていません。\n");
    warn = true;
  } else if (run->fail != fail_none && mid) {
    warn = true;
    add_mid_fail(&b, run);
  } else if (run->fail != fail_none) {
    warn = true;
    fmt_time(t1, sizeof(t1), run->fail_start, run->fps);
    fmt_time(t2, sizeof(t2), run->fail_end, run->fps);
    sb_add(&b, "途中で止めました。\n\n");
    sb_addf(&b, "%sの%s(レイヤー %d・%s〜%s)", run->fail_chara ? run->fail_chara : "", kind_label(run->fail_kind),
            run->fail_layer + 1, t1, t2);
    switch (run->fail) {
    case fail_build:
      sb_add(&b, "の中身を書き換えられなかったので、分割せずに止めました(このオブジェクトは変えていません)。\n");
      break;
    case fail_delete:
      sb_add(&b, "を、分割するために消そうとしても消えなかったので、分割せずに止めました。\n");
      break;
    case fail_create:
      sb_addf(&b, "を分割して作るときに、%d 個のうち %d 個目を作れませんでした。\n", run->fail_npiece, run->fail_piece);
      break;
    case fail_position:
      sb_addf(&b, "を分割して作ると、%d 個のうち %d 個目が違う位置にできました。\n", run->fail_npiece, run->fail_piece);
      break;
    case fail_value:
      sb_addf(&b, "を分割して作ると、%d 個のうち %d 個目の値が元と違いました。\n", run->fail_npiece, run->fail_piece);
      break;
    default:
      sb_add(&b, "で止まりました。\n");
      break;
    }
    bool const needs = fail_needs_restore(run->fail);
    if (needs) {
      if (run->restore_ok && !run->restore_recreated) {
        sb_add(&b, "このオブジェクトは、元のまま残っています。\n");
      } else if (run->restore_ok) {
        sb_add(&b, "このオブジェクトは、分割する前の形に作り直しました。\n");
      } else if (run->restore_unavailable || !run->restore_ran) {
        sb_add(&b, "作り直しを始められませんでした。元に戻す(Ctrl+Z)で、分割する前に戻してください。\n");
      } else {
        sb_add(&b, "分割する前の形に作り直せませんでした。元に戻す(Ctrl+Z)で、分割する前に戻してください。\n");
      }
    }
    if (run->objects_split > 0) {
      sb_addf(&b, "それまでに分割した %d 個(%d か所)は、分割したままです。\n", run->objects_split, run->total_cut);
    }
    if (run->left_unsplit > 0) {
      sb_addf(&b, "残りの %d 個は、分割していません。\n", run->left_unsplit);
    }
    if (needs && run->restore_ok && run->restore_recreated) {
      sb_add(&b, "すべてを分割する前に戻すときは、元に戻す(Ctrl+Z)を 2 回押してください(1 回目で作り直しが、2 回目で分割したのが戻ります)。\n");
    }
  } else if (run->selected_total == 0 && mid) {
    sb_add(&b, "オブジェクトが選ばれていません。パーツ上書き@PSDToolKit を選んでから、右クリックの「表情分割(中間点)」を使ってください。\n");
    warn = true;
  } else if (run->selected_total == 0) {
    sb_add(&b, "オブジェクトが選ばれていません。パーツ上書き(パーツ上書き@PSDToolKit・パーツ上書き@<名前>.ptk)か"
               "表情パレット(<キャラ>@表情パレット)を選んでから、右クリックの「表情分割」を使ってください。\n");
    warn = true;
  } else if (run->ngrp == 0 && mid) {
    sb_addf(&b,
            "選んだ %d 個の中に、中間点で区切るもの(キャラクターID があり、中間点の無いパーツ上書き@PSDToolKit)がありません。"
            "何も変えていません。\n",
            run->selected_total);
    warn = true;
  } else if (run->ngrp == 0) {
    sb_addf(&b, "選んだ %d 個の中に、分割するもの(キャラクターID のあるパーツ上書き・表情パレット)がありません。何も変えていません。\n",
            run->selected_total);
    warn = true;
  } else if (run->total_cut == 0) {
    sb_add(&b, mid ? "中間点で区切る所はありませんでした。何も変えていません。\n\n"
                   : "分割する所はありませんでした。何も変えていません。\n\n");
    add_groups(&b, run);
  } else {
    sb_addf(&b, mid ? "表情を中間点で区切りました: %d か所\n\n" : "表情を分割しました: %d か所\n\n", run->total_cut);
    add_groups(&b, run);
  }
  if (run->oom) {
    sb_add(&b, "メモリーが足りなくなりました。\n");
    warn = true;
  }
  if (run->ran) {
    struct sbuf notes = {0};
    add_notes(&notes, run);
    if (notes.len) {
      sb_add(&b, "\n");
      sb_addn(&b, notes.p, notes.len);
    }
    free(notes.p);
  }
  char *u8 = sb_take(&b);
  if (warning) {
    *warning = warn;
  }
  if (!u8) {
    return NULL;
  }
  // 最後の改行は落とす
  size_t len = strlen(u8);
  while (len > 0 && u8[len - 1] == '\n') {
    u8[--len] = '\0';
  }
  int wn = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
  wchar_t *w = wn > 0 ? (wchar_t *)malloc((size_t)wn * sizeof(wchar_t)) : NULL;
  if (w) {
    MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, wn);
  }
  free(u8);
  return w;
}

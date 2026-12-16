// plugin.c
// AviUtl2 の汎用プラグイン(expression_split.aux2)の入口。レイヤー編集のオブジェクトの右クリックのメニューに
// 「表情分割」と「表情分割(中間点)」(0.4.0 から)を足す。中身は expression_split.c。メニューから呼ばれたら、
//   1. 編集(call_edit_section_param)の中で分ける(この 1 つの編集が、元に戻す 1 回分になる。SDK の説明)
//   2. 作れなかったものがあれば、もう 1 つの編集で、そのオブジェクトを消す前の形に作り直す
//      (同じ編集の中で作ったオブジェクトは消してはいけない、と SDK にある。中間点のときは、同じ編集の中で作り直すので、
//      消すのが編集の終わりまで遅れる作りのときだけ)
//   3. 編集を終えてから、結果を小さな画面で知らせる(編集の最中は更新を止めているので、そこでは画面を出さない)
// メニューは register_object_menu_param で足す(register_object_menu と同じ右クリックのメニュー。2 つ目の編集と、
// 編集のあとの知らせのために、編集を自分で呼べる _param のほうを使う)

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <aviutl2_logger2.h>
#include <aviutl2_plugin2.h>

#include "expression_split.h"

// 読み込む AviUtl2 の版の下限(2.1.19a = 2011901。.aup2 の頭の version= と同じ数え方)。これより古いと読み込まない。
// 使う関数(register_object_menu_param・get_host_app_window・get_object_section_num・中間点の create_object_section・
// get_object_section_frame・get_object_item_value・set_object_item_value など)は、どれもこの版より前の SDK にある
// (いちばん新しい create_object_section は、SDK の 2026/7/25 の同期で入った)。本物の AviUtl2 で動かしたのは 2.1.20(2012000)
#define SS_MIN_VERSION 2011901u
#define SS_TITLE L"表情分割"
#define SS_MID_TITLE L"表情分割(中間点)"
#define SS_VERSION L"0.4.0"

static struct aviutl2_edit_handle *g_edit = NULL;
static struct aviutl2_log_handle *g_logger = NULL;

// どちらのメニューから呼ばれたか(register_object_menu_param に渡す印。中身は使わず、場所で見分ける)
static int g_menu_split = 0;
static int g_menu_mid = 1;

static struct aviutl2_common_plugin_table g_common = {
    SS_TITLE,
    SS_TITLE L" v" SS_VERSION L" by まつたけ",
};

__declspec(dllexport) struct aviutl2_common_plugin_table *GetCommonPluginTable(void);
__declspec(dllexport) struct aviutl2_common_plugin_table *GetCommonPluginTable(void) { return &g_common; }

__declspec(dllexport) void InitializeLogger(struct aviutl2_log_handle *logger);
__declspec(dllexport) void InitializeLogger(struct aviutl2_log_handle *logger) { g_logger = logger; }

__declspec(dllexport) bool InitializePlugin(uint32_t version);
__declspec(dllexport) bool InitializePlugin(uint32_t version) {
  if (version < SS_MIN_VERSION) {
    wchar_t msg[256];
    _snwprintf(msg,
               sizeof(msg) / sizeof(msg[0]),
               L"AviUtl2 の版が古いので、読み込みません(この AviUtl2 の版の数 %u。2.1.19a = %u 以上で動きます)。",
               (unsigned)version,
               (unsigned)SS_MIN_VERSION);
    msg[sizeof(msg) / sizeof(msg[0]) - 1] = L'\0';
    MessageBoxW(NULL, msg, SS_TITLE, MB_OK | MB_ICONWARNING);
    return false;
  }
  return true;
}

__declspec(dllexport) void UninitializePlugin(void);
__declspec(dllexport) void UninitializePlugin(void) {}

static void split_proc(void *param, struct aviutl2_edit_section *edit) { ss_run_split((struct ss_run *)param, edit); }

static void restore_proc(void *param, struct aviutl2_edit_section *edit) {
  ss_run_restore((struct ss_run *)param, edit);
}

// AviUtl2 の記録(ログ)に 1 行で残す(記録は 1,024 字まで)
static void log_message(wchar_t const *msg, bool warning) {
  if (!g_logger || !msg) {
    return;
  }
  wchar_t line[1000];
  size_t j = 0;
  for (size_t i = 0; msg[i] && j + 4 < sizeof(line) / sizeof(line[0]); i++) {
    if (msg[i] == L'\n') {
      if (j > 0 && line[j - 1] != L' ') {
        line[j++] = L' ';
        line[j++] = L'/';
        line[j++] = L' ';
      }
      continue;
    }
    line[j++] = msg[i];
  }
  line[j] = L'\0';
  if (warning) {
    g_logger->warn(g_logger, line);
  } else {
    g_logger->info(g_logger, line);
  }
}

static void on_menu(void *param) {
  bool const mid = param == (void *)&g_menu_mid;
  wchar_t const *title = mid ? SS_MID_TITLE : SS_TITLE;
  HWND parent = g_edit ? g_edit->get_host_app_window() : NULL;
  struct ss_run *run = ss_run_create();
  if (!g_edit || !run) {
    MessageBoxW(parent, L"準備ができなかったので、何もしていません。", title, MB_OK | MB_ICONWARNING);
    ss_run_destroy(run);
    return;
  }
  if (mid) {
    ss_run_use_midpoints(run);
  }
  if (!g_edit->call_edit_section_param(run, split_proc)) {
    MessageBoxW(parent,
                L"今は編集できないので、何もしていません(ファイルの書き出し中・ドラッグの最中など)。",
                title,
                MB_OK | MB_ICONWARNING);
    ss_run_destroy(run);
    return;
  }
  if (ss_run_needs_restore(run)) {
    if (!g_edit->call_edit_section_param(run, restore_proc)) {
      ss_run_set_restore_unavailable(run);
    }
  }
  bool warning = false;
  wchar_t *msg = ss_run_message(run, &warning);
  log_message(msg, warning);
  MessageBoxW(parent,
              msg ? msg : L"結果の文を作れませんでした。",
              title,
              MB_OK | (warning ? MB_ICONWARNING : MB_ICONINFORMATION));
  free(msg);
  ss_run_destroy(run);
}

__declspec(dllexport) void RegisterPlugin(struct aviutl2_host_app_table *host);
__declspec(dllexport) void RegisterPlugin(struct aviutl2_host_app_table *host) {
  g_edit = host->create_edit_handle();
  host->register_object_menu_param(SS_TITLE, &g_menu_split, on_menu);
  host->register_object_menu_param(SS_MID_TITLE, &g_menu_mid, on_menu);
}

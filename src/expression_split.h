// expression_split.h
// 「表情分割」の中身。プラグイン(plugin.c)と、AviUtl2 を使わない試しのプログラム(公開していない)で同じものを使う。
// 使い方: ss_run_create → 1 つ目の編集の中で ss_run_split → ss_run_needs_restore なら 2 つ目の編集の中で ss_run_restore
//         → ss_run_message で結果の文を受け取って出す → ss_run_destroy
#pragma once

#include <stdbool.h>
#include <wchar.h>

struct aviutl2_edit_section;
struct ss_run;

struct ss_run *ss_run_create(void);
void ss_run_destroy(struct ss_run *run);

// 「表情分割(中間点)」にする(0.4.0 から。ss_run_split の前に呼ぶ)。パーツ上書き@PSDToolKit だけを、分けずに、
// 「表情分割」が分ける所と同じ所に中間点を打ち、パーツ1〜16 を瞬間移動にする(どの区間も元の値)
void ss_run_use_midpoints(struct ss_run *run);

// 1 つ目の編集: 選んであるパーツ上書き・表情パレットを、セリフと立ち絵の頭で分ける(中間点のときは、中間点で区切る)。
// 1 つでも作れなかったら、そこで止める(そのオブジェクトは ss_run_restore で消す前の形に作り直す。残りには触らない。
// 中間点のときは、同じ編集の中で作り直す。消すのが編集の終わりまで遅れる作りのときだけ、ss_run_restore で作り直す)
void ss_run_split(struct ss_run *run, struct aviutl2_edit_section *edit);

// 作れなかったものがあり、2 つ目の編集(作り直し)が要るか。
// 同じ編集の中で作ったオブジェクトは消してはいけない(SDK の説明)ので、作り直しは別の編集にする
bool ss_run_needs_restore(struct ss_run const *run);

// 2 つ目の編集: 作れなかったオブジェクトの、作ったぶんを消して、消す前の形に作り直す
void ss_run_restore(struct ss_run *run, struct aviutl2_edit_section *edit);

// 2 つ目の編集を呼べなかった(書き出し中など)ときに、プラグインが知らせる
void ss_run_set_restore_unavailable(struct ss_run *run);

// 結果の文(UTF-16。呼んだ側が free する)。*warning は、警告の印で出すか
wchar_t *ss_run_message(struct ss_run const *run, bool *warning);

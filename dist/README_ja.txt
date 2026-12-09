FAST BEAT LOOP RACER GT 高リフレッシュレート対応Mod 0.1.0
https://github.com/NekomanmaCc/FBLR-GT_High_fps
=====================================================

■ 何をするModか
・ゲームの処理（物理・判定・タイマー）を、モニターのHzに関係なく常に毎秒60回で実行します。
  → 120Hz/240Hzでも倍速になりません。
・描画はモニターのHz（例: 240fps）で行い、直前2回分の処理結果の間を補間して表示します。
  → カメラと車などの動きが240fpsで滑らかになります。
  （HUD、パーティクル、スモークなど一部の演出は60fpsのままです）
・1回の処理につき描画が複数回になることで起きる点滅（メニューのロゴ文字、
  路面の反射、建物の影）を防ぐため、描画側の一部の状態を処理1回ごとに揃えます。

■ 導入
ゲームフォルダ（Main.exe と同じ場所）に次のファイルを置くだけです。
  dinput8.dll              … Mod本体
  FBLR-GT_High_fps.ini     … 設定

■ 使う前に
・ドライバー等で設定した 60fps 制限は解除してください（制限したままだと効果がありません）。
・V-Sync は ON 推奨です。
・最初はオフライン（タイムアタック等）で動作を確認してください。

■ ホットキー
  F10 … 補間の ON/OFF 切り替え（比較用。OFFでも速度は正常なまま）
  F9  … ログに現在の統計を書き出し

■ アンインストール
dinput8.dll を削除（または名前を変更）するだけで完全に元に戻ります。
Main.exe のファイル自体は書き換えていません（起動中のメモリ上だけを変更します）。

■ 不具合時の切り分け（FBLR-GT_High_fps.ini）
・調査用のログを出す               → [Debug] Log=1（FBLR-GT_High_fps.log が作られます）
・カクつきやガタつきがある         → [Interpolation] Objects=0 で車の補間だけ止めて確認
・カメラ切り替え時に一瞬流れる     → MinJump / JumpFactor を小さく
・車が補間されない（60fpsのまま）  → MinJump / JumpFactor を大きく
・排他フルスクリーンで起動しない   → [General] FullscreenRefreshRate=-1
・点滅の対策を止めて比較したい     → [General] RenderScheduleFix=0（点滅が戻ります）
・Borderless Fullscreen で枠が出る  → [General] BorderlessFix=1（既定で有効）
・Mod全体を無効化                  → [General] Enable=0
不具合があれば、Log=1 で取った FBLR-GT_High_fps.log を添えて GitHub の Issues で教えてください。
https://github.com/NekomanmaCc/FBLR-GT_High_fps/issues

■ 対応バージョン
Steam版 Main.exe（2020年8月ビルド。有志の日本語化パッチの有無は問いません）。
Modは起動時に、必要な場所を命令の並びから自動で探します。アップデートで
コードの位置がずれただけなら、そのまま対応します。見つからない機能はその機能だけ
止まり、ゲームの速度補正自体が見つからない場合はModが丸ごと止まって、
ゲームは通常どおり動きます。結果は Log=1 のとき FBLR-GT_High_fps.log の RESOLVE 行に出ます。

■ ライセンス
WTFPL です（LICENSE.txt）。

■ 免責
非公式のファン Mod です。開発元・販売元とは関係ありません。無保証で提供します。
この Mod の使用によって起きた損害、データの消失、BAN、その他いかなる問題についても、
作者は責任を負いません。自己責任でご利用ください。

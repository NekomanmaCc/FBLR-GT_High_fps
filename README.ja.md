# FBLR-GT_High_fps — FAST BEAT LOOP RACER GT 高リフレッシュレート対応 Mod

[![build](https://github.com/NekomanmaCc/FBLR-GT_High_fps/actions/workflows/build.yml/badge.svg)](https://github.com/NekomanmaCc/FBLR-GT_High_fps/actions/workflows/build.yml)

[English README](README.md)

FAST BEAT LOOP RACER GT（Steam 版）は 60Hz のモニターを前提に作られています。ゲームの処理が描画 1 回ごとに 1 回進むため、**120Hz では 2 倍速、240Hz では 4 倍速**になります。60fps に制限すれば速度は直りますが、高リフレッシュレートのモニターが活かせません。

この Mod を入れると、ゲームは正しい速度のまま、モニターのリフレッシュレート（120 / 144 / 240 / 360Hz など）で滑らかに描画されます。

## できること

- **ゲーム処理は常に 60Hz**：物理・タイマー・入力は、モニターの Hz に関係なく毎秒ちょうど 60 回処理されます。
- **描画はモニターの Hz で、補間付き**：カメラと車を直前 2 回分の処理結果の間で補間して描くので、240fps で滑らかに動きます。HUD、パーティクル、スモークは 60fps のままです。
- **ちらつき対策**：描画側には「描画 1 回ごとに 1 つ進む」状態があります（影の更新予定、路面の反射、ポストエフェクトの切り替え、メニュー文字のキュー）。これを処理 1 回ごとに揃え、追加の描画も 60Hz のときと同じ見た目にします。これが無いと、メニューのロゴ、路面の反射、建物の影がちらつきます。
- **排他フルスクリーンのリフレッシュレート**：ゲームは 60Hz 固定にしていますが、デスクトップと同じ Hz にします。
- **Borderless Fullscreen の修正**：ゲームの「Borderless Fullscreen」はタイトルバーと枠が残る不具合があるので、それを外します。
- **小さなアップデートに自動で追従**：必要な場所は固定アドレスではなく、起動時に命令の並びから探します。
  - アップデートでコードの位置がずれただけなら、そのまま動きます。
  - 見つからない機能は、その機能だけ止まります。
  - 中心部分が見つからない場合は Mod 全体が止まり、ゲームは通常どおり動きます。

動作確認は 2020 年 8 月の Steam 版（`Main.exe`、6,688,768 バイト）に有志の日本語化パッチを当てた状態で、240Hz で行いました。日本語化パッチが変えるのは Mod が使わない 1 バイトだけで、パッチ前の `Main.exe` でも同じ場所が見つかることを確認済みです。

## 導入

1. [Releases](https://github.com/NekomanmaCc/FBLR-GT_High_fps/releases/latest) から `FBLR-GT_High_fps_X.Y.Z.zip` をダウンロードします。下の手順で自分でビルドしてもかまいません。
2. `dinput8.dll` と `FBLR-GT_High_fps.ini` を、ゲームフォルダ（`Main.exe` と同じ場所）に置きます。ゲームフォルダは、Steam でゲームを右クリック →「管理」→「ローカルファイルを閲覧」で開けます。
3. GPU ドライバーなどで 60fps 制限をかけている場合は解除します。V-Sync は ON を推奨します。
4. ゲームを起動します。

**アンインストール**：`dinput8.dll` を削除するだけです。`Main.exe` のファイル自体は書き換えません（起動中のメモリだけを変更します）。

## ホットキー

| キー | 動作 |
| --- | --- |
| F10 | 補間の ON/OFF（比較用。OFF でも速度は正常） |
| F9 | 現在の統計をログに書き出す |

## 設定（`FBLR-GT_High_fps.ini`）

| セクション | キー | 既定値 | 意味 |
| --- | --- | --- | --- |
| General | `Enable` | 1 | 0 で Mod を無効にする |
| General | `LogicHz` | 60 | ゲーム処理の回数。60 のままにする |
| General | `MaxCatchUp` | 4 | PC が追いつかないとき、表示 1 フレームで処理する最大回数 |
| General | `Max_fps` | 0 | 簡易フレーム制限（0 = なし、V-Sync に任せる） |
| General | `FullscreenRefreshRate` | 0 | 排他フルスクリーンの Hz。0 = デスクトップと同じ、-1 = ゲームの 60Hz、N = N Hz |
| General | `RenderDelta` | 1 | 描画中の演出に実際のフレーム時間を渡す |
| General | `RenderScheduleFix` | 1 | ちらつき対策（0 にするとちらつきが戻る） |
| General | `BorderlessFix` | 1 | 「Borderless Fullscreen」の枠を外す |
| Interpolation | `Enable` / `Camera` / `Objects` | 1 / 1 / 1 | 補間の全体 / カメラ / 物体 |
| Interpolation | `MinJump` / `JumpFactor` | 5.0 / 6.0 | これより大きい移動はワープとみなし補間しない |
| Interpolation | `MaxRotationDeg` | 60 | これより速い回転（タイヤなど）は補間しない |
| Interpolation | `CameraCutAngleDeg` | 45 | 視線がこれ以上変わったらカメラ切り替えとみなす |
| Keys | `ToggleInterpolation` / `DumpStats` | 121 / 120 | 仮想キーコード（F10 / F9） |
| Debug | `Log` | 0 | 1 で `FBLR-GT_High_fps.log` を書き出す（不具合の調査用） |

## うまく動かないとき

まず ini の `[Debug] Log=1` にしてください。`Main.exe` と同じ場所に `FBLR-GT_High_fps.log` が作られます。

- **まだ速く動く**：ログの最初の数行で、Mod が有効になったか分かります。`RESOLVE:` の行に、見つからなかった箇所が出ます。
- **カクつく**：`[Interpolation] Objects=0` を試してください。
- **排他フルスクリーンで起動しない**：`FullscreenRefreshRate=-1` にしてください。
- 不具合の報告は [Issues](https://github.com/NekomanmaCc/FBLR-GT_High_fps/issues) へ。`Log=1` で取った `FBLR-GT_High_fps.log` を添えてください。

## ビルド

mingw-w64（32 ビット向け）が必要です。

```sh
# Linux / WSL
git clone https://github.com/NekomanmaCc/FBLR-GT_High_fps.git
cd FBLR-GT_High_fps
sudo apt install gcc-mingw-w64-i686
make          # -> build/dinput8.dll
make dist     # -> build/dist/（dll + ini + readme）
```

Windows では MSYS2 の *mingw32* シェルで `pacman -S mingw-w64-i686-gcc make` を実行し、`make CC=gcc` でビルドできます。push するたびに GitHub Actions でもビルドされます（`.github/workflows/build.yml`）。

## フォルダ構成

| パス | 内容 |
| --- | --- |
| `src/fblr_high_fps.c` | Mod 本体（dinput8 プロキシ、60Hz 固定処理、補間、描画状態リプレイ、枠なし修正） |
| `src/fblr_resolve.h` | 命令の並びで場所を探す処理（移植性のある C。ネイティブのテストでも使う） |
| `src/fblr_sigs.h` | 自動生成のシグネチャ表（使う場所ごとに 1 つ） |
| `tools/gen_sigs.py` | `Main.exe` から `fblr_sigs.h` を作る |
| `tools/sim_update.py` | コードと変数をずらした「アップデート版」の `Main.exe` を作り、探す処理をテストする |
| `tools/test_resolve.c` | 探す処理を Linux 上で `Main.exe` に対して実行する |
| `docs/NOTES.md` | 解析メモ（原因、効いたこと、効かなかったこと、アドレス表） |
| `docs/fblr_dev20_diagnostic.c` | 最後の診断用ビルド（画面キャプチャ、メモリ差分、ウォッチポイント）。参考用 |
| `AGENTS.md` | このリポジトリで作業する AI エージェント向けの説明 |
| `dist/` | 配布 zip に入れる既定の ini と、利用者向けの readme |
| `LICENSE` | WTFPL |

ゲーム本体（`Main.exe`）は含みません。動かす、テストする、シグネチャを作り直すには、ゲームを持っている必要があります。

## ライセンス

[WTFPL](LICENSE)（Do What The F*ck You Want To Public License, version 2）です。ゲーム本体とそのファイルは対象外で、リポジトリにも含みません。

## 免責

非公式のファン Mod で、開発元・販売元とは関係ありません。無保証で提供します。この Mod の使用によって起きた損害、データの消失、BAN、その他いかなる問題についても、作者は責任を負いません。自己責任で使ってください。オンライン対戦での動作は確認していません。

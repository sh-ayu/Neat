# Neat for LeviMC

[English](README.md)

![ゾンビとロバの頭上に表示された体力バー](assets/icon.png)

## Android 版

**LeviLauncher、ARM64、Minecraft Bedrock 1.26.71.1 専用**です。モブの頭上に現在 HP と最大 HP を表示します。視点を素早く動かしたときも、描画カメラに合わせてバーが移動します。モブの種類名と防具値は Android 版では表示しません。

[Neat-client-android-arm64.mcmod](https://github.com/sh-ayu/Neat/releases/download/v1.0.0/Neat-client-android-arm64.mcmod) を LeviLauncher にインポートし、ゲームを起動します。新規導入時はモブの体力バーが自動で表示されます。以前の設定は維持されます。プレビュー版でオフにしていた場合は、Neat の設定フォルダーにある `enable-1.26.71.1.txt` を `on` に変更して再起動してください。

設定フォルダーの `config.json` では、表示距離 `maxDistance`（既定 24、範囲 4～48 ブロック）とプレイヤーの表示 `showPlayers`（既定 `false`）を変更できます。変更後は再起動してください。

**無効化・復旧**　ゲームを終了し、`enable-1.26.71.1.txt` の内容を `off` に戻してください。起動できない場合は LeviLauncher で Neat を無効にしてください。

[Android 版の依存ライブラリ](android/THIRD_PARTY_NOTICES.md) · [ビルド手順](android/NOTES.md)

## Windows 版

[VazkiiMods の Neat](https://github.com/VazkiiMods/Neat) を参考にした、Minecraft Bedrock 用のクライアント MOD です。モブの頭上にゲーム内の名前、現在／最大 HP、体力に応じて緑から黄・赤に変わるバーを表示します。防具値がある場合は名前の右側に数値を表示します。

### 導入

Windows x64 の Minecraft Bedrock **1.26.60.5** と **LeviLamina Client 26.60.9** 向けです。[LeviLauncher で導入](levilauncher://install/github.com/sh-ayu/Neat?version=0.1.4)できます。手動で導入する場合は、[Releases](https://github.com/sh-ayu/Neat/releases) から `Neat-client-windows-x64.zip` を取得し、展開した `Neat` フォルダーをインスタンスの `mods` に入れます。

モブを 24 ブロック以内に捉えると表示します。ブロックによる遮蔽をクライアントの tick ごとに判定します。透明化したモブ、画面外のモブ、メニュー中、F1 で HUD を隠したときは表示を抑えます。混雑時は近くのラベルを優先し、同時に最大 24 個表示します。マルチプレイの HP 表示はクライアントが受け取る値に従います。

### 設定

防具立て、NPC、サーバーの案内表示に使われる一部のエンティティは表示対象から除外します。サーバー側で名前付きのモブの AI を無効にしている場合も除外されます。

初回起動時に LeviLamina の Neat 用設定ディレクトリに `config.json` を生成します。変更は MOD の再読み込みかゲーム再起動で反映されます。

```json
{
  "enabled": true,
  "maxDistance": 24,
  "showPlayers": false,
  "showArmor": true
}
```

- `maxDistance` は 4〜48 ブロックに収まるよう補正します。
- `showPlayers` は参加者一覧にいる他プレイヤーの表示を有効にします。自分とスニーク中のプレイヤーは対象外です。有効な HP を取得できない場合は `HP ?` と表示します。
- `showArmor` は防具値の表示を切り替えます。

バニラのモブ名は Minecraft の言語設定に従い、英語と日本語で表示できます。カスタム名やプレイヤー名には、ゲームやサーバーから受け取った名前を使います。

### ビルド

xmake 3.x と clang-cl を用意して、Neat ディレクトリから実行します。標準の設定では LeviLamina 26.60.8 のクライアントパッケージを使います。

```powershell
xmake f -m release -y
xmake build -y
```

配布版のビルドには LeviLamina 26.60.8 のヘッダー、Bedrock クライアントデータ `26.60.5-client.16`、クライアント用のインポートライブラリを使いました。ローカル SDK を使う場合はソースと `LeviLamina.lib` のディレクトリを指定します。

```powershell
xmake f -m release -y --ll_src="C:/path/to/LeviLamina" --ll_libdir="C:/path/to/sdk"
xmake build -y
```

成果物は `bin/Neat/` に出力されます。

### ライセンス

実装のライセンスは [MIT](LICENSE) です。Java Edition 版の開発者に感謝します。[オリジナルの Neat](https://github.com/VazkiiMods/Neat) · [依存ライブラリのライセンス](THIRD_PARTY_NOTICES.md)

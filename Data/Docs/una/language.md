# UNA 言語リファレンス

このページの `una` の例は、テスト（`tools/una/language_test.cpp`）が実際にコンパイルしている。

## 基本

ファイルに変数と関数を直接書く。`class Player : public MonoBehaviour { ... };` で囲んでもよい。

```una
// インスペクターに出す値
@editable(0, 20)
float speed = 5.0f;

void OnStart()
{
    Debug::Log($"開始: {speed:1} m/s");
}

void OnUpdate(float dt)
{
    transform.Position += float3(0, 0, speed * dt);
}
```

主なイベントは `OnStart` `OnUpdate(float dt)` `OnFixedUpdate(float dt)` `OnTriggerEnter(Entity other)`。物理のイベントはほかに Stay / Exit もある。`Update` のように名前を間違えると警告が出る。

| 型 | 内容 |
| --- | --- |
| `bool` `int` `float` `string` | `int` は 32 ビット。`0xFF` と `0b1010` も書ける |
| `float2` `float3` `float4` | `v.xy` や `v.zyx` のように成分を選べる |
| `Entity` `Transform` `Physics` など | エンジンのオブジェクト。無いときは `null` |
| `int[]` など | 配列 |
| `enum` で作った型 | 中身は `int` |
| `auto` | 右辺から決まる |

## 配列

```una
int[] scores = [3, 1, 2];
string[] names = {"Ann", "Bob"};

void OnStart()
{
    scores.Add(10);
    scores.Sort();
    foreach (int score in scores)
    {
        Debug::Log(score);
    }
    float3[] points = new float3[4];
    points[0].y = 2.0f;
    Debug::Log(names.Join(", "));
    Debug::Log(scores.Length);
}
```

使えるもの: `Length` `Add` `Insert` `Remove` `RemoveAt` `Pop` `Clear` `Resize` `Contains` `IndexOf` `Reverse` `Copy` `Join`。`Sort` は `int` `float` `string` の配列だけ。

- **代入は同じ配列を共有する。** 別の配列にするには `Copy()` を使う。
- 範囲外の添字は、行番号つきの実行時エラーになる。
- 使われなくなった配列は、関数の実行と実行の間に自動で片付く。
- コンポーネントの配列（`Transform[]`）は無い。`Entity[]` に入れて `GetComponent` で取り出す。
- 配列の配列、`@editable` の配列は使えない。

## 列挙型

```una
enum State { Idle, Run, Jump = 10 }

@editable State current = State::Idle;

string Describe(State state)
{
    switch (state)
    {
        case State::Idle: return "待機";
        case State::Run: return "走行";
        default: return "ジャンプ";
    }
}

void OnStart()
{
    Debug::Log(Describe(current));
}
```

`@editable` を付けた列挙型は、インスペクターでは一覧から選ぶ。

## 関数

```una
float Damage(float base, float scale = 1.0f, int combo = 1)
{
    return base * scale * combo;
}

coroutine Blink(float seconds)
{
    while (true)
    {
        wait(seconds);
        Debug::Log(Damage(10));
    }
}

void OnStart()
{
    Blink(0.5f);
}
```

- 既定値のある引数は後ろに並べる。既定値の式から見えるのはグローバル変数だけ。
- `coroutine` の中では `wait(秒)` で待てる。待っている間も、配列や文字列は残る。

## 式と文

```una
void OnStart()
{
    int flags = 0b0110;
    flags |= 1 << 4;
    flags &= ~2;
    string text = flags > 0 ? "あり" : "なし";

    int n = 0;
    do
    {
        n += 3;
    } while (n < 10);

    for (int i = 0; i < 3; ++i)
    {
        text += $" {i}:{n % (i + 1)}";
    }
    Debug::Log(text);
}
```

文字列の埋め込みは `$"{式}"`。`{値:2}` で小数点以下の桁数を決める。波かっこ自体は `{{` `}}` と書く。

文字列で使えるもの: `Length` `Contains` `StartsWith` `EndsWith` `IndexOf` `Substring` `ToUpper` `ToLower` `Trim` `Replace` `Split` `ToInt` `ToFloat`。長さと位置は、日本語も 1 文字を 1 と数える。

数学関数の追加分: `Math::MinInt` `MaxInt` `ClampInt` `AbsInt` `Damp` `Remap` `PerlinNoise`。

## 警告

エラーが無いときに、次のことを知らせる。

- 使っていない変数（名前を `_` で始めると出ない）
- 実行されない文、終わらないループ
- 条件の中の `=`、`int` 同士の割り算を `float` に入れている所
- イベント名の間違い、初期化より前に読むグローバル変数

名前を間違えたときのエラーには「もしかして '…'」と候補が付く。

## 実行時の決まり

- 1 回の呼び出しで実行できるのは 100 万命令まで。超えると止まり、エラーになる。
- 1 つの配列の要素は 100 万個まで。
- `float` を文字列にすると有効 6 桁になる（以前は 4 桁）。

## 実測

`tools/una/benchmark.cpp` をこの作業のクラウド環境（Linux、g++ -O2）で新旧それぞれ実行した値。Windows の Release ビルドでは測っていない。

| 内容 | 変更前 (ms) | 変更後 (ms) |
| --- | --- | --- |
| float の計算 | 3.0 | 2.5〜2.7 |
| ベクトルの計算 | 2.9 | 2.3 |
| 関数呼び出し | 2.7 | 2.3〜2.4 |
| グローバル変数 | 3.0〜3.1 | 2.6 |
| Transform の読み書き | 4.2〜4.4 | 4.3（差なし） |
| `int` のループ 8 万回 | 命令数の上限で停止 | 3.6 |
| 約 2800 行のコンパイル | 4.2〜4.4 | 5.0〜5.2（遅くなった） |

コンパイルが遅くなったのは、警告の検査と定数の計算が増えたため。

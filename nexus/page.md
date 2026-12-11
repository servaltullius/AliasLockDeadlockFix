# Nexus 페이지 원고 (AliasLockDeadlockFix 1.1.0)

넥서스의 각 입력 칸에 아래 블록을 그대로 붙여 넣는다. 본문은 넥서스 BBCode다. 수치는 `docs/test-results.md`와 `results/`의 측정값이다.

## 모드 이름

```text
Quest Alias Freeze Fix - SKSE
```

이름에 "Freeze"를 넣은 이유: 넥서스 검색은 이름(`name`, `nameStemmed`), 본문, 태그로만 맞추고 요약은 검색하지 않는다(v2 GraphQL `ModsFilter`, 2026-12-11 확인). 플레이어는 "freeze"로 찾는다. 이름을 띄어 쓴 것도 단어 단위 검색 때문이다. DLL과 GitHub 이름은 `AliasLockDeadlockFix` 그대로다.

## 요약 (Short description 칸)

목록에서는 요약이 약 240자에서 잘리므로 240자 안에 끝낸다(아래는 231자).

```text
Fixes one specific vanilla engine deadlock (permanent freeze, not CTD) when a quest fills an alias while alias events, spells, or AI packages run on the same reference. No ESP. Tested on SE 1.5.97, AE 1.6.1170, and 1.7.104 (no VR).
```

## 분류와 태그 제안

- 카테고리: Bug Fixes
- 태그: SKSE Plugin, Bug Fixes, Stability, AI-Generated Content (넥서스에 있는 태그 이름으로 고른다)

## 본문 (Description 칸, BBCode)

```bbcode
[size=5][b]Quest Alias Freeze Fix - SKSE[/b][/size]
[i]DLL and GitHub name: AliasLockDeadlockFix[/i]

An SKSE plugin that removes one specific [b]vanilla engine deadlock[/b]: a permanent freeze where the game stops responding (audio may keep playing, the game uses almost no CPU) and only killing the process gets you out.

It is not a general freeze fix. It fixes one engine defect that was traced to its source in freeze dumps and reproduced on demand.

[size=4][b]What goes wrong[/b][/size]

Two engine jobs touch the same reference (usually the player) at the same time:
[list]
[*]A quest fills one of its aliases on that reference. The engine takes the reference's [i]extra data[/i] lock, then asks for its [i]alias list[/i] lock.
[*]At the same moment another thread does one of these while holding the [i]alias list[/i] lock, and then asks for the [i]extra data[/i] lock:
[list]
[*]sends a magic effect event ([i]OnMagicEffectApply[/i] and similar) to the reference's alias scripts
[*]casts the reference's alias spells (3D load)
[*]dispels them (disable, move)
[*]looks up the reference's alias AI packages
[/list]
[/list]
Each thread holds the lock the other one needs, so neither ever continues. It is not caused by a particular mod. Load orders with many quest and alias mods hit it more often: on the author's heavily modded game the player carried 543 alias instances, and 2 of the 22 freezes recorded over six weeks were this deadlock.

[size=4][b]What this plugin does[/b][/size]

It changes the four engine calls that run that work while holding the alias list lock. Under the lock it only copies the list; the events, spells and package checks then run after the lock is released, in the same order and for the same aliases. The code that adds and removes aliases is untouched.

Before patching, the plugin checks each call and the engine function it calls (instruction, call target, function bytes and the functions it calls). If anything differs, because of a different game version or another mod that already changed the same call, it leaves that spot alone and writes a line to its log.

[size=4][b]Tested[/b][/size]

In game, two threads were made to overlap in exactly the order seen in the freeze dumps:
[list]
[*][b]AE 1.7.104[/b]: without the fix all four paths froze (4 of 4). With the fix: 25 of 25 trials, no freeze.
[*][b]SE 1.5.97[/b]: without the fix 4 of 4 froze. With the fix: 25 of 25, no freeze.
[*][b]AE 1.6.1170[/b]: without the fix 16 of 16 froze. With the fix: 141 trials across releases, no freeze.
[/list]
With the fix, alias scripts still received every event exactly once, alias spells were still applied and removed, and the package lookup still picked the same package.

[b]Not tested:[/b] AE 1.6.640, 1.6.1179 (GOG) and other 1.6.x builds. The plugin verifies the code first and only patches if it matches; otherwise it changes nothing.

Full test records and raw data: [url=https://github.com/servaltullius/AliasLockDeadlockFix/blob/v1.1.0/docs/test-results.md]test results[/url].

[size=4][b]Requirements[/b][/size]
[list]
[*]SKSE64 for your game version
[*]Address Library for SKSE Plugins
[/list]
VR is not supported.

[size=4][b]Installation[/b][/size]

Install with your mod manager. There is no ESP, so you can add or remove it at any time, mid-playthrough included.

To check that it works, open [i]Documents/My Games/Skyrim Special Edition/SKSE/AliasLockDeadlockFix.log[/i]. It should list four [i]Patched ID ...[/i] lines. To turn the fix off, set [i]EnableFix=false[/i] in [i]SKSE/Plugins/AliasLockDeadlockFix.ini[/i].

[size=4][b]Is my freeze this one?[/b][/size]

If you can get a dump of the frozen game, this deadlock looks like this: one thread waits for a write lock inside the alias add (Address Library ID 12046 to 12718 on AE, 11907 to 12583 on SE), and another thread waits for a read lock somewhere below the alias iterator (ID 12720 on AE, 12585 on SE). If your freezes look different, this plugin will not help with them, and it will not hurt either.

[size=4][b]Compatibility[/b][/size]
[list]
[*]Does not hook the lock functions themselves, only four call sites.
[*]If another mod already changed one of those calls, this plugin skips that call and logs it.
[*]Not tested together with other freeze fixes, but it does not touch the code they describe changing.
[*][b]Power Attack Freeze Fix[/b] (SE 1.5.97 only) works on the same alias array lock but fixes a different defect, according to its description: some engine paths take that lock through the wrong lock interface. This plugin fixes the order in which two different locks are taken. Not tested together.
[*][b]AI Package Management Framework[/b] first calls the engine's own alias package lookup, which goes through the call this plugin patches, so both apply. Not tested together.
[/list]

[size=4][b]Known limitations[/b][/size]
[list]
[*]Two more places in the engine take the same two locks in the same order and are not changed: the alias package override lists of NPCs (AE ID 12722 to 12725) and alias cleanup during save loading (AE ID 12728).
[*]In the tests, the "quest fills an alias" side was a test thread calling the engine function directly. That the fix also covers the same overlap in normal play follows from the lock order; it was not measured in normal play.
[/list]

[size=4][b]Source and license[/b][/size]

Source, design notes and test data: [url=https://github.com/servaltullius/AliasLockDeadlockFix]GitHub[/url]
License: GPL-3.0-or-later. The plugin links CommonLibSSE-NG (GPL-3.0-or-later with a modding exception). The license and third-party notices are inside the download.

[size=4][b]Credits[/b][/size]
[list]
[*]CommonLibSSE-NG by alandtse and contributors
[*]Address Library for SKSE Plugins by meh321
[*]SKSE team
[/list]

[size=4][b]AI disclosure[/b][/size]

The plugin code, unit tests, in-game test harness, documentation, this page text and the banner were written by AI coding agents (Anthropic Claude, with OpenAI and Google models for parts of the code, review and research), directed and checked by the author. The AI also traced the freeze in the author's crash dumps and ran the in-game tests on the author's PC. The full source, design notes and raw test data are public on GitHub.

[size=3][b]한국어 요약[/b][/size]
퀘스트가 별칭을 채우는 작업과, 같은 대상(대개 플레이어)의 별칭 이벤트 중계·별칭 주문 시전/해제·별칭 AI 패키지 검사가 겹치면 두 스레드가 서로의 잠금을 기다려 게임이 영구히 멈추는 바닐라 엔진 버그를 고칩니다. ESP가 없어 아무 때나 넣고 뺄 수 있습니다. SE 1.5.97, AE 1.6.1170, AE 1.7.104에서 시험했고, 그 밖의 AE 1.6.x는 코드가 맞을 때만 패치합니다. 코드와 시험 장치, 문서, 이 페이지와 배너는 AI 코딩 에이전트가 만들었고 작성자가 지휘하고 확인했습니다. 소스와 시험 원자료는 GitHub에 있습니다.
```

## 파일 설명 (업로드할 때 Main file 설명 칸)

```text
AliasLockDeadlockFix 1.1.0 for SE 1.5.97, AE 1.6.x and AE 1.7.104 (one DLL). Same as the GitHub release v1.1.0. SHA-256 of the zip: 2f3fe2fc9277f0095b0425aad8b157fbc83289ef54b5fed8a6e498805aad8b89
```

업로드할 파일은 GitHub 릴리스 v1.1.0의 `AliasLockDeadlockFix-1.1.0.zip`과 같은 파일이다.

## 권한 칸 제안

GPL-3.0-or-later라서 다른 사람도 GPL 조건(소스 공개, 같은 라이선스)으로 다시 배포할 수 있다. 넥서스 권한 칸은 이와 어긋나지 않게 둔다.

- Upload permission / Modification permission / Conversion permission: GPL-3.0-or-later 조건으로 허용
- Asset use permission: GPL-3.0-or-later 조건으로 허용
- Asset use permission in mods/files that are being sold: 넥서스 규칙상 유료 배포 여부와 별개로 정한다(사용자 결정)

## 올리기 전에 정한 것과 남은 것

- AI 사용 표기: 표기한다(사용자 결정, 2026-12-11). 넥서스의 "Generative AI usage" 칸은 Mod Content와 Media 모두 AI-Generated로 두고, "Describe how AI was used" 칸에는 본문 "AI disclosure" 절과 같은 문단을 넣는다. 한국어 요약 끝 문장도 같은 내용이다.
- 남은 것: "Is my freeze this one?" 절에 덤프 분석 도구 이름을 넣을지. SkyrimDiag가 넥서스에 공개돼 있다면 그 페이지 링크를 넣는 편이 사용자에게 가장 쉽다.

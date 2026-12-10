# AliasLockDeadlockFix 설계

대상: Skyrim AE 1.6.1170 (`SkyrimSE.exe` SHA256 `c4342088…f33be9`). 함수는 Address Library ID로 적는다.

## 1. 목표

플레이어(또는 다른 참조)의 `ExtraDataList` 잠금(L1)과 `ExtraAliasInstanceArray` 잠금(L2)을 두 스레드가 반대 순서로 잡아 게임이 영구히 멈추는 교착을 없앤다. 별칭 스크립트로 가는 이벤트(`OnMagicEffectApply` 등)는 지금과 같은 내용으로 전달되어야 한다.

## 2. 측정된 교착

덤프 두 개(`SkyrimDiag_Hang_20261204_095917_901`, `SkyrimDiag_Hang_20261210_182101_323`)에서 같은 고리가 나왔다. 두 번 모두 플레이어(0x14) 참조였다.

| 스레드 | 경로 | 쥔 잠금 | 기다리는 잠금 |
|---|---|---|---|
| A (IO 작업 스레드) | `TESQuest`(25083) → `BGSRefAlias`(24011) → 19652 → **12046** → 12718 | L1 쓰기 (`_writerThread`=A, `0x80000001`) | L2 쓰기 |
| B (Papyrus 작업 스레드) | `Spell.Cast` → `MagicCaster` → `TESMagicEffectApplyEvent` → `SkyrimVM::RelayEvent`(54033) → 19656 → **12050** → **12720** → `EventRelayFunctor`(54030) → VM → `HandlePolicy` → `GetUniqueIDs`(12030) → `GetExtraData`(12329) | L2 읽기 (`{0, 1}`) | L1 읽기 |

`BSReadWriteLock`은 `{u32 _writerThread; u32 _lock}`이다. 읽기는 쓰기 비트(0x80000000)가 서 있는 동안만 기다리고, 쓰기는 `_lock`이 0이 될 때까지 기다린다. 그래서 A가 L1을 쓰기로 쥔 채 L2를 기다리고, B가 L2를 읽기로 쥔 채 L1을 기다리면 둘 다 풀리지 않는다.

## 3. 엔진 코드 (언팩한 exe를 capstone으로 디스어셈블, 헤드리스 Ghidra로 디컴파일)

| ID | RVA | 하는 일 | 잠금 |
|---|---|---|---|
| 12046 | 0x16D350 | 참조에 별칭 인스턴스 추가. 별칭 배열이 없으면 만들어 붙인 뒤 12718 호출 | L1 쓰기 → (12718) L2 쓰기 |
| 12718 | 0x182010 | 배열에 `{quest, alias, packages}` 항목을 정렬 삽입 | L2 쓰기 |
| 12047 | 0x16D470 | 별칭 인스턴스 제거. 12719 뒤 배열이 비면 배열을 목록에서 떼어 지운다 | L1 쓰기 → (12719) L2 쓰기 |
| 12719 | 0x1821E0 | 배열에서 항목 제거, 항목 메모리 해제 | L2 쓰기 |
| 12050 | 0x16D5F0 | `GetExtraData(0x88)`로 배열을 얻고(L1 읽기 후 해제) +0x86에서 12720 호출 | 12720 동안 L1은 쥐지 않음 |
| 12720 | 0x1822E0 | L2 읽기를 잡고 항목마다 `functor->vtbl[1](functor, entry->alias)` 호출. 반환값이 1이 아니면 멈춤 | L2 읽기 동안 functor 실행 |
| 12721 | 0x182390 | L2 읽기를 잡고 별칭 인스턴스의 패키지마다 29619 호출 | L2 읽기 → (29619 → 11737) 같은 액터의 L1 읽기 |

12720의 호출자는 세 곳이다(rel32 `call`/`jmp`/`jcc` 전수 스캔).

| 호출 지점 | 위쪽 경로 | functor |
|---|---|---|
| 12050+0x86 | `RelayEvent`(54033) → 19656, 콘솔 `ShowVars`(22926) → 19656, AI 패키지 목록(37505) | `EventRelayFunctor`(vtable ID 217029), `AliasAddPackagesToListFunc` |
| 38753+0x13D | `Actor::Load3D`, `Set3D`, `SwitchRace` 등 | `CastAliasSpellVisitor`(별칭 주문 시전) |
| 38754+0x154 | `Disable`, `MoveTo`, `Revert`, `SwitchRace` 등 | `DispelAliasSpellVisitor`(별칭 주문 해제) |

잠금 순서를 정리하면 이렇다.

- L1 → L2: 12046(추가), 12047(제거), 로드 중 12718(11588+0x1CDD).
- L2 → L1: 12720이 쥔 채 부르는 functor(관측된 교착), 12721이 쥔 채 부르는 29619.

## 4. 수정안 비교

| 안 | 내용 | 동작 변화 | 위험 | 판정 |
|---|---|---|---|---|
| (a) 12720을 복사 후 호출로 | L2 읽기 아래에서 `entry->alias` 포인터만 복사하고 L2를 푼 뒤 functor 호출 | functor가 L2 없이 돈다. 순회 시점이 "복사한 순간"으로 바뀐다 | functor에는 항목이 아니라 별칭 포인터만 넘어간다(`mov rdx,[rax+8]`). `BGSBaseAlias`는 퀘스트가 소유해 실행 중 해제되지 않으므로 항목이 해제돼도 복사본은 유효하다. 별칭 주문 시전·해제 functor는 제거와 순서가 엇갈릴 수 있다(아래) | **채택, 단 12050 경로만** |
| (b) 12046이 L1을 놓고 12718 호출 | 배열 get-or-create만 L1 아래에서 하고 L1을 푼 뒤 L2 | 별칭 추가가 L1 없이 일어난다 | 12047이 L1 아래에서 빈 배열을 지우므로, L1을 놓는 순간 다른 스레드가 배열을 지울 수 있다(해제된 배열에 삽입). 12047·로드 경로도 같이 바꿔야 하고 순서 역전은 12047에도 남는다 | 기각 |
| (c) 이벤트 중계를 미룸 | `RelayEvent`의 별칭 중계를 다른 시점으로 큐잉 | `OnMagicEffectApply`가 늦게 도착, 효과가 이미 끝난 뒤일 수 있음 | 이벤트 순서·인자 수명 문제. 37505·38753 경로는 못 고침 | 기각 |

### 채택안: 12050+0x86의 호출만 바꾼다

12050이 12720을 부르는 `call` 한 곳을 플러그인 함수로 바꾼다. 38753·38754는 원래 12720을 그대로 부른다.

```
ForEachAliasUnlocked(ExtraAliasInstanceArray* array, Functor* functor):
    L2.LockForRead()
    aliases = [entry->alias for entry in array->aliases if entry && entry->alias]   // 원래와 같은 건너뛰기 조건, 같은 순서
    L2.UnlockForRead()
    for alias in aliases:
        if functor->vtbl[1](functor, alias) != 1: break                         // 원래와 같은 중단 조건
```

복사본 저장소는 스택의 고정 배열(64개)이고, 그보다 많으면 `new (std::nothrow)`로 잡는다. 할당이 실패하면 원래 12720을 그대로 부른다(동작은 바닐라와 같고 교착 가능성도 바닐라와 같다).

12050 경로만 고르는 이유:

- 관측된 교착(이벤트 중계)이 이 경로다.
- 이 경로의 functor는 결과가 순회 시점에만 의존한다. `EventRelayFunctor`는 별칭 스크립트 핸들로 이벤트를 VM 큐에 넣고, 스크립트는 나중에 실행된다. 바닐라에서도 이벤트가 실행될 때 별칭은 이미 비어 있을 수 있다. `AliasAddPackagesToListFunc`(38183)는 별칭 객체의 패키지 목록을 읽어 리스트에 붙일 뿐이고, 그 리스트는 바닐라에서도 L2를 놓은 뒤 쓰인다. 그래서 복사 시점에 순회를 끝낸 바닐라 실행과 구별되지 않는다(추론).
- 38753·38754의 functor는 주문을 걸거나 푼다. 복사 뒤 다른 스레드가 그 별칭을 제거하고 주문을 해제한 다음 이쪽이 주문을 걸면, 별칭에서 빠진 액터에 별칭 주문이 남는다. 바닐라에서는 제거(L2 쓰기)가 순회가 끝날 때까지 기다리므로 이 순서가 나오지 않는다. 바닐라와 다른 상태가 생길 수 있어 이번 범위에서 뺐다.

### 원래 동작과 달라지는 점

- 12050 경로의 functor가 L2 없이 돈다. 그동안 같은 참조에 별칭 추가·제거가 진행될 수 있다. functor가 받는 것은 복사한 순간의 별칭 목록이다.
- functor 안에서 같은 참조의 별칭을 추가·제거하면 바닐라는 자기 교착이었지만 이제는 진행된다. 이런 functor는 엔진에 없다(바닐라에서 교착하므로).

### 설치 조건 (하나라도 어긋나면 패치하지 않고 로그만 남긴다)

- 런타임이 1.6.1170이다.
- 12720의 0x9C바이트 전체가 기대값과 같다. 이것으로 구조 오프셋(+0x10 배열, +0x20 크기, +0x28 잠금, 항목+8 별칭, vtbl+8)과 건너뛰기·중단 조건이 분석한 그대로임을 확인한다.
- 12050+0x86의 5바이트가 `E8 65 4C 01 00`(12720 호출)이다. 다른 모드가 이 호출을 이미 바꿨다면 덮어쓰지 않는다.

설정은 `SKSE/Plugins/AliasLockDeadlockFix.ini`의 `[General] EnableFix`(기본 true)이다.

## 5. 시험 설계

자연 빈도가 낮아(같은 구성 새 게임 20회 중 0회) 효과는 일부러 일으킨 경합으로 판정한다.

### 시험용 빌드

CMake 옵션 `ALDF_TEST_HOOKS=ON`으로 만든 DLL에만 아래 지연 장치가 들어간다. 배포용 DLL에는 없다.

덤프에 남은 순서(B가 L2 읽기 → A가 L1 쓰기 → A가 L2 쓰기 요청 → B가 L1 읽기 요청)를 그대로 강제한다.

- **B**: 엔진이 시험 효과(`ALDF_TestEffect`)의 `OnMagicEffectApply`를 플레이어 별칭으로 중계하는 실제 경로(12050 → 12720 → `EventRelayFunctor`)다. L2 읽기를 쥔 동안 멈춘다. 바닐라 모드에서는 엔진 코드를 한 바이트도 바꾸지 않는다. 12720이 L2 읽기를 쥔 채 별칭마다 부르는 `EventRelayFunctor` vtable(ID 217029)의 슬롯 1(원래 54030을 가리키는 데이터)만 플러그인 함수로 바꾼다. 이 함수는 반환 주소가 12720+0x6A인 호출에서만 조건을 보고, 첫 호출에서 멈춘 뒤 원래 54030을 부른다. 12050·12720이 바닐라 그대로여야 덤프 분석기(SkyrimDiag)가 12720의 코드 해시와 +0x30의 `LockForRead` 호출로 L2 읽기 보유를 확인하기 때문이다. 설치 전에 슬롯 값이 54030인지 확인하고, 다르면 재현 장치를 켜지 않는다. 수정 모드에서는 `ForEachAliasUnlocked`의 같은 자리(L2 읽기 직후, 복사 전)에서 멈춘다. 조건은 시험 전역 변수가 켜져 있고, 배열이 플레이어의 것이고(바닐라 모드는 이벤트 대상이 플레이어이고), functor가 `EventRelayFunctor`이고, 이벤트 이름이 `OnMagicEffectApply`이며, 이벤트의 효과가 `ALDF_TestEffect`인 경우다(`EventRelayFunctor`+0x10 → `MagicEffectApplyArguments`+0x8 → `TESMagicEffectApplyEvent::magicEffect`, 53978·54033 디스어셈블). 조건이 맞으면 A를 시작하고, A가 12046에 들어갈 때까지(최대 `RendezvousTimeoutMs`) 기다린 뒤 300ms 더 기다리고 진행한다. 한 번 쓰면 전역 변수를 0으로 내린다.
- **A**: 플러그인이 만든 별도 스레드가 엔진의 별칭 추가 함수 12046을 `(플레이어 extraList, ALDF_FillQuest, 그 별칭 0, nullptr)`로 직접 부른다. 덤프 두 개에서 L1 쓰기를 쥐고 L2 쓰기를 기다린 바로 그 함수이고, 잠금 동작은 12046 → 12718의 바닐라 코드 그대로다. 끝나면 12047로 같은 인스턴스를 지운다.
- **감시**: B가 멈춤을 끝낸 뒤 중계가 5초 안에 끝나지 않으면 감시 스레드가 `DEADLOCK suspected`를 로그에 남긴다. A가 12046 안에 5.3초 넘게 있어도 같다.

A를 퀘스트 시작으로 촉발하지 않은 이유(측정, 2026-12-11 시험 로그): 퀘스트 시작(`Quest.Start`, 콘솔 `startquest`)과 주문 시전(`Spell.Cast`)은 둘 다 메인 스레드의 프레임에서 출발한다. 멈춘 작업 스레드는 그 프레임을 붙잡아 다른 촉발이 실행되지 못한다. A를 먼저 멈추면 B가 15초 동안 오지 않았고, B를 먼저 멈추면 콘솔 명령이 15초 동안 실행되지 않았다. 덤프의 A는 IO 작업 스레드에서 이미 진행 중이던 퀘스트 시작이었다. 시험에서는 같은 함수를 프레임과 묶이지 않은 스레드에서 불러 그 상황을 만든다.

### 시험용 플러그인 (`AliasLockDeadlockFixTest.esp`, 저장소의 `tests/ingame/`)

- `ALDF_TestArm`(전역 변수): 1이면 다음 한 번의 경합을 일으킨다.
- `ALDF_EventCount`(전역 변수): 별칭 스크립트가 받은 시험 효과 이벤트 수.
- `ALDF_ProbeQuest`(게임 시작 시 실행): 별칭 `Player`(PlayerRef 고정)에 `ALDF_ProbeAliasScript`. `OnMagicEffectApply`에서 효과가 `ALDF_TestEffect`이면 `ALDF_EventCount`를 1 올린다.
- `ALDF_FillQuest`: 별칭 `Target` 하나. A가 이 퀘스트·별칭으로 12046을 부른다. 퀘스트 자체는 시작하지 않는다.
- `ALDF_TestEffect`/`ALDF_TestSpell`: 스크립트형 자기 대상 즉시 효과 하나. 겉으로 보이는 영향이 없다.

### 한 번의 시행 (`tests/ingame/run_trials.py`)

1. `ALDF_TestArm`=1.
2. devbench `papyrus call`로 `ALDF_TestSpell.Cast(player, player)`.
3. 판정: 바닐라 모드는 로그의 `DEADLOCK suspected`와 게임 멈춤, SkyrimDiag Hang 덤프와 분석기의 `engine_lock_deadlock`. 수정 모드는 로그에 두 스레드가 만났음(`A enters ID 12046 (B is holding)`, `(A entered)`), A·B 모두 반환, 인스턴스 제거, `ALDF_EventCount`가 1 증가, 게임이 계속 응답.

통과 기준: 바닐라 N/N 교착, 수정 0/N 교착, 수정에서 시행마다 이벤트 1건 전달.

## 6. 남은 위험과 범위 밖

- 12721(별칭 AI 패키지 검사, `Actor::CheckForCurrentAliasPackage` 37398 → 12057)도 L2 읽기를 쥔 채 같은 액터의 L1 읽기를 요청한다(29619 → 11737). 같은 종류의 교착이 NPC에서 날 수 있다. 이번 수정은 다루지 않는다.
- 38753·38754(별칭 주문 시전·해제)는 L2를 쥔 채 functor를 부른다. functor가 같은 액터의 L1을 요청하는지는 정적으로 확인하지 못했다(가상 호출).
- 12050은 바닐라에서도 L1을 놓은 뒤 배열 포인터를 쓴다. 그 사이 12047이 빈 배열을 지우면 해제된 메모리를 읽는다. 이 경합은 바닐라에 있던 것이고, 수정은 배열을 만지는 시간을 줄일 뿐 없애지는 않는다.
- SE 1.5.97, AE 1.6.640, 1.6.1179, 1.7.x는 Address Library ID 대응과 바이트를 확인한 뒤 추가한다.

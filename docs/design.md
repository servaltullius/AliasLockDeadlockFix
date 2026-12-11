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
| 12721 | 0x182390 | L2 읽기를 잡고 별칭 인스턴스의 패키지마다 29619 호출. 처음 참인 패키지를 L2를 푼 뒤 반환 | L2 읽기 → (29619) 같은 액터의 L1 읽기 |
| 12057 | 0x16D9D0 | `GetExtraData(0x88)`로 배열을 얻고(L1 해제) +0x23에서 12721로 꼬리 분기. 12721의 유일한 호출자 | 12721 동안 L1은 쥐지 않음 |
| 29619 | 0x4962E0 | 패키지가 지금 이 액터에 맞는지 검사. 한 번만 실행(0x400)이면 11737, 위치 유형 6이면 20254(GetLinkedRef)로 같은 액터의 L1 읽기 | L1 읽기 |

12720의 호출자는 세 곳이다(rel32 `call`/`jmp`/`jcc` 전수 스캔).

| 호출 지점 | 위쪽 경로 | functor |
|---|---|---|
| 12050+0x86 | `RelayEvent`(54033) → 19656, 콘솔 `ShowVars`(22926) → 19656, AI 패키지 목록(37505) | `EventRelayFunctor`(vtable ID 217029), `AliasAddPackagesToListFunc` |
| 38753+0x13D | `Actor::Load3D`, `Set3D`, `SwitchRace` 등 | `CastAliasSpellVisitor`(별칭 주문 시전) |
| 38754+0x154 | `Disable`, `MoveTo`, `Revert`, `SwitchRace` 등 | `DispelAliasSpellVisitor`(별칭 주문 해제) |

잠금 순서를 정리하면 이렇다.

- L1 → L2: 12046(추가), 12047(제거), 로드 중 12718(11588+0x1CDD).
- L2 → L1: 아래 네 경로. 모두 같은 액터에서 12046·12047과 겹치면 2절과 같은 고리가 된다.

| 경로 | L2를 쥔 채 L1까지 | 조건 | 근거 |
|---|---|---|---|
| 12050 → 12720 → `EventRelayFunctor` | VM → `HandlePolicy` → `GetUniqueIDs`(12030) → `GetExtraData` | 별칭이 있는 참조로 가는 이벤트 | 관측된 교착(덤프 두 개, 유도 4/4) |
| 38753 → 12720 → `CastAliasSpellVisitor`(vtable 207685, 슬롯 1 = 38846) | 34464(`PermanentMagicFunctor`) → `MagicCaster::FindTargets`(34410) → `MagicTarget` 38786+0x40 → `Actor::GetGhost`(37275). 그 뒤의 적용 이벤트 중계(34526 → 34604 → `RelayEvent` → 19655)도 L1을 잡는다 | 새로 적용되는 별칭 주문이 있을 때. 스크립트 유무와 무관 | 유도 교착 덤프의 B 스택(측정, test-results.md "나머지 세 경로") |
| 38754 → 12720 → `DispelAliasSpellVisitor`(vtable 207687, 슬롯 1 = 38848) | `MagicTarget::Dispel`(34505) → `ActiveEffect::Update`(34092) → `SendActiveEffectApplyRemoveEvent`(34129) → VM 싱크 53960 → `SendEvent`(104800) → `ActiveMagicEffectEventArguments`(54233) → 54079 → `GetUniqueIDs` | 해제되는 효과에 Papyrus 스크립트가 붙어 있을 때. `SendEvent`는 붙은 객체가 있을 때만 인자를 포장한다(104800+0xD9) | 유도 교착 덤프의 B 스택(측정). 스크립트 없는 효과에서 L1을 잡는지는 미확인 |
| 37398 → 12057 → 12721 → 29619 | 11737 또는 20254 → 11778 | 액터의 별칭에 패키지가 있고, 평가하는 패키지가 한 번만 실행이거나 연결 참조 위치일 때. 조건식 평가(29889)는 가상 호출이라 미확인 | 한 번만 실행 패키지로 유도 교착(측정, 12721+0x8B → 29619+0x8B → 11737+0x30). 연결 참조 위치는 정적 |

## 4. 수정안 비교

| 안 | 내용 | 동작 변화 | 위험 | 판정 |
|---|---|---|---|---|
| (a) 12720·12721을 복사 후 호출로 | L2 읽기 아래에서 별칭 포인터(12721은 패키지 포인터)만 복사하고 L2를 푼 뒤 functor(29619)를 부름 | functor가 L2 없이 돈다. 순회 시점이 "복사한 순간"으로 바뀐다 | functor에는 항목이 아니라 별칭 포인터만 넘어간다(`mov rdx,[rax+8]`). `BGSBaseAlias`는 퀘스트가 소유해 실행 중 해제되지 않으므로 항목이 해제돼도 복사본은 유효하다. 패키지 수명은 아래 | **채택, 네 지점** |
| (b) 12046이 L1을 놓고 12718 호출 | 배열 get-or-create만 L1 아래에서 하고 L1을 푼 뒤 L2 | 별칭 추가가 L1 없이 일어난다 | 12047이 L1 아래에서 빈 배열을 지우므로, L1을 놓는 순간 다른 스레드가 배열을 지울 수 있다(해제된 배열에 삽입). 12047·로드 경로도 같이 바꿔야 하고 순서 역전은 12047에도 남는다 | 기각 |
| (c) 이벤트 중계를 미룸 | `RelayEvent`의 별칭 중계를 다른 시점으로 큐잉 | `OnMagicEffectApply`가 늦게 도착, 효과가 이미 끝난 뒤일 수 있음 | 이벤트 순서·인자 수명 문제. 37505·38753 경로는 못 고침 | 기각 |

### 채택안: L2 아래에서는 복사만 한다

3절의 네 경로가 L2를 쥐는 자리를 플러그인 함수로 바꾼다.

| 지점 | 원래 바이트 | 바꾼 뒤 |
|---|---|---|
| 12050+0x86 | `E8 65 4C 01 00` (`call 12720`) | `call ForEachAliasUnlocked` |
| 38753+0x13D | `E8 3E EC AB FF` (`call 12720`) | `call ForEachAliasUnlocked` |
| 38754+0x154 | `E8 67 EA AB FF` (`call 12720`) | `call ForEachAliasUnlocked` |
| 12057+0x23 | `E9 98 49 01 00` (`jmp 12721`) | `jmp FindAliasPackageUnlocked` |

```
ForEachAliasUnlocked(ExtraAliasInstanceArray* array, Functor* functor):
    L2.LockForRead()
    aliases = [entry->alias for entry in array->aliases if entry && entry->alias]   // 원래와 같은 건너뛰기 조건, 같은 순서
    L2.UnlockForRead()
    for alias in aliases:
        if functor->vtbl[1](functor, alias) != 1: break                         // 원래와 같은 중단 조건
```

```
FindAliasPackageUnlocked(ExtraAliasInstanceArray* array, Actor* actor):
    L2.LockForRead()
    packages = [p for entry in array->aliases if entry && entry->instancedPackages
                  for p in *entry->instancedPackages if p]                        // 12721과 같은 순서
    L2.UnlockForRead()
    for p in packages:
        if ID29619(p, actor): return p                                            // 12721처럼 처음 참에서 멈춤
    return nullptr
```

복사본 저장소는 스택의 고정 배열(64개)이고, 그보다 많으면 `new (std::nothrow)`로 잡는다. 할당이 실패하면 원래 12720·12721을 그대로 부른다(동작은 바닐라와 같고 교착 가능성도 바닐라와 같다).

복사 후 호출이 바닐라와 구별되지 않는 이유(추론):

- `EventRelayFunctor`는 별칭 스크립트 핸들로 이벤트를 VM 큐에 넣고, 스크립트는 나중에 실행된다. 바닐라에서도 이벤트가 실행될 때 별칭은 이미 비어 있을 수 있다. `AliasAddPackagesToListFunc`(38183)는 별칭 객체의 패키지 목록을 읽어 리스트에 붙일 뿐이고, 그 리스트는 바닐라에서도 L2를 놓은 뒤 쓰인다.
- 패키지 검색: 항목의 패키지 배열은 별칭을 키로 하는 전역 맵(ID 369285)의 값이다. 24011(별칭 채우기)이 맵에서 꺼내 12046에 넘긴다. 맵 삽입은 `BGSRefAlias::Load`(24013, 데이터 로드), 항목 삭제는 `BGSRefAlias` 소멸자 본문(24009), 전체 비우기는 종료 경로의 24010(36551 ← 36544)뿐이다. 12719(별칭 제거)는 0x18바이트 항목만 지운다. 그래서 L2를 푼 뒤에도 복사한 `TESPackage*`는 유효하다. 바닐라 12721도 찾은 패키지를 L2를 푼 뒤 돌려주고, 호출자는 잠금 없이 그것을 쓴다.
- 별칭 주문 시전(38753): 복사 뒤 다른 스레드가 그 별칭을 비우면 별칭에서 빠진 액터에 별칭 주문이 남을 수 있다. 이 상태는 바닐라에도 있다. 24012(별칭 비우기)는 별칭 주문을 먼저 해제하고(+0x19E, 38717 → `MagicTarget::Dispel`) 인스턴스는 그 뒤에 제거한다(+0x229, 19653 → 12047). 그래서 바닐라에서도 38753이 L2를 쥔 채 그 사이에 주문을 다시 걸면 같은 상태가 된다. 수정은 그 창을 넓힐 뿐 새 상태를 만들지 않는다. 24011(채우기)은 인스턴스를 추가한 뒤 `Actor::AddSpell`(38716)로 주문을 직접 걸므로, 복사 뒤 추가된 별칭의 주문이 빠지지 않는다.
- 별칭 주문 해제(38754): 해제는 여러 번 해도 같으므로, 복사 뒤 제거된 별칭의 주문을 다시 해제해도 결과가 같다. 복사 뒤 추가된 별칭은 해제되지 않는데, 바닐라에서도 추가(L2 쓰기)가 순회 뒤로 밀리면 같다.

### 원래 동작과 달라지는 점

- 네 지점의 functor(29619)가 L2 없이 돈다. 그동안 같은 참조에 별칭 추가·제거가 진행될 수 있다. functor가 받는 것은 복사한 순간의 별칭(패키지) 목록이다.
- functor 안에서 같은 참조의 별칭을 추가·제거하면 바닐라는 자기 교착이었지만 이제는 진행된다. 이런 functor는 엔진에 없다(바닐라에서 교착하므로).

### 설치 조건 (지점마다 따로 판정한다. 어긋난 지점은 패치하지 않고 로그만 남긴다)

1.0.0은 1.6.1170의 바이트를 통째로 비교했다. 1.1.0부터는 런타임 계열(SE, AE)마다 표 하나(`src/alias_patches.h`)를 두고, 버전마다 달라지는 rel32 변위를 가린 채 비교한다.

- 대상 함수(SE 12585·12586, AE 12720·12721): rel32 변위를 가린 바이트가 기대값과 같고, 함수 안의 rel32 호출이 Address Library의 정해진 ID를 가리킨다. 이것으로 구조 오프셋(+0x10 배열, +0x20 크기, +0x28 잠금, 항목+8 별칭, vtbl+8)과 건너뛰기·중단 조건이 분석한 그대로임을 확인한다.

  | 함수 | 길이 | 내부 호출 |
  |---|---|---|
  | AE 12720 | 0x9C | +0x30 → LockForRead 68233, +0x80 → UnlockForRead 68239 |
  | SE 12585 | 0xA4 | +0x29 → 66976, +0x38 → BSTArray begin 12803, +0x46 → end 12808, +0x90 → 66982 |
  | AE 12721 | 0xD6 | +0x3B → 68233, +0x86 → 29619, +0xB0 → 68239 |
  | SE 12586 | 0xD6 | +0x3B → 66976, +0x86 → 28817, +0xB0 → 66982 |

- 패치 지점: 첫 바이트가 기대한 명령이고, rel32가 검증을 통과한 대상 함수를 가리킨다.

  | 경로 | AE | SE |
  |---|---|---|
  | 이벤트 중계 | 12050+0x86 `call` | 11911+0xEB `call` |
  | 별칭 주문 시전 | 38753+0x13D `call` | 37804+0x13D `call` |
  | 별칭 주문 해제 | 38754+0x154 `call` | 37805+0x154 `call` |
  | 별칭 패키지 검색 | 12057+0x23 `jmp` | 11918+0x5A `call` |

- 대상 함수가 검증에 실패하면 그 함수를 쓰는 지점을 모두 건너뛴다. Address Library에 ID가 없으면 그 ID에 기대는 함수·지점만 건너뛴다(ID를 직접 조회하면 게임이 종료되므로 매핑을 검색한다).
- 다른 모드가 이 호출을 이미 바꿨다면 rel32 대상이 달라 덮어쓰지 않는다.
- 엔진 코드를 쓰기 전에 트램펄린 스텁을 만들고 거리를 확인한다. 실패하면 엔진 코드는 그대로다.
- SE 1.5.97과 AE 1.6.640·1.6.1170·1.7.104는 언팩한 실행 파일로 이 표를 확인했고 게임 안에서도 시험했다. 1.6.640과 1.7.104의 두 함수는 rel32 변위를 가리면 1.6.1170과 바이트가 같다. 그 밖의 1.6.x는 실행 파일이 없어 확인하지 못했다. 코드가 같으면 패치되고, 다르면 로그만 남는다.
- SE의 `ExtraDataList`는 잠금이 +0x10(AE는 +0x18)이라 구조가 다르다. 이 수정은 그 오프셋을 직접 쓰지 않는다. 별칭 배열(`ExtraAliasInstanceArray`)의 +0x10·+0x28은 두 계열이 같다.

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

### 나머지 세 경로 시험 (`src/test_paths.cpp`, `tests/ingame/run_path_trials.py`)

이벤트 중계 말고 3절의 세 경로를 같은 순서(B가 L2 읽기 → A가 L1 쓰기 → A가 L2 쓰기 요청 → B가 L1 읽기 요청)로 맞물린다.

- **B**: 플러그인 스레드가 엔진 함수를 플레이어에 대해 직접 부른다. 패치한 지점이 그 함수 안에 있으므로 바닐라·수정 모드 모두 실제 지점을 지난다.
  - 시전: `38753(player, false, false, false, false)`. 뒤의 넷은 기본 주문·종족 주문·기본 객체 주문·착용 마법 여부라, 모두 거짓이면 별칭 주문만 건다.
  - 해제: `38754(player, false, false, false, false)`. 별칭 주문만 해제한다(다섯째 인자가 착용 마법 해제).
  - 패키지: `12057(&player->extraList, player)`.
- **멈춤 지점** (B 스레드에서 처음 한 번만):
  - 시전·해제는 두 visitor vtable(ID 207685·207687)의 슬롯 1을 감싼 함수다. 바닐라는 12720이 L2를 쥔 채 부르고, 수정은 L2 없이 부르므로 A가 막히지 않아야 한다.
  - 패키지는 바닐라에서 12721+0x3B의 `LockForRead` 호출(`E8 F0 6C B4 00`)을 바꾼 함수다. 잠금을 잡은 뒤 멈춘다. 수정에서는 `FindAliasPackageUnlocked`의 읽기 guard가 같은 자리에서 멈춘다.
  - 멈추면 A를 시작하고, A가 12046에 들어갈 때까지 기다린 뒤 300ms 더 기다리고 진행한다. A와 감시는 위와 같고, 로그 접두어는 `[test-path]`다.
- **촉발**: 시험 전역 변수 `ALDF_PathArm`을 2(시전)·3(해제)·4(패키지)로 놓으면 50ms 안에 플러그인이 0으로 내리고 B를 시작한다.
- **시험용 플러그인에 더하는 것**:
  - `ALDF_PathArm`, `ALDF_PathStartCount`, `ALDF_PathFinishCount`(전역 변수).
  - `ALDF_PathEffect`: 스크립트형 상수 효과, `ALDF_PathEffectScript`가 `OnEffectStart`·`OnEffectFinish`를 센다. 스크립트가 있어야 해제 때 엔진이 `OnEffectFinish`의 인자를 포장한다.
  - `ALDF_PathAbility`: 그 효과의 자기 대상 능력.
  - `ALDF_PathPackage`: 한 번만 실행(0x400) 패키지.
  - `ALDF_ProbeQuest`의 `Player` 별칭에 주문 `ALDF_PathAbility`와 패키지 `ALDF_PathPackage`를 붙인다.
- **판정**:
  - 바닐라는 `[test-path] DEADLOCK suspected`와 게임 멈춤.
  - 수정은 두 스레드가 만났고 A·B가 모두 반환했으며 인스턴스가 지워졌고 게임이 계속 응답해야 한다. 종류별로 더 본다. 시전은 능력이 없다가 생기고 `OnEffectStart`가 1건 온다. 해제는 능력이 있다가 없어지고 `OnEffectFinish`가 1건 온다. 패키지는 검색 결과가 `ALDF_PathPackage`다.
  - 실행기는 시전 전에 `Actor.DispelSpell`로 능력을 지우고, 해제 전에 능력이 없으면 시전 시행을 먼저 한다.

## 6. 남은 위험과 범위 밖

- 12722~12725(TESNPC 24670~24673이 부르는 별칭 덮어쓰기 패키지 목록 4종)도 L2 읽기를 쥔 채 24781 → 29619를 부른다. 12721과 같은 종류다. 이번 수정은 다루지 않는다.
- 12728은 L2 쓰기를 쥔 채 24012 → 19653 → 12047(L1 쓰기)을 부른다. 호출자는 세이브 로드(`TESObjectREFR::FinishLoadGame` 19531 ← 12097)뿐이다.
- 29619의 조건식 평가(29889)가 L1을 잡는 조건 함수를 부르는지는 가상 호출이라 확인하지 못했다. 수정은 29619 전체를 L2 밖으로 옮기므로 결과와 무관하다.
- 12050은 바닐라에서도 L1을 놓은 뒤 배열 포인터를 쓴다. 그 사이 12047이 빈 배열을 지우면 해제된 메모리를 읽는다. 이 경합은 바닐라에 있던 것이고, 수정은 배열을 만지는 시간을 줄일 뿐 없애지는 않는다.
- AE 1.6.1179(GOG)와 1.6.640·1.6.1170 외의 1.6.x, 1.7.104 외의 1.7.x는 게임 안에서 시험하지 않았다. 4절의 검증을 통과할 때만 패치한다. VR은 빌드하지 않는다.

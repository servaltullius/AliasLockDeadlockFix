# 게임 안 유도 경합 시험 결과 (2026-12-11)

환경: Skyrim AE 1.6.1170, MO2 프로필 `TKL - MUNG ADDON - SPS Test`(플러그인 4,262개 활성), 세이브 `TN_autotest_base`(리버우드), 시험용 DLL(`build.cmd test`)과 `AliasLockDeadlockFixTest.esp`. 시험 방법은 [design.md](design.md) 5절, 실행기는 `tests/ingame/run_trials.py`(이벤트 중계)와 `tests/ingame/run_path_trials.py`(나머지 세 경로).

플레이어 참조에 붙은 별칭 인스턴스는 543~544개였다(수정 모드 로그의 `callbacks=`). 자연 상태에서도 중계 하나가 별칭 잠금을 쥔 채 수백 번 콜백을 부른다는 뜻이다.

## 요약

| 모드 | 시행 | 두 스레드가 만남 | 교착 | 이벤트 전달 | 근거 |
|---|---|---|---|---|---|
| 수정 (`EnableFix=true`) | 20 (+ 예비 1) | 21/21 | 0/21 | 21/21, 매번 정확히 1건 | [`results/fixed/`](../results/fixed/) 시행 표와 플러그인 로그 |
| 바닐라, 첫 장치 (`EnableFix=false`) | 4회 실행 × 1 | 4/4 | 4/4 | 0/4 | [`results/vanilla/`](../results/vanilla/) 플러그인 로그의 `DEADLOCK suspected`, `dumps.txt`의 잠금 워드와 스택 |
| 바닐라, vtable 장치 (`EnableFix=false`) | 3회 실행 × 1 | 3/3 | 3/3 | 0/3 | [`results/vanilla-vtable/`](../results/vanilla-vtable/) 플러그인 로그, SkyrimDiag 분석기 3/3 `engine_lock_deadlock`/`confirmed_cycle` |
| 수정, vtable 장치 빌드 (`EnableFix=true`) | 10 | 10/10 | 0/10 | 10/10, 매번 정확히 1건 | [`results/fixed-vtable/`](../results/fixed-vtable/) 시행 표와 플러그인 로그 |
| 나머지 세 경로, 바닐라 (`EnableFix=false`) | 시전·해제·패키지 각 1회 실행 × 1 | 3/3 | 3/3 | 해당 없음 | [`results/paths-vanilla/`](../results/paths-vanilla/) 로그 줄과 덤프의 B·A 스택 |
| 나머지 세 경로, 수정 (`EnableFix=true`) | 30 (종류별 10) + 이벤트 중계 5 | 35/35 | 0/35 | 시전 10/10 시작 1건, 해제 10/10 종료 1건, 패키지 10/10 시험 패키지, 중계 5/5 | [`results/paths-fixed/`](../results/paths-fixed/) 시행 표 |
| `e3e7f9f` 재시험, 바닐라 (`EnableFix=false`) | 이벤트 중계 3회 실행 + 해제·시전·패키지 각 1회 실행, 실행마다 1 | 6/6 | 6/6 | 0/3(중계) | [`results/rerun-e3e7f9f/`](../results/rerun-e3e7f9f/) 플러그인 로그 |
| `e3e7f9f` 재시험, 수정 (`EnableFix=true`) | 이벤트 중계 20 + 세 경로 30 | 50/50 | 0/50 | 중계 20/20 매번 정확히 1건, 시전 10/10 시작 1건, 해제 10/10 종료 1건, 패키지 10/10 시험 패키지 | [`results/rerun-e3e7f9f/`](../results/rerun-e3e7f9f/) 시행 표와 플러그인 로그 |

첫 장치는 바닐라 모드에서 12050+0x86과 12720+0x30의 호출을 바꿨다. vtable 장치는 엔진 코드를 바꾸지 않고 `EventRelayFunctor` vtable의 슬롯 하나만 바꾼다([design.md](design.md) 5절). 덤프 분석기가 교착을 판정하게 하려고 바꿨다.

판정마다 측정과 추론을 나눠 적는다. 원자료와 열의 뜻은 [results/README.md](../results/README.md)에 있다.

## 수정 모드 (측정)

- 시행 21회(예비 1 + 본 시행 20) 모두 B가 별칭 배열 읽기 잠금을 쥔 동안 A가 12046에 들어갔다(`A enters ID 12046 (B is holding)`, `B resumes … (A entered)`).
- A는 매번 300~303ms 막혔다(300ms 3회, 301ms 9회, 302ms 5회, 303ms 4회). B가 붙잡는 시간(`AfterEnterHoldMs=300`)과 같다. A가 실제로 B의 L2 읽기에 막혔다가 B가 L2를 푼 직후 진행했다는 뜻이다.
- B의 중계는 매번 돌아왔고(`B relay returned after 300~305 ms`), 콜백은 543~544번 불렸다.
- `ALDF_EventCount`는 1에서 21로 시행마다 정확히 1씩 늘었다. 시전부터 별칭 스크립트 반영까지 368~668ms.
- 게임은 계속 응답했다(devbench `inspect state` 200).

## 바닐라 모드, 첫 장치 (측정)

| 실행 | B 스레드 | A 스레드 | 로그 | Hang 덤프 | L1(플레이어 ExtraDataList 잠금) | A가 기다린 잠금 |
|---|---|---|---|---|---|---|
| 1 | 47704 | 54820 | B·A 모두 5초 넘게 미반환 | `SkyrimDiag_Hang_20261211_001830_772.dmp` | `0x1F1C5EC8188` = `{54820, 0x80000001}` | `0x1E76DB43AE8` = 배열 `0x1E76DB43AC0`+0x28 |
| 2 | 50688 | 55728 | 같음 | `SkyrimDiag_Hang_20261211_002302_161.dmp` | `0x17A248C8188` = `{55728, 0x80000001}` | `0x17564EEEEE8` = 배열 `0x17564EEEEC0`+0x28 |
| 3 | 55568 | 47504 | 같음 | `SkyrimDiag_Hang_20261211_002734_797.dmp` | `0x1F49C668188` = `{47504, 0x80000001}` | `0x1ED74012948` = 배열 `0x1ED74012920`+0x28 |
| 4 (SkyrimDiag PR #458 헬퍼) | 38148 | 33876 | 같음 | `SkyrimDiag_Hang_20261211_003431_861.dmp` | `0x2CA9B3E0188` = `{33876, 0x80000001}` | `0x2C37681ADF8` = 배열 `0x2C37681ADD0`+0x28, 잠금 워드 `{0, 0x00000001}` |

네 실행 모두 두 스레드의 엔진 프레임이 12-10 덤프와 같다.

- B: `LockForRead` ← `GetExtraData`(12329) ← `GetUniqueIDs`(12030) ← `HandlePolicy::Func4`(53508) ← 54087 ← `MagicEffectApplyArguments` ← VM ← `EventRelayFunctor::Func1`(54030) ← **12720+0x6A** ← (시험 장치 통과 프레임) ← **12050+0x8B** ← `RelayEvent`(54033) ← `TESMagicEffectApplyEvent` 싱크 ← `MagicCaster`.
- A: `LockForWrite` ← **12718+0xDF** ← **12046+0xE8** ← 시험 스레드.

L1의 쓰기 소유자가 A이고 A가 B가 쥔 별칭 배열의 잠금을 기다린다(덤프 측정). 실행 1~3의 덤프에는 별칭 배열 메모리가 없다. 설치된 SkyrimDiag가 v0.2.83-rc8이라 힙 잠금을 캡처하지 않기 때문이다(추론). 그래서 B가 배열 읽기 잠금을 쥐었다는 것은 B가 12720 프레임 안에 있다는 점과 플러그인 로그(`B holds the player's alias array read lock (array …)`)로만 안다. 실행 4는 SkyrimDiag 세션이 PR #458 헬퍼로 바꿔 돌렸다. 이 덤프에는 배열 잠금 워드가 들어 있고 값은 `{writer 0, 읽기 1}`이다. 그래서 덤프만으로 고리가 닫힌다(측정).

SkyrimDiag 분석기(PR #458 워크트리 `build-win/bin`, 2026-12-10 23:25 빌드, `analyzer_build 9879459dde310bf5`)는 네 덤프 모두 `freeze_ambiguous`, 버킷 `HANG1-e7bdbe23b78d5ed4`로 판정했다. 실행 4도 같다. 분석기는 12720의 코드 해시와 +0x30 호출 대상(EXE의 `LockForRead`)이 맞을 때만 그 프레임을 L2 읽기 보유로 본다. 첫 장치는 바로 그 호출을 바꿔 두었다. 판정 근거는 분석기 결론이 아니라 위 스택과 잠금 워드다. 원인 추정은 아래 vtable 장치로 확인했다. 같은 분석기 파일이 코드를 바꾸지 않은 장치의 덤프 3개는 모두 `confirmed_cycle`로 판정했다.

## 바닐라 모드, vtable 장치 (측정)

장치는 12050·12720의 코드를 바꾸지 않는다. 12720이 L2 읽기를 쥔 채 별칭마다 부르는 `EventRelayFunctor` vtable(ID 217029)의 슬롯 1(원래 54030)만 플러그인 함수로 바꾼다. 실행마다 설치 로그에 `engine code unchanged; EventRelayFunctor vtable (ID 217029) slot 1 (ID 54030) wrapped, unwind info found`가 남았다. SkyrimDiag 헬퍼는 PR #458 시험판(`Tullius_ctd_loger_pr458-test`)으로 바꿔 돌렸고, 끝난 뒤 프로필을 시험 전 백업으로 되돌렸다.

| 실행 | B 스레드 | A 스레드 | Hang 덤프 | L2(배열+0x28, B가 읽기 보유) | L1(A가 쓰기 보유) | 분석기 판정 |
|---|---|---|---|---|---|---|
| 1 | 18036 | 51800 | `SkyrimDiag_Hang_20261211_011515_112.dmp` | `0x218d132a6d8` = 배열 `0x218d132a6b0`+0x28 | `0x219da7a8188` | `engine_lock_deadlock`, `confirmed_cycle` |
| 2 | 53084 | 16800 | `SkyrimDiag_Hang_20261211_012209_357.dmp` | `0x1b8db823398` = 배열 `0x1b8db823370`+0x28 | `0x1c66c0c8188` | 같음 |
| 3 | 44548 | 25736 | `SkyrimDiag_Hang_20261211_012735_931.dmp` | `0x1f95e2625e8` = 배열 `0x1f95e2625c0`+0x28 | `0x203b0580188` | 같음 |

- 분석기는 위와 같은 23:25 빌드 파일이다. 세 덤프 모두 버킷이 `HANG1-c401d8d73e55bcae`다. SkyrimDiag 세션 기록에 따르면 12-04·12-10 자연 교착 덤프의 새 분석기 버킷과 같다. 고리의 근거는 B의 L2 읽기 보유가 `read_scope`(보유 프레임 `SkyrimSE.exe+0x18234a` = 12720+0x6A), A의 L1 쓰기 보유가 잠금 워드(`lock_word`, 소유자 A)다. 분석기가 본 L2 주소는 플러그인 로그의 배열 주소 + 0x28과 매번 같았다.
- 실행마다 구경꾼이 하나 있었다. `OSLAroused.dll` 스레드가 L1 읽기를 기다렸고, 분석기는 이 스레드를 고리 밖으로 분류했다. 12-04·12-10 덤프의 구경꾼과 같은 모드다.
- 플러그인 로그(측정): B는 세 번 모두 303~305ms 붙잡은 뒤 진행했다. 5.0~5.1초 뒤 감시 스레드가 B와 A 모두 `DEADLOCK suspected`를 남겼다.
- B 스택의 엔진 프레임은 첫 장치 때와 같다. 플러그인 프레임의 자리만 다르다. 첫 장치에서는 12720과 12050 사이였고, 이번에는 54030과 12720+0x6A 사이(`AliasLockDeadlockFix.dll+0x1dbf2`)다. 분석기는 이 프레임을 지나 12720 프레임의 레지스터까지 믿었다. 덤프에는 플러그인 DLL의 `.pdata` 전체와 헤더가 들어 있었다.
- 세 번 모두 B는 붙잡은 첫 호출이 아니라 같은 중계의 뒤쪽 호출 안에서 L1을 기다렸다(`+0x1dbf2`는 감싸개가 같은 functor의 다음 호출을 넘기는 자리다). 첫 별칭의 콜백은 L1 없이 돌아왔다는 뜻이다(측정). 이유는 그 별칭에 이벤트를 받을 스크립트가 없어 인자 포장을 건너뛰었기 때문으로 본다(추론). 그래서 감싸개는 붙잡을 때 12720이 방문할 항목 수를 세고, 마지막 콜백이 끝나야 B가 돌아왔다고 기록한다. 첫 콜백 반환으로 기록하면 B의 교착을 놓친다.

## 수정 모드 회귀, vtable 장치 빌드 (측정)

같은 시험 DLL을 `EnableFix=true`로 바꿔 10회 시행했다. 수정 모드에서는 vtable을 바꾸지 않는다.

- 10/10 통과, 교착 0. 매번 두 스레드가 만났다.
- A는 300~303ms 막혔다가 진행했다. B의 중계는 303~306ms 뒤 돌아왔고 콜백은 매번 543번이었다.
- `ALDF_EventCount`는 0에서 10으로 시행마다 정확히 1씩 늘었다. 시전부터 반영까지 378~687ms. 게임은 계속 응답했다.

## 나머지 세 경로 (측정, 2026-12-11 01:55~02:13)

design.md 3절의 시전(38753)·해제(38754)·패키지(12057 → 12721) 경로를 5절 "나머지 세 경로 시험"대로 돌렸다. 시험 플러그인에 능력(`ALDF_PathAbility`, 스크립트 효과 `ALDF_PathEffect`)과 한 번만 실행 패키지(`ALDF_PathPackage`, PKDT 플래그 0x400을 ESP 바이트에서 확인)를 더해 프로브 별칭에 붙였다. SkyrimDiag 헬퍼는 rc8 그대로다.

### 바닐라 모드: 세 경로 모두 교착

| 경로 | B 스레드 | A 스레드 | Hang 덤프 | B가 L1 읽기를 기다린 자리 |
|---|---|---|---|---|
| 해제 | 55660 | 33876 | `SkyrimDiag_Hang_20261211_015859_267.dmp` | `DispelAliasSpellVisitor`(38848) → `MagicTarget::Dispel`(34505) → `ActiveEffect::Update`(34092) → `SendActiveEffectApplyRemoveEvent`(34129) → 싱크 53960 → VM 104800 → 104804 → `ActiveMagicEffectEventArguments`(54233) → 54079 → `HandlePolicy::Func4` → `GetUniqueIDs` → `GetExtraData` |
| 시전 | 39972 | 25804 | `SkyrimDiag_Hang_20261211_020312_466.dmp` | `CastAliasSpellVisitor`(38846) → `PermanentMagicFunctor`(34464) → `MagicCaster::FindTargets`(34410) → `MagicTarget` 38786+0x40 → `Actor::GetGhost`(37275) |
| 패키지 | 52932 | 10376 | `SkyrimDiag_Hang_20261211_020703_271.dmp` | 12721+0x8B → 29619+0x8B → 11737+0x30 |

- 세 덤프 모두 B는 L2를 쥔 프레임(12720+0x6A, 패키지는 12721) 안에서 `LockForRead`를 기다렸다. A는 `12046+0xE8 → 12718+0xDF`에서 `LockForWrite`(L2)를 기다렸다. 실행마다 B는 302~305ms 붙잡은 뒤 진행했고, 약 5초 뒤 감시 스레드가 B·A 모두 `DEADLOCK suspected`를 남겼으며, devbench 메인 스레드 도구도 응답하지 않았다.
- 해제·패키지의 고리는 정적 분석에서 예측한 그대로다. 시전은 예측보다 앞에서 L1을 잡았다. 적용 이벤트 중계(19655)에 닿기 전에 `MagicTarget`이 대상의 고스트 여부를 확인하면서 잡는다. 새로 적용되는 별칭 주문이 있으면 스크립트 유무와 무관하게 L1을 잡는다는 뜻이다.
- rc8 헬퍼라 덤프에 별칭 배열 잠금 워드가 없다. B의 L2 보유는 B가 12720·12721 프레임 안에 있다는 점과 로그(`holds at …`)로만 안다. 덤프를 SkyrimDiag 분석기로 돌리지 않았다.

### 수정 모드: 30회 교착 0

| 경로 | 시행 | 교착 | A가 12046 안에 있던 시간 | 결과 |
|---|---|---|---|---|
| 해제 | 10 | 0 | 0ms | 매번 능력이 있다가 없어졌고 `OnEffectFinish` 1건 |
| 시전 | 10 | 0 | 0ms | 매번 능력이 없다가 생겼고 `OnEffectStart` 1건 |
| 패키지 | 10 | 0 | 301~303ms | 매번 `ALDF_PathPackage`(FEFE280B) 반환 |
| 이벤트 중계(기존 `run_trials.py`) | 5 | 0 | | 매번 `ALDF_EventCount` 1 증가 |

- 설치 로그에 네 지점 `Patched ID …` 줄이 모두 남았다. 실제 게임 메모리에서 바이트 검증이 통과했다는 뜻이다.
- 해제·시전에서 A가 막히지 않은 것은 멈춤 지점이 visitor 호출이고, 수정은 visitor를 L2 없이 부르기 때문이다. 패키지는 L2를 쥔 직후 멈추므로 A가 그동안(300ms) 막혔다가 B가 복사를 끝내고 L2를 풀자 진행했다.
- 매번 두 스레드가 만났고(`met`), A의 추가·제거와 B의 엔진 호출이 모두 돌아왔으며, 게임은 계속 응답했다.

## 공개 커밋 `e3e7f9f`로 다시 돌린 시험 (측정, 2026-12-11 08:36~09:21)

위 시험은 `e3e7f9f` 이전의 시험 장치로 돌렸다. `e3e7f9f`에서 검수를 반영하며 시험 장치가 바뀌어서 같은 시험을 다시 돌렸다. 시험용 DLL은 그 커밋의 깨끗한 작업 트리에서 `build.cmd test`로 만들었고, 세이브는 `TN_autotest_base`다. SkyrimDiag 헬퍼는 설치판 rc8이다.

- 바닐라: 실행 6회가 모두 교착했다. 이벤트 중계 3회, 해제·시전·패키지 각 1회다. 매번 B가 302~303ms 붙잡은 뒤 진행했고, B의 붙잡음이 끝나고 5.0~5.1초 뒤 감시 스레드가 B·A 모두 `DEADLOCK suspected`를 남겼다. devbench 메인 스레드 도구도 응답하지 않았고, 실행마다 Hang 덤프가 하나 생겼다.
- 수정: 설치 로그에 네 지점 `Patched ID …` 줄이 모두 남았다. 한 실행에서 이벤트 중계 20회와 세 경로 30회를 이어 돌렸고, 50회 모두 통과했으며 교착은 0이었다.
  - 이벤트 중계: A는 300~304ms 막혔다(300ms 2회, 301ms 11회, 302ms 5회, 303ms 1회, 304ms 1회). B의 중계는 303~307ms 뒤 돌아왔고 콜백은 매번 543번이었다. `ALDF_EventCount`는 0에서 20으로 시행마다 정확히 1씩 늘었다. 시전부터 반영까지 364~669ms.
  - 세 경로: A가 12046 안에 있던 시간은 해제·시전 0ms, 패키지 301~303ms다. 해제는 매번 능력이 없어지고 `OnEffectFinish` 1건, 시전은 능력이 생기고 `OnEffectStart` 1건, 패키지는 매번 `ALDF_PathPackage`(FEFE280B)를 반환했다.
  - 새 Hang 덤프는 생기지 않았다.
- SkyrimDiag 분석기(`vanilla-vtable/`과 같은 파일): 바닐라 덤프 6개 중 5개는 `freeze_ambiguous`, 해제 덤프는 `freeze_candidate`(메인 스레드가 플러그인 대기)였다. `confirmed_cycle`은 없었다. `vanilla-vtable/`의 덤프 3개는 같은 분석기와 같은 vtable 장치로 `confirmed_cycle`이었다. 다른 점은 덤프를 쓴 헬퍼다(그때는 PR #458 시험판, 이번에는 rc8). 그래서 판정 차이는 헬퍼가 덤프에 담는 메모리 차이 때문으로 본다(추론, 덤프 내용으로 확인하지 않음). 이번 교착 판정은 플러그인 로그와 메인 스레드 무응답을 근거로 했다.

## 배포판 확인 (측정)

배포용 DLL(`build.cmd`, 시험 장치 없음)과 `EnableFix=true`로 같은 세이브를 불러왔다.

- 첫 수정(12050만): SKSE가 정상 로드했다(`loaded correctly`). 플러그인 로그는 `Runtime 1.6.1170.0`, `EnableFix=true`, `Patched ID 12050+0x86 …` 세 줄을 남겼다. 불러온 뒤 30초 동안 1,604프레임(약 53fps)이 진행됐다. Papyrus로 주문을 시전해도 정상이었다. 시험 플러그인 없이 돌렸다.
- 네 지점 수정(02:13): 플러그인 로그에 `Patched ID 12050+0x86`, `38753+0x13D`, `38754+0x154`, `12057+0x23` 네 줄이 남았다([`results/paths-fixed/release-plugin.log`](../results/paths-fixed/release-plugin.log)). 불러온 뒤 30초 동안 1,614프레임(약 54fps)이 진행됐다. 시험 플러그인은 켜 둔 채였다.
- 배포 DLL 파일에는 시험 장치 문자열(`[test`, `test-path`, `DEADLOCK suspected`, `PathArm`)과 빌드 PC 경로가 없다.

## 이 시험이 증명하지 않는 것

- A쪽은 자연 경로(IO 작업 스레드의 퀘스트 별칭 채우기)가 아니라 시험 스레드가 12046을 직접 불렀다. 퀘스트 시작과 주문 시전은 둘 다 메인 스레드의 프레임에서 출발해, 한쪽을 붙잡으면 다른 쪽이 출발하지 못했다(design.md 5절). 고리의 모양과 잠금 함수는 덤프와 같지만, 자연 경로에서 수정이 듣는다는 것은 추론이다. 근거는 수정이 B쪽(12050의 12720 호출)만 바꿔 L2 → L1 순서를 없애고, A쪽이 어떤 경로로 12046·12047에 들어오든 그 순서와 무관하다는 점이다.
- 나머지 세 경로의 B도 자연 경로(3D 로드, 비활성화·이동, AI 패키지 평가)가 아니라 시험 스레드가 38753·38754·12057을 플레이어에 대해 직접 부른 것이다. 패치한 지점은 그 함수 안에 있으므로 실제 지점을 지난다. 다만 자연 경로에서 같은 겹침이 일어나는 빈도는 재지 않았다.
- 12722~12725(별칭 덮어쓰기 패키지 목록)와 12728(세이브 로드)의 같은 종류 순서는 이 수정이 다루지 않는다(design.md 6절).

## 시험 중 생긴 덤프

- `SkyrimDiag_Hang_20261211_000648_483.dmp`, `SkyrimDiag_Hang_20261211_000727_200.dmp`: 재현 장치를 다듬던 중 B 또는 A를 15초 붙잡아 메인 스레드가 10초 넘게 멈춘 것이다. 교착이 아니다(플러그인 로그에서 두 스레드 모두 15초 뒤 진행). 재발 통계에서 빼야 한다.
- 바닐라 실행 1~4의 덤프는 의도한 교착이다.
- vtable 장치 바닐라 실행 1~3의 덤프(`SkyrimDiag_Hang_20261211_011515_112.dmp`, `…_012209_357.dmp`, `…_012735_931.dmp`)도 의도한 교착이다. 재발 통계에서 빼야 한다.
- 나머지 세 경로 바닐라 실행의 덤프(`SkyrimDiag_Hang_20261211_015859_267.dmp`, `…_020312_466.dmp`, `…_020703_271.dmp`)도 의도한 교착이다. 재발 통계에서 빼야 한다.
- `e3e7f9f` 재시험 바닐라 실행의 덤프(`SkyrimDiag_Hang_20261211_083919_713.dmp`, `…_084752_978.dmp`, `…_085335_677.dmp`, `…_085737_818.dmp`, `…_090144_658.dmp`, `…_090539_330.dmp`)도 의도한 교착이다. 재발 통계에서 빼야 한다.

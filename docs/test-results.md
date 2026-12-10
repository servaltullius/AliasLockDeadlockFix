# 게임 안 유도 경합 시험 결과 (2026-12-11)

환경: Skyrim AE 1.6.1170, MO2 프로필 `TKL - MUNG ADDON - SPS Test`(플러그인 4,262개 활성), 세이브 `TN_autotest_base`(리버우드), 시험용 DLL(`build.cmd test`)과 `AliasLockDeadlockFixTest.esp`. 시험 방법은 [design.md](design.md) 5절, 실행기는 `tests/ingame/run_trials.py`.

플레이어 참조에 붙은 별칭 인스턴스는 543~544개였다(수정 모드 로그의 `callbacks=`). 자연 상태에서도 중계 하나가 별칭 잠금을 쥔 채 수백 번 콜백을 부른다는 뜻이다.

## 요약

| 모드 | 시행 | 두 스레드가 만남 | 교착 | 이벤트 전달 | 근거 |
|---|---|---|---|---|---|
| 수정 (`EnableFix=true`) | 20 (+ 예비 1) | 21/21 | 0/21 | 21/21, 매번 정확히 1건 | [`results/fixed/`](../results/fixed/) 시행 표와 플러그인 로그 |
| 바닐라 (`EnableFix=false`) | 4회 실행 × 1 | 4/4 | 4/4 | 0/4 | [`results/vanilla/`](../results/vanilla/) 플러그인 로그의 `DEADLOCK suspected`, `dumps.txt`의 잠금 워드와 스택 |

판정마다 측정과 추론을 나눠 적는다. 원자료와 열의 뜻은 [results/README.md](../results/README.md)에 있다.

## 수정 모드 (측정)

- 시행 21회(예비 1 + 본 시행 20) 모두 B가 별칭 배열 읽기 잠금을 쥔 동안 A가 12046에 들어갔다(`A enters ID 12046 (B is holding)`, `B resumes … (A entered)`).
- A는 매번 300~303ms 막혔다(300ms 3회, 301ms 9회, 302ms 5회, 303ms 4회). B가 붙잡는 시간(`AfterEnterHoldMs=300`)과 같다. A가 실제로 B의 L2 읽기에 막혔다가 B가 L2를 푼 직후 진행했다는 뜻이다.
- B의 중계는 매번 돌아왔고(`B relay returned after 300~305 ms`), 콜백은 543~544번 불렸다.
- `ALDF_EventCount`는 1에서 21로 시행마다 정확히 1씩 늘었다. 시전부터 별칭 스크립트 반영까지 368~668ms.
- 게임은 계속 응답했다(devbench `inspect state` 200).

## 바닐라 모드 (측정)

| 실행 | B 스레드 | A 스레드 | 로그 | Hang 덤프 | L1(플레이어 ExtraDataList 잠금) | A가 기다린 잠금 |
|---|---|---|---|---|---|---|
| 1 | 47704 | 54820 | B·A 모두 5초 넘게 미반환 | `SkyrimDiag_Hang_20261211_001830_772.dmp` | `0x1F1C5EC8188` = `{54820, 0x80000001}` | `0x1E76DB43AE8` = 배열 `0x1E76DB43AC0`+0x28 |
| 2 | 50688 | 55728 | 같음 | `SkyrimDiag_Hang_20261211_002302_161.dmp` | `0x17A248C8188` = `{55728, 0x80000001}` | `0x17564EEEEE8` = 배열 `0x17564EEEEC0`+0x28 |
| 3 | 55568 | 47504 | 같음 | `SkyrimDiag_Hang_20261211_002734_797.dmp` | `0x1F49C668188` = `{47504, 0x80000001}` | `0x1ED74012948` = 배열 `0x1ED74012920`+0x28 |
| 4 (SkyrimDiag PR #458 헬퍼) | 38148 | 33876 | 같음 | `SkyrimDiag_Hang_20261211_003431_861.dmp` | `0x2CA9B3E0188` = `{33876, 0x80000001}` | `0x2C37681ADF8` = 배열 `0x2C37681ADD0`+0x28, 잠금 워드 `{0, 0x00000001}` |

세 실행 모두 두 스레드의 엔진 프레임이 12-10 덤프와 같다.

- B: `LockForRead` ← `GetExtraData`(12329) ← `GetUniqueIDs`(12030) ← `HandlePolicy::Func4`(53508) ← 54087 ← `MagicEffectApplyArguments` ← VM ← `EventRelayFunctor::Func1`(54030) ← **12720+0x6A** ← (시험 장치 통과 프레임) ← **12050+0x8B** ← `RelayEvent`(54033) ← `TESMagicEffectApplyEvent` 싱크 ← `MagicCaster`.
- A: `LockForWrite` ← **12718+0xDF** ← **12046+0xE8** ← 시험 스레드.

L1의 쓰기 소유자가 A이고 A가 B가 쥔 별칭 배열의 잠금을 기다린다(덤프 측정). 실행 1~3의 덤프에는 별칭 배열 메모리가 없다. 설치된 SkyrimDiag가 v0.2.83-rc8이라 힙 잠금을 캡처하지 않기 때문이다(추론). 그래서 B가 배열 읽기 잠금을 쥐었다는 것은 B가 12720 프레임 안에 있다는 점과 플러그인 로그(`B holds the player's alias array read lock (array …)`)로만 안다. 실행 4는 SkyrimDiag 세션이 PR #458 헬퍼로 바꿔 돌렸다. 이 덤프에는 배열 잠금 워드가 들어 있고 값은 `{writer 0, 읽기 1}`이다. 그래서 덤프만으로 고리가 닫힌다(측정).

SkyrimDiag 분석기(PR #458 워크트리, 2026-12-10 21:03 빌드)는 네 덤프 모두 `freeze_ambiguous`, 버킷 `HANG1-e7bdbe23b78d5ed4`로 판정했다. 실행 4도 같다. 바닐라 모드 시험 장치가 12720+0x30의 `LockForRead` 호출을 플러그인 함수 호출로 바꿔 둔 탓으로 본다. 분석기의 12720 바이트 해시가 맞지 않았을 것이다(추론, SkyrimDiag 세션에 전달). 판정 근거는 분석기 결론이 아니라 위 스택과 잠금 워드다.

## 배포판 확인 (측정)

배포용 DLL(`build.cmd`, 시험 장치 없음)과 `EnableFix=true`, 시험 플러그인 없이 같은 세이브를 불러왔다.

- SKSE가 정상 로드했다(`loaded correctly`). 플러그인 로그는 `My Games\Skyrim Special Edition\SKSE\AliasLockDeadlockFix.log`에 `Runtime 1.6.1170.0`, `EnableFix=true`, `Patched ID 12050+0x86 …` 세 줄을 남겼다. 바이트 검증이 통과했다는 뜻이다.
- 불러온 뒤 30초 동안 1,604프레임(약 53fps)이 진행됐다. Papyrus로 주문을 시전해도 정상이었다.
- 배포 DLL 파일에는 시험 장치 문자열(`[test]`, `DEADLOCK suspected`)과 빌드 PC 경로가 없다.

## 이 시험이 증명하지 않는 것

- A쪽은 자연 경로(IO 작업 스레드의 퀘스트 별칭 채우기)가 아니라 시험 스레드가 12046을 직접 불렀다. 퀘스트 시작과 주문 시전은 둘 다 메인 스레드의 프레임에서 출발해, 한쪽을 붙잡으면 다른 쪽이 출발하지 못했다(design.md 5절). 고리의 모양과 잠금 함수는 덤프와 같지만, 자연 경로에서 수정이 듣는다는 것은 추론이다. 근거는 수정이 B쪽(12050의 12720 호출)만 바꿔 L2 → L1 순서를 없애고, A쪽이 어떤 경로로 12046·12047에 들어오든 그 순서와 무관하다는 점이다.
- 38753·38754(별칭 주문 시전·해제)와 12721(별칭 AI 패키지 검사)의 같은 종류 순서 역전은 이 수정이 다루지 않는다.

## 시험 중 생긴 덤프

- `SkyrimDiag_Hang_20261211_000648_483.dmp`, `SkyrimDiag_Hang_20261211_000727_200.dmp`: 재현 장치를 다듬던 중 B 또는 A를 15초 붙잡아 메인 스레드가 10초 넘게 멈춘 것이다. 교착이 아니다(플러그인 로그에서 두 스레드 모두 15초 뒤 진행). 재발 통계에서 빼야 한다.
- 바닐라 실행 1~4의 덤프는 의도한 교착이다.

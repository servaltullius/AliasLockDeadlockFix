# 게임 안 시험 원자료 (2026-12-10~11)

요약과 해석은 [../docs/test-results.md](../docs/test-results.md)에 있다. 여기에는 그 근거가 된 원자료만 둔다. 시각은 시험 PC의 현지 시각이다.

## fixed/ — 수정 모드 (`EnableFix=true`, 시험용 DLL)

- `trial-warmup.tsv`: 최종 실행기로 처음 돌린 1회(00:13:30).
- `trials-20.tsv`: 이어서 돌린 20회(00:13:39~00:14:23). `tests/ingame/run_trials.py --trials 20`의 출력이다.
- `plugin.log`: 이 21회가 끝난 직후 복사한 플러그인 로그 전체. 시행마다 `B holds …`, `A enters ID 12046 (B is holding)`, `B resumes … (A entered)`, `A fill returned after N ms`, `A removed …`, `B relay returned … (callbacks=N)`가 있다.

열의 뜻(`run_trials.py`):

| 열 | 뜻 |
|---|---|
| `met` | 로그에서 A가 B의 보유 중에 들어갔고 B가 A 진입 뒤에 진행했음 |
| `b_returned`, `a_returned`, `a_removed` | B의 중계, A의 12046 호출, A의 12047 제거가 끝났음 |
| `deadlock_logged` | 감시 스레드가 `DEADLOCK suspected`를 남겼음 |
| `count_before`, `count_after`, `event_delivered` | `ALDF_EventCount` 전역 변수, 시행 뒤 정확히 1 늘었는지 |
| `main_thread_ok`, `hung` | devbench 메인 스레드 도구가 응답했는지 |
| `ok` | 수정 모드: 멈추지 않았고, 만났고, 모두 반환했고, 이벤트가 1건 전달됨. 바닐라 모드: 만났고 멈춤 |

## vanilla/ — 바닐라 모드 (`EnableFix=false`, 시험용 DLL)

- `trials.tsv`: 실행 1~4의 시행(실행마다 1회, 매번 게임 재시작).
- `run1.plugin.log` ~ `run4.plugin.log`: 각 실행의 플러그인 로그(멈춘 뒤 강제 종료 전에 복사).
- `dumps.txt`: 각 실행의 SkyrimDiag Hang 덤프에서 뽑은 잠금 대기와 스택. 잠금 워드는 `{writerThread u32, lock u32}`이고, 리틀엔디언 8바이트로 적혀 있다(예: `24d6000001000080` = writer 0xD624 = 54820, lock 0x80000001). 실행 4는 SkyrimDiag PR #458 헬퍼로 찍어 별칭 배열 잠금 워드도 들어 있다(`[0000000001000000]` = writer 0, 읽기 1). 덤프 파일은 크기 때문에 저장소에 넣지 않았다. 원본은 MO2 `overwrite\SKSE\Plugins\Tullius Ctd Logs\`에 있다.

## vanilla-vtable/ — 바닐라 모드, vtable 장치 (`EnableFix=false`, 2026-12-11 01:11~01:29)

엔진 코드를 바꾸지 않고 `EventRelayFunctor` vtable 슬롯 1만 바꾼 시험용 DLL로 돌렸다. SkyrimDiag 헬퍼는 PR #458 시험판이다.

- `trials.tsv`: 실행 1~3의 시행(실행마다 1회, 매번 게임 재시작).
- `run1.plugin.log` ~ `run3.plugin.log`: 각 실행의 플러그인 로그(멈춘 뒤 강제 종료 전에 복사).
- `analyzer.txt`: 각 덤프를 SkyrimDiag 분석기 CLI(PR #458 워크트리 `build-win/bin`)로 분석한 결과. 판정(`state_id`, `kind`), 버킷, 고리의 잠금·근거, 고리에 든 스레드와 구경꾼의 스택(모듈+RVA)이 들어 있다. 덤프 파일은 저장소에 넣지 않았다.

## fixed-vtable/ — 수정 모드 회귀 (`EnableFix=true`, 같은 시험용 DLL, 01:32)

- `trials-10.tsv`: 10회 시행. `plugin.log`: 그 실행의 플러그인 로그 전체.

## paths-vanilla/ — 나머지 세 경로, 바닐라 모드 (`EnableFix=false`, 2026-12-11 01:55~02:08)

시전(38753)·해제(38754)·패키지(12057 → 12721) 경로를 `tests/ingame/run_path_trials.py`로 한 실행에 한 번씩 돌렸다(design.md 5절 "나머지 세 경로 시험").

- `trials.tsv`: 세 실행의 시행.
- `log-and-dumps.txt`: 각 시행의 `[test-path]` 로그 줄과 Hang 덤프에서 푼 B·A 스택. 플러그인 로그 파일은 다음 실행이 덮어써서 남지 않았고, 로그 줄은 시행 직후 옮겨 둔 것이다.

## paths-fixed/ — 나머지 세 경로, 수정 모드 (`EnableFix=true`, 02:08~02:13)

- `trials-30.tsv`: 해제·시전·패키지 10라운드, 30회.
- `relay-regression-5.tsv`: 같은 실행에서 기존 이벤트 중계 시험(`run_trials.py`) 5회.
- `release-plugin.log`: 이어서 배포용 DLL로 띄운 실행의 플러그인 로그(네 지점 패치).

열의 뜻(`run_path_trials.py`): `met`·`a_returned`·`a_removed`·`deadlock_logged`·`main_thread_ok`·`hung`은 위와 같다. `b_returned`는 B가 부른 엔진 함수가 돌아왔음, `a_blocked_ms`는 A의 12046 호출 시간, `effect_before`/`effect_after`는 플레이어가 `ALDF_PathEffect`를 가졌는지, `start_delta`/`finish_delta`는 `OnEffectStart`/`OnEffectFinish` 수, `package`는 패키지 검색 결과다. `ok`는 수정 모드에서 멈추지 않았고, 만났고, 모두 반환했고, 종류별 결과(시전: 능력이 생기고 시작 1건, 해제: 능력이 없어지고 종료 1건, 패키지: `ALDF_PathPackage` 반환)가 맞음을 뜻한다.

## rerun-e3e7f9f/ — 공개 커밋 `e3e7f9f`의 시험 빌드로 다시 돌린 시험 (2026-12-11 08:36~09:21)

`e3e7f9f`에서 시험 장치가 바뀐 뒤 위 시험을 다시 돌렸다. 시험용 DLL은 그 커밋의 깨끗한 작업 트리에서 `build.cmd test`로 만들었다. SkyrimDiag 헬퍼는 설치판 rc8이다.

- `vanilla-relay.tsv`, `vanilla-relay-run1~3.plugin.log`: 바닐라 모드 이벤트 중계(vtable 장치). 실행마다 1회 시행했고 매번 게임을 다시 띄웠다.
- `vanilla-paths.tsv`, `vanilla-dispel-run1.plugin.log`, `vanilla-cast-run1.plugin.log`, `vanilla-package-run1.plugin.log`: 바닐라 모드 나머지 세 경로. 실행마다 1회 시행했다.
- `fixed-relay-20.tsv`, `fixed-paths-30.tsv`, `fixed.plugin.log`: 수정 모드 한 실행에서 이벤트 중계 20회를 돌리고 이어서 해제·시전·패키지 10라운드 30회를 돌렸다. 플러그인 로그는 실행 전체다.
- `analyzer.txt`: 바닐라 덤프 6개를 SkyrimDiag 분석기 CLI로 돌린 판정. 덤프 파일은 저장소에 넣지 않았다.

`fixed-paths-30.tsv`의 `ms_to_b_return`은 실행기가 무장 호출이 돌아온 뒤부터 잰 값이다. 무장 호출이 늦게 돌아오면 작게 나온다(패키지 시행 6·18의 8ms). B가 실제로 엔진 함수에서 돌아오기까지 걸린 시간은 플러그인 로그의 `returned after`에 있다(그 두 시행은 305ms, 302ms).

## v1.1-runtimes/ — 1.1.0의 런타임별 시험 (2026-12-11 12:03~12:44)

폴더 하나가 런타임 하나다(`ae1.6.1170/`, `ae1.7.104/`, `se1.5.97/`, 그리고 같은 날 16:08~17:58에 시험한 `ae1.6.640/`). 열의 뜻은 위와 같다.

- `vanilla-relay.tsv`, `vanilla-paths.tsv`, `vanilla-<경로>.plugin.log`: 바닐라 모드, 경로마다 한 번 실행에 1회. 1.6.1170 폴더에는 없다(기존 시험으로 대신함).
- `fixed-relay.tsv`, `fixed-paths.tsv`, `fixed.plugin.log`: 수정 모드 한 실행에서 이벤트 중계 10회, 이어서 해제·시전·패키지 5라운드 15회.
- `release.plugin.log`: 배포용 DLL로 띄운 실행의 플러그인 로그(네 지점 패치).
- `se1.5.97/vanilla-package-attempt1-stalled-before-trial.plugin.log`: 패키지 시행을 켜기 전에 메인 스레드가 멈춘 실행의 로그. 시행 기록이 없다. 같은 일이 한 번 더 있었고 그 로그는 다음 실행이 덮어썼다.
- `ae1.6.640/paused-before-trial/`: 시행을 켜기 전에 게임 창이 포커스를 잃어 게임이 일시 정지한 실행 6개의 로그(번호는 실행 순서). 시행 기록이 없다. 원인 확인은 [docs/test-results.md](../docs/test-results.md)의 1.6.640 절에 있다.

## harness-iterations/ — 재현 장치를 다듬던 단계 (최종 결과에 넣지 않음)

- `iteration1-papyrus-start-then-cast.tsv`: A를 Papyrus `Quest.Start`로, B를 `Spell.Cast`로 촉발했다. A가 붙잡혀 있는 동안 B가 출발하지 못했다(23:57).
- `iteration2-console-fill.tsv`: A를 콘솔 `startquest`로 촉발했다. 시전을 먼저 하면 B가 붙잡혀 콘솔 명령이 실행되지 못했고(23:59, 00:06), 채우기를 먼저 하면 A가 붙잡혀 B가 출발하지 못했다(00:07). 00:07 행의 `hung=True`는 15초 붙잡음 중에 잰 값이고 교착이 아니다. 23:59 행이 시험 효과 필터를 넣기 전의 실행이다.
- `iteration1-2-plugin.log`: 23:53~00:00 실행의 플러그인 로그(`[test]` 줄만). 00:03~00:09 실행의 로그는 다음 실행에 덮여 남아 있지 않다.

이 단계의 결론이 design.md 5절의 "A를 퀘스트 시작으로 촉발하지 않은 이유"다.

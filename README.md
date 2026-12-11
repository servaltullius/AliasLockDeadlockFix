# AliasLockDeadlockFix

Skyrim Special Edition과 Anniversary Edition에서 게임이 영구히 멈추는 엔진 교착 하나를 없애는 SKSE 플러그인이다.

## 고치는 문제

두 엔진 작업이 같은 참조(대개 플레이어)에서 동시에 일어나면 게임이 멈춘다.

- 퀘스트가 별칭을 채운다. 엔진은 참조의 `ExtraDataList` 잠금을 쓰기로 잡은 채 별칭 배열(`ExtraAliasInstanceArray`) 잠금을 요청한다.
- 마법 효과 적용 이벤트(`OnMagicEffectApply` 등)를 그 참조의 별칭 스크립트로 중계한다. 엔진은 별칭 배열 잠금을 읽기로 잡은 채 별칭마다 이벤트를 보내고, 그 안에서 같은 `ExtraDataList` 잠금을 읽기로 요청한다.

서로 상대가 쥔 잠금을 기다리므로 둘 다 풀리지 않는다. 특정 모드의 버그가 아니고 바닐라 엔진의 잠금 순서 문제다. 퀘스트·별칭·마법 효과를 많이 쓰는 모드 구성일수록 날 가능성이 커진다.

엔진에는 같은 순서로 잠금을 잡는 곳이 세 군데 더 있다. 액터가 별칭 주문을 걸 때(3D 로드 등), 별칭 주문을 풀 때(비활성화·이동 등), 별칭 AI 패키지를 고를 때다. 셋 다 별칭 배열 잠금을 쥔 채 같은 액터의 `ExtraDataList` 잠금을 요청한다.

## 고치는 방법

별칭 배열 잠금을 쥔 채 일을 하는 네 곳의 호출을 바꾼다. SE의 순회·패키지 검색 함수는 Address Library ID 12585·12586, AE는 12720·12721이다. 별칭 배열 잠금 아래에서는 별칭(또는 별칭 패키지) 목록만 복사하고, 잠금을 푼 뒤 이벤트를 보내거나 주문을 걸거나 패키지를 검사한다. 별칭 추가·제거 쪽 엔진 코드는 그대로 둔다. 자세한 분석과 다른 수정안 비교는 [docs/design.md](docs/design.md)에 있다.

- 이벤트·주문·패키지 검사는 같은 순서, 같은 대상으로 일어난다.
- 패치 지점의 명령과 분기 대상, 대상 함수의 코드와 내부 호출을 검증한다. 검증에 실패한 지점은 건너뛰고 로그를 남긴다. 대상 함수 검증에 실패하면 그 함수를 쓰는 지점을 모두 건너뛴다.

게임 안에서 두 스레드를 덤프와 같은 순서로 일부러 맞물리게 한 시험의 결과는 다음과 같다([docs/test-results.md](docs/test-results.md)).

| 런타임 | 수정 전 | 수정 후 |
|---|---|---|
| AE 1.6.1170 | 이벤트 중계 10번 중 10번, 나머지 세 경로 6번 중 6번 멈춤 | 이벤트 중계 66번, 세 경로 75번 중 0번 멈춤 |
| AE 1.7.104 | 네 경로 각 1번, 4번 중 4번 멈춤 | 25번 중 0번 멈춤 |
| SE 1.5.97 | 네 경로 각 1번, 4번 중 4번 멈춤 | 25번 중 0번 멈춤 |
| AE 1.6.640 | 네 경로 각 1번, 4번 중 4번 멈춤 | 25번 중 0번 멈춤 |

수정 후에는 별칭 스크립트가 매번 이벤트를 1건씩 받았고, 주문은 매번 걸리고 풀렸으며, 패키지 검사는 매번 같은 패키지를 골랐다.

## 요구 사항

- Skyrim SE 1.5.97, AE 1.6.640, AE 1.6.1170, AE 1.7.104: 게임 안에서 시험했다.
- 그 밖의 1.6.x(GOG 1.6.1179 포함): 시험하지 않았다. 같은 DLL이 함수와 패치 지점을 검증하고, 통과한 지점만 패치한다. 통과하지 못하면 로그만 남기고 아무것도 바꾸지 않는다.
- 게임 버전에 맞는 SKSE64와 Address Library for SKSE Plugins. VR은 지원하지 않는다.

## 설정

`SKSE/Plugins/AliasLockDeadlockFix.ini`

```ini
[General]
EnableFix=true   ; false, 0, off, no = 끔
```

이 설정은 지원 대상 런타임에 공통으로 적용된다. 로그는 `Documents/My Games/Skyrim Special Edition/SKSE/AliasLockDeadlockFix.log`에 남는다. GOG판의 게임 폴더 이름은 `Skyrim Special Edition GOG`다. 시작 로그에서 런타임과 각 패치 지점의 적용 여부를 확인할 수 있다.

## 빌드

Visual Studio 2022의 C++ 빌드 도구와 vcpkg(`%USERPROFILE%\vcpkg` 또는 `VCPKG_ROOT`)가 필요하다. 체크아웃 후 `git submodule update --init extern/CommonLibSSE-NG`로 고정된 CommonLibSSE-NG v16.4.0을 가져온다. 산출물은 `ALDF_BUILD_ROOT`(기본 저장소 안의 `out/`) 아래에 생긴다. PATH가 아주 길면 `vcvars64.bat`이 "The input line is too long"으로 실패하니, 시스템 폴더·Git·Visual Studio Installer·Windows PowerShell 정도로 줄인 PATH에서 돌린다.

```bat
build.cmd          :: 배포용 DLL
build.cmd test     :: 게임 안 재현 장치가 든 시험용 DLL (배포 금지)
build.cmd unit     :: 오프라인 단위 시험
```

## 시험

`tests/ingame/`에 게임 안 재현 시험용 플러그인(`AliasLockDeadlockFixTest.esp`)의 레코드 명세와 별칭 스크립트가 있다. 시험 절차와 판정 기준은 [docs/design.md](docs/design.md) 5절, 결과는 [docs/test-results.md](docs/test-results.md)에 있다.

## 라이선스

AliasLockDeadlockFix는 GPL-3.0-or-later로 배포한다. 정적으로 링크하는 CommonLibSSE-NG에는 GPL-3.0-or-later와 모딩 예외가 적용된다. 배포 패키지의 `SKSE/Plugins/AliasLockDeadlockFix-LICENSE.txt`에 GPL 전문과 제3자 고지를 담았다. [COPYING](COPYING), [NOTICE](NOTICE)

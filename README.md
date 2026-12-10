# AliasLockDeadlockFix

Skyrim AE 1.6.1170에서 게임이 영구히 멈추는 엔진 교착 하나를 없애는 SKSE 플러그인이다.

## 고치는 문제

두 엔진 작업이 같은 참조(대개 플레이어)에서 동시에 일어나면 게임이 멈춘다.

- 퀘스트가 별칭을 채운다. 엔진은 참조의 `ExtraDataList` 잠금을 쓰기로 잡은 채 별칭 배열(`ExtraAliasInstanceArray`) 잠금을 요청한다.
- 마법 효과 적용 이벤트(`OnMagicEffectApply` 등)를 그 참조의 별칭 스크립트로 중계한다. 엔진은 별칭 배열 잠금을 읽기로 잡은 채 별칭마다 이벤트를 보내고, 그 안에서 같은 `ExtraDataList` 잠금을 읽기로 요청한다.

서로 상대가 쥔 잠금을 기다리므로 둘 다 풀리지 않는다. 특정 모드의 버그가 아니고 바닐라 엔진의 잠금 순서 문제다. 퀘스트·별칭·마법 효과를 많이 쓰는 모드 구성일수록 날 가능성이 커진다.

## 고치는 방법

이벤트 중계 쪽 한 곳(Address Library ID 12050의 12720 호출)만 바꾼다. 별칭 배열 잠금 아래에서는 별칭 목록만 복사하고, 잠금을 푼 뒤 이벤트를 보낸다. 별칭 추가·제거 쪽 엔진 코드는 그대로 둔다. 자세한 분석과 다른 수정안 비교는 [docs/design.md](docs/design.md)에 있다.

- 이벤트는 같은 순서, 같은 대상으로 전달된다.
- 게임 실행 파일의 해당 바이트가 예상과 다르면(다른 런타임, 다른 모드가 먼저 고친 경우) 아무것도 바꾸지 않고 로그만 남긴다.

게임 안에서 두 스레드를 덤프와 같은 순서로 일부러 맞물리게 한 시험의 결과는 다음과 같다. 수정 전에는 3번 중 3번 멈췄다. 수정 후에는 21번 중 0번 멈췄고, 별칭 스크립트는 매번 이벤트를 1건씩 받았다([docs/test-results.md](docs/test-results.md)).

## 요구 사항

- Skyrim Special Edition/Anniversary Edition 1.6.1170
- SKSE64
- Address Library for SKSE Plugins

## 설정

`SKSE/Plugins/AliasLockDeadlockFix.ini`

```ini
[General]
EnableFix=true   ; false, 0, off, no = 끔
```

로그는 `Documents/My Games/Skyrim Special Edition/SKSE/AliasLockDeadlockFix.log`에 남는다.

## 빌드

Visual Studio 2022, vcpkg(`%USERPROFILE%\vcpkg` 또는 `VCPKG_ROOT`)가 필요하다. 산출물은 `ALDF_BUILD_ROOT`(기본 `G:\skyrim-build\AliasLockDeadlockFix`) 아래에 생긴다. PATH가 아주 길면 `vcvars64.bat`이 "The input line is too long"으로 실패하니, 시스템 폴더·Git·Visual Studio Installer·Windows PowerShell 정도로 줄인 PATH에서 돌린다.

```bat
build.cmd          :: 배포용 DLL
build.cmd test     :: 게임 안 재현 장치가 든 시험용 DLL (배포 금지)
build.cmd unit     :: 오프라인 단위 시험
```

## 시험

`tests/ingame/`에 게임 안 재현 시험용 플러그인(`AliasLockDeadlockFixTest.esp`)의 레코드 명세와 별칭 스크립트가 있다. 시험 절차와 판정 기준은 [docs/design.md](docs/design.md) 5절, 결과는 [docs/test-results.md](docs/test-results.md)에 있다.

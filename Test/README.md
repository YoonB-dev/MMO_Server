# Test

서버와 DummyClient를 실제로 띄워서 접속/입장/종료 흐름을 확인하는 시나리오 테스트.

## 실행

```powershell
.\Test\Run-Test.ps1                          # 시나리오 목록 보기
.\Test\Run-Test.ps1 -Scenario EnterLeave     # 하나 실행 (여러 개: -Scenario Ping,EnterLeave)
.\Test\Run-Test.ps1 -All                     # 전체 실행
.\Test\Run-Test.ps1 -All -Build              # 솔루션 빌드 후 전체 실행
.\Test\Run-Test.ps1 -All -Configuration Release
```

스크립트 실행이 막혀 있으면 (이번 실행에만 제한 해제, 시스템 설정은 그대로):

```powershell
powershell -ExecutionPolicy Bypass -File .\Test\Run-Test.ps1 -All
```

결과는 `[PASS]` / `[FAIL]`로 출력되고, 하나라도 실패하면 종료 코드가 1이다.
로그는 `Test/logs/<실행 시각>/<시나리오>/`에 프로세스별로 남는다 (`server.txt`, `A.txt`, ...). git에는 올라가지 않는다.

## 주의

- 서버는 `GameServer/config.ini`의 IP/Port로 뜬다. 같은 포트로 이미 서버가 떠 있으면 시작 단계에서 실패한다.
- 서버는 시작할 때 `config.ini`의 [Database]로 MySQL에 접속한다 (`GameServer.cpp`의 `USE_DATABASE`, 기본 true). MySQL 서비스가 켜져 있어야 한다.
- `Run-Test.ps1`은 시나리오 전에 `Database/Setup-Database.ps1`을 불러서 DB가 없으면 만들고, 기획 데이터(`Database/Data/*.sql`)를 다시 적용하고, 안 적용한 Migrations를 적용한다. 실패하면 시나리오를 돌리지 않는다.
- 실행 파일은 `Binary/<구성>/`에서 가져온다. 코드를 바꿨으면 `-Build`를 붙이거나 VS에서 먼저 빌드한다. `-Build`는 아웃게임 서버(`dotnet build OutGameServer`)도 같이 빌드한다.
- 아웃게임 서버는 처음 한 번 `OutGameServer/Setup-Secrets.ps1` 실행과 HTTPS 개발 인증서 신뢰(`dotnet dev-certs https --trust`)가 필요하다. `Start-GameServer`가 아웃게임 서버도 같이 띄우므로 **모든 게임 서버 시나리오**에 필요하다 (DummyClient가 로그인한 토큰으로 입장함). Setup-Secrets는 같은 JWT 키를 `config.ini` [Auth]에도 써 준다.
- DummyClient 계정은 `<그룹 이름><시나리오 시각>_<번호>` (예: `A1112153012_1`)로 시나리오마다 새로 가입된다. 계정/캐릭터는 Migrations 테이블이라 지워지지 않고 쌓인다.

## 시나리오

| 이름 | 확인 내용 |
|---|---|
| `DbConnect` | 서버가 시작할 때 DB에 접속하고 확인 쿼리까지 성공 (`[DB] connected: mmo_db`), 기획 데이터(몬스터, 스킬)를 읽어서 3마리 스폰 |
| `Ping` | 1명 접속, S_PING 왕복 |
| `EnterLeave` | A 3명 + B 3명 입장, 스폰 수, B 종료 시 A가 디스폰 9개 수신 |
| `ManyClients` | 100명 동시 입장, 한꺼번에 종료해도 서버 생존 |
| `MoveInputValidation` | 이상한 이동 입력(NaN, 중복 seq, 초당 30개 초과)을 서버가 버리는지 |
| `Move` | 오른쪽 약 1초 이동 후 멈춤: 위치 약 5m, yaw 90, ack 2. 다른 클라도 S_MOVE 수신 |
| `MonsterPatrol` | 몬스터가 Idle <-> Patrol 반복, 클라가 이동(speed 1.5)/멈춤(speed 0) S_MOVE 수신 |
| `MonsterChase` | 몬스터 쪽으로 걸어가 5m 안에서 멈추면, 몬스터가 Chase로 바뀌어 다가와서 1.5m 앞에 멈춤 |
| `MonsterTurnSend` | 위 추적 후 옆으로 피하면, 몬스터 방향이 10도 넘게 꺾일 때 4틱을 기다리지 않고 S_MOVE가 옴 (angle 정책) |
| `MonsterReturn` | 위 추적 후 접속을 끊으면, 몬스터가 포기(left)하고 스폰으로 돌아가 Idle |
| `MonsterLeash` | 위 추적 후 반대로 도망치면, 몬스터가 스폰에서 20m를 넘을 때 포기(leash)하고 speed 6으로 돌아가 Idle |
| `MonsterAttack` | 위 추적 후 공격 묶음: 거절 4개(없는 스킬, 원거리 타겟 0, 원거리 플레이어 id, 쿨타임) + 정상 1개(HP 200 -> 190). 이후 1초마다 기본 공격: 먼 몬스터, 허공은 빗나감(S_SKILL target=0), 그다음부터 170까지. 서버 통계에 거절/빗나감 이유별 횟수 |
| `MonsterDeath` | 4명이 같은 몬스터를 때려서 HP 0 -> 모두 S_DIE 수신, 10초(respawn_ms) 뒤 같은 스폰 자리에 새 id로 리스폰(S_SPAWN hp=200) |
| `MonsterReturnHeal` | 때린 뒤 도망쳐서 몬스터가 포기(leash)하면, 돌아가는 동안 공격이 무적으로 빗나가고(데미지 없음) 스폰에 도착하면 HP 200으로 회복(S_CHANGE_HP damage=0) |
| `MonsterRanged` | 몬스터에게서 10m(감지 거리 8m 밖)에 멈춰 원거리 스킬 -> 맞은 몬스터가 쫓아옴(aggro), HP 200 -> 170, MP 100 -> 80 -> 1초마다 +1. 바로 또 쏜 것은 쿨타임 거절이고 MP를 안 깎음 |
| `MonsterHit` | 몬스터 앞에 가만히 서 있으면, 몬스터가 예고(S_SKILL skill=101 cast=600 range=2 angle=45) 후 공격 -> 서버 `attack hit`, 내 HP 100 -> 84, 이후 자연 회복 85 |
| `MonsterDodge` | 나를 노린 예고를 보자마자 반대로 달리면 판정 순간 부채꼴 밖 -> 서버 `attack miss`, 데미지 없음 |
| `PlayerDeath` | (몬스터 데미지를 100으로 덮어씀) 맞아 죽으면 S_DIE revive=5000, 몬스터는 포기(dead), 죽은 동안 이동/공격은 dead로 거절, 5초 뒤 (0, 0)에서 부활(S_REVIVE hp=100, MP 50) |
| `EnterGameAuth` | 입장 토큰 검증: 로그인한 토큰 2명 입장(서버 `[DB] loaded character`) + 직접 만든 토큰 대조군 통과. 위조(sub만 바꿈)/다른 키/alg none/빈 토큰은 `error=1`, 만료는 `error=2`. 실패한 토큰은 DB까지 안 가고, 연결은 유지 |
| `CharacterSave` | (서버 `--save-interval-sec 2`) A가 이동 후 멈춤 -> 주기 저장(`[DB] saved 1 character(s)`). B가 같은 계정으로 입장하면 A가 끊기고(`[Login] duplicate login`) A의 저장이 끝난 뒤 B가 A의 위치에서 시작. B 종료 후 C가 재접속해도 같은 위치 |
| `PartyInvite` | (서버 `--party-invite-expire-sec 2`) A가 B를 초대 -> B에게 팝업(`S_PARTY_INVITE` expire_ms=2000), A에게 `INVITE_SENT` -> 답이 없으면 2초 뒤 양쪽에 `EXPIRED` (서버 `[Party] invite N expired`) |
| `PartyInviteReject` | 초대 거절 이유: 자기 자신 `SELF`, 없는 id `TARGET_NOT_FOUND`, 1초 안에 또 `COOLDOWN`, 다른 초대를 받는 중 `TARGET_BUSY`. 거절은 팝업을 안 만들고, 초대한 사람도 초대를 받을 수 있음 |
| `PartyForm` | A가 본 사람을 차례로 초대, B 4명은 바로 수락 -> 3명까지 들어와 4명(파티장 A, 전원 `S_PARTY_INFO members=4`), 4번째 초대는 `PARTY_FULL`. 이어서 C가 모두를 초대: A 파티 4명은 `TARGET_IN_PARTY`, 남은 1명은 수락해서 번호가 다른 새 파티 |
| `PartyDecline` | B가 바로 거절 -> A에게 `DECLINED`(거절한 사람 이름 포함), 양쪽 다 `S_PARTY_INFO` 없음 |
| `PartyNotLeader` | B가 A의 파티원이 된 뒤 A, C를 초대 -> 둘 다 `NOT_LEADER` (팝업 없음). 파티장 A의 초대는 C에게 감 |
| `PartyDisconnect` | 4명 파티에서 파티장 A가 끊김 -> 가장 먼저 들어온 B가 파티장(남은 3명에게 `S_PARTY_INFO members=3`). C 2명도 끊겨 B 혼자 남으면 해체 -> B에게 `S_PARTY_INFO party=0` (서버 `[Party] party N disbanded`) |
| `PartyInviteCancel` | (서버 `--party-invite-expire-sec 5`) 초대한 A가 끊김 -> B에게 `CANCELED`. 다음 초대를 받은 B가 끊김 -> 보낸 C에게 `CANCELED`. 만료 시간이 지나도 `EXPIRED` 없음 (옛 타이머는 번호표로 무시) |
| `PartyLeave` | 파티장 A가 3명이 되자마자 탈퇴(`C_PARTY_LEAVE`) -> A에게 `S_PARTY_INFO party=0`, B가 파티장(남은 2명에게 `members=2`), A가 보내 둔 초대를 받은 D에게 `CANCELED` |
| `PartyKick` | 3명(A 파티장, B, C)이 되는 순간 셋 다 강퇴 요청 묶음(자기 자신, 없는 id, 마지막 파티원 C) -> A는 `SELF`, `TARGET_NOT_FOUND`, C 강퇴 성공(C에게 `KICKED` + `party=0`, A와 B는 `members=2`). B는 `NOT_LEADER` x3 |
| `PartySetLeader` | 3명(A 파티장, B, C)이 되는 순간 A, B가 위임 요청 묶음(자기 자신, 없는 id, 마지막 파티원 C) -> A는 `SELF`, `TARGET_NOT_FOUND`, C에게 위임 성공(전원 `S_PARTY_INFO leader=C`, 순서 그대로). B는 `NOT_LEADER` x3 |
| `Channel` | (서버 `--channels 2`) 사람이 적은 채널부터 입장(A 1, B 2, C 1, D 2), 몬스터는 채널마다 3마리. 다른 채널의 스폰 / 주변 채팅 / 전체 채팅은 안 오고, 채널 2의 요청은 채널 2에서 처리(B의 답장을 D가 받음). B, D가 나가면 다음 사람은 채널 2 |
| `PartyChannels` | (서버 `--channels 2`) 채널 1의 A + C, 채널 2의 B + D가 각각 파티 -> 번호가 다름 (파티 줄은 서버에 하나). B가 끊기면 그 파티만 해체되고 A, C는 그대로 |
| `ChangeChannel` | (서버 `--channels 2`) 채널 1의 C가 채널 2로 옮김: 없는 채널 `NOT_FOUND` -> `SUCCESS` -> 같은 채널 `SAME`. C는 채널 2의 몬스터(4~6)와 B가 보이고, A에게서는 사라짐. 다음 입장은 채널 1, C가 끊긴 뒤에는 채널 2 (인원이 같이 옮겨졌는지) |
| `ChangeChannelCooldown` | (서버 `--channels 2`) 채널 2로 옮긴 뒤 1초마다 채널 1로 돌아가기 요청 -> 5초 동안 `COOLDOWN` (4번 이상), 그 뒤 `SUCCESS`. 돌아온 채널 1의 몬스터(1~3)가 다시 보임 |
| `ChangeChannelDisconnect` | (서버 `--channels 2`) 50명이 채널 옮기기를 보내자마자 끊김 x 2번 -> 전원 저장, 서버 생존, 다음 두 명이 채널 1, 2로 입장 (두 채널 인원이 모두 0). 퇴장이 옮긴 방으로 넘어간 횟수(서버 `leave forwarded`)는 매번 달라서 판정하지 않음 |
| `PartyChangeChannel` | (서버 `--channels 2`) 채널 1의 A + B가 파티 -> A만 채널 2로 옮겨도 파티가 그대로. A가 채널 2에서 D를 초대하면 채널 1의 B까지 3명 모두 `S_PARTY_INFO members=3` |
| `PartyLevelUp` | (레벨업 필요 경험치 5, 몬스터 HP 400, 몬스터 공격 1로 덮어씀) 4명 파티 중 3명이 같은 몬스터를 처치 -> 처치자가 1 -> 3레벨, 파티원 전원이 새 레벨이 든 `S_PARTY_INFO`를 다시 받음 (`PARTY_LEVELS <id>:<레벨>`) |
| `AuthFlow` | 아웃게임 서버: 가입(201 / 중복 409 / 형식 400) -> 로그인 실패 401(틀린 비밀번호와 없는 아이디가 같은 응답) -> 로그인(JWT claims iss/aud/sub, 15분) -> refresh 회전 -> 옛 refresh 재사용 시 401 + 계정 토큰 전부 폐기 -> logout 뒤 refresh 401 |

## 시나리오 추가

`Scenarios/_Template.ps1`을 복사해서 `Scenarios/<이름>.ps1`로 저장하면 바로 `-Scenario <이름>`으로 실행된다.
`_`로 시작하는 파일은 목록에서 빠진다.

```powershell
Start-GameServer
Start-DummyClients -Name A -Count 3 -Arguments '--no-ping'
Wait-LogCount -Name A -Pattern 'S_ENTER_GAME success=1' -Expected 3
Stop-DummyClients -Name A
Assert-ServerAlive
```

### 함수 (TestLib.psm1)

| 함수 | 설명 |
|---|---|
| `Set-GameData -Sql "<문장>"` | 이 시나리오에서만 기획 데이터 수치를 덮어씀. `Start-GameServer` 전에 호출. 시나리오가 끝나면(실패해도) Run-Test가 원래 값으로 복구 |
| `Start-GameServer [-TimeoutSec 10] [-Arguments]` | (아웃게임 서버가 아직 없으면 먼저 띄우고) 서버 실행 (`-Arguments`: 예 `'--save-interval-sec 2'`), 로그에 `listening`이 뜰 때까지 대기. 실패하면 시나리오 중단 |
| `Start-DummyClients -Name -Count [-Arguments]` | 이름 붙인 DummyClient 그룹 실행 (프로세스 하나에 Count명). 계정 이름 `<Name><시나리오 시각>_<번호>`로 가입/로그인 후 입장. `-AccountOf <그룹>`이면 그 그룹과 같은 계정 (중복 로그인 / 재접속 테스트) |
| `Stop-DummyClients -Name` | 그룹 강제 종료 (연결이 한꺼번에 끊김) |
| `Wait-Seconds n` | 대기 |
| `Wait-LogCount -Name -Pattern -Expected [-TimeoutSec 10]` | 패턴이 Expected 줄 이상 나올 때까지 대기 (시간 초과는 실패) |
| `Get-LogNumber -Name -Pattern` | 패턴의 첫 괄호 그룹을 숫자로 꺼냄 (마지막 줄 기준, 없으면 `$null`). 예: `'MOVE_TEST ok x=([-\d.]+)'` |
| `Assert-LogCount -Name -Pattern -Expected` | 줄 수가 정확히 같은지 |
| `Assert-LogContains` / `Assert-LogNotContains -Name -Pattern` | 한 번 이상 나왔는지 / 안 나왔는지 |
| `Assert-ServerAlive` | 서버 프로세스가 살아 있는지 |
| `Start-OutGameServer [-TimeoutSec 20]` | 아웃게임 서버 실행, `Now listening on`이 뜰 때까지 대기. 로그 이름 `outgame` |
| `Invoke-AuthApi <경로> @{...}` | 아웃게임 서버에 JSON POST. 4xx/5xx도 예외 없이 `@{ Status; Body }`로 돌려줌 |
| `Assert-That <조건> <메시지>` | 로그가 아니라 값(응답 코드 등)으로 확인 |
| `Assert-ProcessAlive -Name` | 이름 붙인 프로세스(`outgame` 등)가 살아 있는지 |
| `New-TestJwt [-Sub] [-ExpOffsetSec 900] [-Alg HS256\|none] [-SecretBase64] [-Issuer] [-Audience]` | 테스트용 Access Token을 직접 만듦. 기본은 `Binary/<구성>/config.ini`의 키로 서명한 정상 토큰. 음수 `-ExpOffsetSec` = 만료, `-Alg none` = 서명 없음 |
| `Get-RunStamp` | 이번 시나리오의 시각 문자열 (`MMddHHmmss`). 시나리오 안에서 새 계정 이름 만들 때 |

- `-Name`은 로그 파일 이름이기도 하다. 서버 로그는 `server`.
- `-Pattern`은 정규식이고, 패턴이 들어 있는 **줄 수**를 센다.
- 시나리오가 끝나거나 중간에 실패해도 띄운 프로세스는 모두 정리된다.

### DummyClient 옵션

```
DummyClient.exe [--count N] [--ip 127.0.0.1] [--port 7777] [--account-prefix dummy] [--auth-host localhost] [--auth-port 7100] [--token T] [--character-id N] [--no-ping] [--input-test] [--move-test] [--monster-log] [--chase-test] [--turn-test] [--flee-test] [--attack-test] [--ranged-test] [--dodge-test] [--death-test] [--chat-test] [--chat-reply] [--pickup-test] [--move-item-test] [--party-invite] [--party-reject-test] [--party-invite-in-party] [--party-reply accept|decline] [--party-leave-at N] [--party-kick-at N] [--party-lead-at N] [--change-channel N] [--change-channel-at-party M] [--change-channel-return] [--change-channel-quit] [--bot] [--bot-attack] [--area M]
```

| 옵션 | 기본값 | 설명 |
|---|---|---|
| `--count N` | 3 | 접속할 클라이언트 수 |
| `--ip`, `--port` | 127.0.0.1, 7777 | 서버 주소 |
| `--account-prefix` | dummy | 계정 이름 = `<prefix>_1`, `<prefix>_2` ... 시작할 때 아웃게임 서버에 가입(이미 있으면 넘어감) + 로그인을 N명 동시에(`std::async`) 하고, 받은 토큰으로 입장. 하나라도 실패하면 종료(-1) |
| `--auth-host`, `--auth-port` | localhost, 7100 | 아웃게임 서버 주소 (HTTPS) |
| `--token T` | 로그인 | 로그인 없이 모든 클라가 T를 토큰으로 보냄 (토큰 공격 테스트용, `""`면 빈 토큰). 입장 실패는 `S_ENTER_GAME success=0 ... error=N` |
| `--no-ping` | ping 사용 | 1초마다 C_PING 보내기 끄기 |
| `--monster-log` | 끔 | S_MOVE의 몬스터 항목을 `MONSTER_MOVE ...` 한 줄씩 출력 |
| `--chase-test` | 끔 | 가장 가까운 몬스터 쪽으로 걸어가 5m 안에서 멈추고, 몬스터가 다가와 멈추면 `CHASE_TEST ok/fail` |
| `--turn-test` | 끔 | `--chase-test` 후 옆으로 피하면서, 4틱 주기 밖에서 온 몬스터 이동마다 `TURN_SEND` |
| `--flee-test` | 끔 | `--chase-test` 후 몬스터 반대 방향으로 계속 달림 (몬스터 복귀 확인용) |
| `--attack-test` | 끔 | `--chase-test` 후 앞에 멈춘 몬스터에게 검증용 공격 묶음을 보내고, 이후 S_PING(1초)마다 기본 공격 (처음 두 번은 먼 몬스터, 허공으로 빗나감, ping을 끄면 묶음만). 타겟이 죽으면(S_DIE) 멈춤 |
| `--ranged-test` | 끔 | 가장 가까운 몬스터 쪽으로 걸어가 10m에서 멈추고, 멈춤이 적용되면 원거리 스킬(2번)을 두 번 연달아 보냄 (`RANGED_TEST shot`) |
| `--dodge-test` | 끔 | `--chase-test` 후 나를 노린 몬스터 예고(S_SKILL cast > 0)를 받으면 바로 몬스터 반대 방향으로 달림 (`DODGE`) |
| `--death-test` | 끔 | `--chase-test` 후 내가 죽으면(S_DIE id가 나) 죽은 상태에서 이동 1개 + 기본 공격 1개를 보냄 (`DEAD_INPUT sent`) |
| `--party-invite` | 끔 | S_SPAWN으로 본 다른 플레이어를 S_PING마다 한 명씩 파티 초대 (1.5초 간격, 한 사람에 한 번. ping을 끄면 안 보냄) |
| `--party-invite-in-party` | 끔 | `--party-invite`와 같지만 내가 파티에 들어간 뒤(S_PARTY_INFO party > 0)에만 보냄 (파티원 초대 = `NOT_LEADER` 확인용) |
| `--party-reply accept\|decline` | 답 안 함 | 초대 팝업(S_PARTY_INVITE)을 받으면 바로 수락 / 거절 (`C_PARTY_INVITE_REPLY`). 없으면 답하지 않아서 서버가 만료시킴 |
| `--party-leave-at N` | 끔 | S_PARTY_INFO의 파티가 N명 이상이 되면 한 번 탈퇴 (`C_PARTY_LEAVE sent`) |
| `--party-kick-at N` | 끔 | S_PARTY_INFO의 파티가 N명 이상이 되면 한 번 강퇴 요청 묶음: 자기 자신 -> 없는 id -> 목록의 마지막 파티원 (`C_PARTY_KICK sent x3`) |
| `--party-lead-at N` | 끔 | S_PARTY_INFO의 파티가 N명 이상이 되면 한 번 위임 요청 묶음: 자기 자신 -> 없는 id -> 목록의 마지막 파티원 (`C_PARTY_SET_LEADER sent x3`) |
| `--change-channel N` | 끔 | 입장하면 한 번 채널 옮기기: 없는 채널 999 -> N (`NOT_FOUND`, `SUCCESS`). 성공하면 N으로 또 요청 (`SAME`) |
| `--change-channel-at-party M` | 입장할 때 | `--change-channel`을 입장할 때 말고 파티가 M명 이상이 됐을 때 보냄 |
| `--change-channel-return` | 끔 | `--change-channel`로 옮긴 뒤, 처음 채널로 돌아갈 때까지 S_PING(1초)마다 요청 (ping을 끄면 안 보냄) |
| `--change-channel-quit` | 끔 | `--change-channel` 대신 없는 채널 요청 100개 + 옮기기 1개를 한 번에 보내고 바로 끊음 (서버 방 줄에 옮기기와 퇴장이 같이 서게) |
| `--party-reject-test` | 끔 | 처음 본 다른 플레이어 X로 파티 초대 묶음: 자기 자신 -> 없는 id -> X -> 바로 X 또 (`SELF`, `TARGET_NOT_FOUND`, `INVITE_SENT`, `COOLDOWN`) |

로그 형식은 `[Client <번호>] <내용>`이고, 한 줄씩 통째로 출력돼서 여러 세션이 동시에 찍어도 섞이지 않는다.
새 동작(예: 이동)을 테스트하려면 DummyClient에 옵션을 추가하고 `-Arguments`로 넘긴다.

# MMO_Server

IOCP 서버 코어(ServerCore) 위에 MMO 컨텐츠를 올리는 서버 프로젝트. 게임 서버는 C++17, 로그인 서버는 .NET 10, DB는 MySQL 8.0이다.

부하 테스트로 병목을 찾고, 고친 뒤 같은 조건으로 다시 재면서 만들고 있다. 측정 기록은 [Docs/LoadTest](Docs/LoadTest/README.md)에 있다.

## 지금 되는 것

| 영역 | 내용 |
|---|---|
| 계정 | 가입, 로그인(JWT + 리프레시 토큰), 캐릭터 생성. 같은 계정으로 또 들어오면 이전 접속을 끊음 |
| 이동 | 서버가 위치를 계산(20Hz)하고 이상한 입력은 버림 |
| 전투 | 기본 공격, 원거리 스킬, MP, 죽음과 부활 |
| 몬스터 | 배회, 추적, 예고 공격, 포기하고 복귀, 리스폰 |
| 성장 / 아이템 | 경험치와 레벨, 골드, 바닥 드랍 줍기, 20칸 인벤토리 |
| 채팅 | 주변, 방 전체 |
| 파티 | 최대 4명. 초대, 탈퇴, 강퇴, 파티장 위임 ([Docs/Party](Docs/Party/README.md)) |
| 채널 | 같은 필드를 여러 개 띄우고, 접속한 채 옮겨 다님 |
| 저장 | 나갈 때와 60초마다 |

다음 목표는 파티가 함께 들어가는 던전 인스턴스다.

## 구조

```
                ┌─ HTTPS ─> OutGameServer : 가입, 로그인, 캐릭터 목록, 입장 토큰 발급 ─┐
클라이언트 ─────┤                                                                      ├─> MySQL
                └─ TCP ───> GameServer    : 토큰 확인 후 입장, 게임 진행 ──────────────┘
```

게임 서버 안에서는 상태마다 주인인 줄(`JobQueue`)이 하나씩 정해져 있다. 다른 스레드는 그 줄에 일을 넣기만 하고, 줄 안의 일은 한 번에 하나씩 실행된다. 그래서 방이나 파티의 상태에는 락이 없다.

| 줄 | 개수 | 맡은 일 |
|---|---|---|
| `Room` | 채널마다 1 | 플레이어, 몬스터, 드랍, 전투, 시야 |
| `PartyQueue` | 1 | 서버의 모든 파티 |
| `DBQueue` | 4 | 캐릭터 불러오기와 저장. 같은 계정은 항상 같은 줄 |
| `SendQueue` | 2 | 틱 끝에 모인 패킷을 실제로 보내기 |

로그는 전용 스레드(`LogWriter`)가 파일에 쓴다. 방은 DB, 송신, 로그 쓰기를 기다리지 않는다.

## 부하 테스트로 고친 것

400명, Release 빌드. 틱은 50ms마다 돌기 때문에 틱 하나는 50ms 안에 끝나야 한다.

| 상황 | 고친 것 | 전 | 후 |
|---|---|---|---|
| 맵에 퍼져 있을 때 | 주변만 보내기 (AOI) | 송신 56.6MB/s | 8.9MB/s |
| 한곳에 몰렸을 때 | 보이는 사람 50명 상한, 멀면 덜 자주 보내기 | 가장 느린 틱 144.8ms | 47.7ms |
| 다 같이 보스를 때릴 때 | HP와 송신을 묶어 보내기 | 틱 간격 357ms | 50ms |
| 60초마다 저장할 때 | 50명씩 트랜잭션 하나로 | 저장 한 번 2,059ms | 175ms |
| 전원이 재접속할 때 | 나가는 사람 저장도 묶기 | 마지막 사람 입장 1,068ms | 304ms |
| 전원이 재접속할 때 | 송신을 방 스레드 밖으로 | 가장 느린 틱 137~171ms | 30~58ms |
| 로그가 파일에 쓰일 때 | 로그 전용 스레드 | 몬스터 처리 최대 약 10ms | 1ms 아래 |

봇이 서버와 같은 PC에서 돌기 때문에, 절대 수치보다 같은 조건의 전후 비교로 봐야 한다.

## 폴더

| 폴더 | 내용 |
|---|---|
| `ServerCore/` | IOCP 네트워크, 세션, 버퍼, 메모리 풀, 락, JobQueue, DB 커넥션 풀 (정적 라이브러리) |
| `GameServer/` | 게임 서버 실행 파일. 컨텐츠는 여기에 추가 |
| `OutGameServer/` | 로그인 서버 (.NET 10, ASP.NET Core) |
| `DummyClient/` | 테스트 클라이언트. 시나리오 테스트와 부하 테스트 봇 |
| `Database/` | 기획 데이터(`Data/`), 유저 테이블(`Migrations/`), 설치 스크립트 |
| `Test/` | 시나리오 테스트([Test](Test/README.md)), 부하 테스트(`Load/`) |
| `Docs/` | 기능 문서(`Party/`), 부하 테스트 기록(`LoadTest/`) |
| `Common/protoc-21.12-win64/bin/` | `.proto` 원본, `protoc.exe`, 패킷 생성기(`GenPackets.exe`, `Templates/`) |
| `Tools/PacketGenerator/` | 패킷 생성기 소스 (템플릿 수정 후 `MakeExe.bat`으로 exe 재생성) |
| `Libraries/` | Protobuf 헤더(`Include/`)와 라이브러리(`Libs/Protobuf/`), ServerCore 빌드 결과(`Libs/ServerCore/`) |

## 처음 설정

필요한 것: Visual Studio 2022 (C++), .NET 10 SDK, MySQL 8.0, MySQL ODBC 9.6 드라이버

1. `Libraries/Libs/Protobuf/`에 Protobuf 라이브러리 복사 (git에 없음, `Debug/libprotobufd.lib`, `Release/libprotobuf.lib`)
2. `GameServer/config.example.ini`를 같은 폴더에 `config.ini`로 복사하고 [Database]에 MySQL 계정 입력
3. MySQL을 켜고 DB 만들기

   ```powershell
   .\Database\Setup-Database.ps1
   ```

4. 로그인 서버 비밀값 만들기 (DB 정보는 `config.ini`에서 읽고, 토큰 키는 자동으로 생성)

   ```powershell
   .\OutGameServer\Setup-Secrets.ps1
   ```

5. HTTPS 개발 인증서 신뢰 등록

   ```powershell
   dotnet dev-certs https --trust
   ```

6. `MMO_Server.sln`을 열고 x64로 빌드 (ServerCore -> GameServer -> DummyClient 순서로 빌드되게 설정됨)

## 실행

1. MySQL 켜기
2. 로그인 서버 켜기. `Now listening on: https://localhost:7100`이 나오면 정상

   ```powershell
   dotnet run --project OutGameServer
   ```

3. `Binary/<구성>/GameServer.exe` 실행. `Game Server listening on 127.0.0.1:7777`이 나오면 정상
4. `Binary/<구성>/DummyClient.exe` 실행. 3명이 로그인하고 입장해서 `S_PING RTT`가 1초마다 찍히면 전체 연결 정상

자주 쓰는 게임 서버 옵션 (전체는 `GameServer/GameServer.cpp`의 주석):

| 옵션 | 기본값 | 내용 |
|---|---|---|
| `--channels N` | 1 | 필드 채널 수 |
| `--save-interval-sec N` | 60 | 주기 저장 간격 |
| `--max-visible-players N` | 50 | 한 명에게 보이는 다른 플레이어 상한 |

## 테스트

```powershell
.\Test\Run-Test.ps1 -All
```

서버와 DummyClient를 실제로 띄워서 입장, 전투, 파티, 채널 이동 같은 흐름을 시나리오별로 확인한다. 시나리오 목록은 [Test/README.md](Test/README.md), 부하 테스트 방법은 [Docs/LoadTest/README.md](Docs/LoadTest/README.md)에 있다.

## 패킷 추가

1. `Common/protoc-21.12-win64/bin/Protocol.proto` 맨 아래에 `message C_XXX` / `message S_XXX` 추가 (파일은 CP949로 저장)
2. 빌드하면 GameServer 빌드 전 이벤트가 `*.pb.*`, `ClientPacketHandler.h`, `ServerPacketHandler.h`를 생성
3. `GameServer/ClientPacketHandler.cpp`에 `Handle_C_XXX`, `DummyClient/ServerPacketHandler.cpp`에 `Handle_S_XXX` 작성

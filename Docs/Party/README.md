# 파티

다른 플레이어를 우클릭 -> 초대 -> 받은 사람이 수락하면 파티가 되고, 파티원의 이름표 색이 바뀐다.
최대 4명, 초대는 파티장만, 파티장이 나가면(탈퇴, 끊김) 가장 먼저 들어온 파티원이 이어받는다.

## 패킷

| 패킷 | 방향 | 담기는 데이터 | 언제 |
|---|---|---|---|
| `C_PARTY_INVITE` | C->S | `target_id` | 우클릭 메뉴 "초대하기" |
| `S_PARTY_INVITE` | S->C | `invite_id`, `inviter_id`, `inviter_name`, `expire_ms` | 초대받은 사람에게 (팝업) |
| `C_PARTY_INVITE_REPLY` | C->S | `invite_id`, `accept` | 팝업의 수락 / 거절 |
| `C_PARTY_KICK` | C->S | `target_id` | 파티 창에서 파티원 선택 -> "강퇴" (파티장만) |
| `C_PARTY_SET_LEADER` | C->S | `target_id` | 파티 창에서 파티원 선택 -> "파티장 위임" (파티장만). 응답은 `S_PARTY_INFO` (`leader_id`가 바뀜) |
| `S_PARTY_RESULT` | S->C | `result`, `other_id`, `other_name`, `invite_id` | 결과와 알림 전부 (아래 표) |
| `C_PARTY_LEAVE` | C->S | 없음 | 파티 창 "탈퇴". 응답은 `S_PARTY_INFO` (나에게 `party_id` 0) |
| `S_PARTY_INFO` | S->C | `party_id`, `leader_id`, `members[]`(`object_id`, `name`, `level`) | 파티가 바뀔 때마다, 그리고 파티원이 레벨업할 때 파티원 전원에게 목록 전체. `party_id` 0 = 파티 없음 |

`invite_id`는 번호표다. 답장, 만료, 취소는 모두 이 번호로 어떤 초대인지 가린다.
옛 팝업의 답장이나 늦게 울린 만료 타이머가 새 초대를 건드리지 않는다.

## 결과 코드 (`S_PARTY_RESULT.result`)

| 값 | 받는 사람 | 언제 |
|---|---|---|
| `INVITE_SENT` | 초대한 사람 | 초대가 들어감 (`other_name` = 받은 사람 이름) |
| `SELF` | 요청한 사람 | 자기 자신을 초대 / 강퇴 / 위임 |
| `TARGET_NOT_FOUND` | 요청한 사람 | 초대: 없는 id, 내 시야 밖, 끊긴 사람 (셋 다 같은 응답). 강퇴 / 위임: 대상이 내 파티에 없음 |
| `COOLDOWN` | 초대한 사람 | 초대가 들어간 뒤 1초 안에 또 초대 |
| `NOT_LEADER` | 요청한 사람 | 파티원(파티장 아님)이 초대 / 강퇴 / 위임. 초대는 수락 때 다시 검사 |
| `PARTY_FULL` | 초대한 사람 (수락 때는 양쪽) | 4명 가득. 수락 때 다시 검사 |
| `TARGET_IN_PARTY` | 초대한 사람 | 상대가 이미 파티 중. 수락 때 다시 검사 |
| `TARGET_BUSY` | 초대한 사람 | 상대가 다른 초대를 받는 중 (받은 초대는 한 사람에 하나) |
| `DECLINED` | 초대한 사람 | 상대가 거절 (`other_name` = 거절한 사람 이름) |
| `EXPIRED` | 양쪽 | 30초 동안 답이 없음. 이미 끝난 초대에 답장해도 받은 사람에게 |
| `CANCELED` | 상대 | 초대한 / 받은 사람이 끊김, 초대해 둔 파티장이 탈퇴. 수락 때 재검사에 걸리면 받은 사람에게 |
| `KICKED` | 강퇴당한 사람 | 파티장이 내보냄 (`other_id`, `other_name` = 파티장). 이어서 `S_PARTY_INFO{party_id 0}` |

거절 결과에는 이름을 싣지 않는다 (시야 밖 사람의 이름이 새지 않게).

## 서버 구조

- 자료: `Room`이 `PartyManager _partyManager`를 값으로 들고 있다 (`GameServer/Party.h`). JobQueue가 아니라 Room 줄 안에서만 쓰므로 락이 없다.
  - `PartyManager`는 id만 다룬다: 초대 목록(받은 사람 -> 초대), 파티 목록(partyId -> Party).
  - 플레이어 찾기와 패킷 보내기는 Room이 한다.
- `Player::partyId`와 `Party::members`는 항상 같이 바뀐다.
- 패킷 핸들러(IOCP 워커)는 `GRoom->DoAsync`로 넘기기만 한다.

| 함수 (Room 스레드) | 하는 일 |
|---|---|
| `HandlePartyInvite` | 검사 -> 초대 저장 + 만료 `DoTimer` -> 받은 사람에게 `S_PARTY_INVITE`, 보낸 사람에게 `INVITE_SENT` |
| `HandlePartyInviteReply` | 번호표로 초대를 꺼냄 -> 거절이면 `DECLINED` / 수락이면 다시 검사 -> 파티를 만들거나 추가 -> `S_PARTY_INFO` |
| `HandlePartyLeave` | 파티 중이면 내가 보낸 초대 취소 + `RemoveFromParty` -> 나에게 `S_PARTY_INFO{party_id 0}` (파티가 없어도 보냄: 클라 화면을 맞춰 줌) |
| `CheckLeaderOnMember` | 파티장이 파티원에게 하는 일(강퇴, 위임)의 공통 검사: 내가 파티 없음(`party_id` 0 다시 보냄) -> 파티장 아님 -> 자기 자신 -> 대상이 내 파티에 없음. 거절이면 응답까지 보냄 |
| `HandlePartyKick` | `CheckLeaderOnMember` -> `RemoveFromParty(대상)` -> 대상에게 `KICKED` + `S_PARTY_INFO{party_id 0}` |
| `HandlePartySetLeader` | `CheckLeaderOnMember` -> `leaderId` 변경 -> 파티원 전원에게 `S_PARTY_INFO`. 예전 파티장이 보내 둔 초대는 수락 때 재검사(`NOT_LEADER`)에 걸림 |
| `ExpirePartyInvite` | 같은 번호의 초대가 아직 있으면 양쪽에 `EXPIRED` |
| `CancelPartyInvitesOf` | `Leave`, `HandlePartyLeave`에서: 받은 / 보낸 초대를 지우고 상대에게 `CANCELED` |
| `RemoveFromParty` | `Leave`, `HandlePartyLeave`, `HandlePartyKick`에서: 파티에서 뺌 -> 2명 이상 남으면 `S_PARTY_INFO`, 1명이면 해체 + `S_PARTY_INFO{party_id 0}` |
| `GiveExp` | 처치자가 레벨업했고 파티 중이면 파티원 전원에게 `S_PARTY_INFO` (`S_LEVEL_UP`은 보이는 사람에게만 가서, 멀리 있는 파티원의 파티 창 레벨용) |

검사 순서 (`HandlePartyInvite`): 자기 자신 -> 없음 / 시야 밖 -> 쿨타임 -> 파티장인가 -> 가득 -> 상대가 파티 중 -> 상대가 다른 초대를 받는 중.

## 언리얼 클라이언트가 할 일

- **우클릭 메뉴:** 커서 아래 액터가 다른 플레이어면 "초대하기" -> `C_PARTY_INVITE{target_id}`. 자기 자신, 이미 파티원, 내가 파티장이 아니면 버튼을 끈다 (서버도 검사함).
- **초대 팝업:** `S_PARTY_INVITE` -> "{inviter_name}님이 파티에 초대했습니다" + 수락 / 거절 + `expire_ms` 카운트다운.
  - 버튼을 누르면 `C_PARTY_INVITE_REPLY{invite_id, accept}`를 보내고 닫는다.
  - `S_PARTY_RESULT`가 `EXPIRED` / `CANCELED`이고 `invite_id`가 같으면 닫는다.
- **탈퇴:** 파티 창 "탈퇴" 버튼 -> `C_PARTY_LEAVE`. 응답 `S_PARTY_INFO{party_id 0}`으로 파티 창을 닫고 이름표 색을 원래대로.
- **강퇴:** 파티장에게만 파티 창의 다른 파티원 옆에 "강퇴" 버튼 -> `C_PARTY_KICK{target_id}`. `KICKED`를 받으면 "{other_name}님이 파티에서 내보냈습니다" 토스트 + 파티 창 닫기 (`S_PARTY_INFO{0}`이 이어서 옴).
- **파티장 위임:** 파티장에게만 다른 파티원 옆에 "파티장 위임" 버튼 -> `C_PARTY_SET_LEADER{target_id}`. `S_PARTY_INFO`의 `leader_id`가 이전과 다르면 "{이름}님이 파티장이 되었습니다" 알림 + 파티장 표시 이동.
- **결과 알림:** `S_PARTY_RESULT`의 `result`마다 토스트 문구.
- **이름표 색:** `S_PARTY_INFO`를 받으면 파티원 id 집합을 통째로 바꾸고, 예전 집합과 새 집합에 든 캐릭터의 이름표를 다시 칠한다.
  - `S_SPAWN`으로 새로 보이는 플레이어도 집합을 보고 칠한다.
  - `party_id` 0이면 집합을 비운다. `leader_id`로 파티장 표시(선택).
- **파티 창 레벨:** `S_PARTY_INFO`의 `members[].level`로 갱신한다. 레벨업 때도 같은 구성의 목록이 다시 오므로, 가입 / 탈퇴 / 파티장 알림은 이전 목록과 비교해서 달라졌을 때만 띄운다.
- 위치를 싣지 않아서 m -> cm 변환이나 축 변환은 필요 없다. UI 변경은 게임 스레드에서.

## 설정

| 항목 | 값 | 바꾸는 곳 |
|---|---|---|
| 최대 인원 | 4 | `PartyManager::MAX_MEMBERS` |
| 초대 만료 | 30초 | GameServer `--party-invite-expire-sec` (테스트에서 짧게) |
| 초대 쿨타임 | 1초 (20틱) | `Room::PARTY_INVITE_COOLDOWN_TICKS` |

## 테스트

`Test/Scenarios/Party*.ps1` 10개 (`PartyInvite`, `PartyInviteReject`, `PartyForm`, `PartyDecline`, `PartyNotLeader`, `PartyDisconnect`, `PartyInviteCancel`, `PartyLeave`, `PartyKick`, `PartySetLeader`). 내용은 `Test/README.md` 표.
DummyClient 옵션: `--party-invite`, `--party-reply accept|decline`, `--party-reject-test`, `--party-invite-in-party`, `--party-leave-at N`, `--party-kick-at N`, `--party-lead-at N`.

시나리오가 없는 것: 수락 순간의 재검사 분기 (`NOT_LEADER`, `PARTY_FULL`, 방어용 `CANCELED`). 답장을 늦추는 옵션이 필요하다. 파티가 없을 때 탈퇴(`party_id` 0만 다시 보냄). 파티원 레벨업 때 다시 보내는 `S_PARTY_INFO` (파티 중에 사냥하는 봇 옵션이 필요하다).

## 확장

| 기능 | 들어갈 곳 |
|---|---|
| 파티 채팅 | 채팅 채널에 파티 추가 -> `HandleChat`에 분기 |
| 경험치 분배 | `Room::GiveExp` 한 곳 |
| 몰린 곳에서 파티원 우선 표시 | `Room::ViewPriority` (확장 지점 주석 있음) |
| 재접속해도 파티 유지 | members를 캐릭터 id로 바꾸고, 끊긴 사람을 바로 빼지 않고 유예 타이머 |
| 방이 여러 개 | `PartyManager`를 따로 JobQueue로 |

파티는 DB에 저장하지 않는다. 서버를 다시 켜거나 끊겼다 들어오면 파티가 없다.

#include "pch.h"
#include "PartyQueue.h"
#include "GameSession.h"
#include "ClientPacketHandler.h"

// main에서 생성 (전역 변수 초기화 시점에는 ServerCore의 GMemory가 아직 없을 수 있음)
shared_ptr<PartyQueue> GPartyQueue;

// 흐름 (전부 이 줄 하나에서 순서대로)
//   접속   DB 줄(LoadCharacter) -> Login. 끊김 GameSession::OnDisconnected -> Logout
//   초대   C_PARTY_INVITE -> 방 줄(Room::HandlePartyInvite: 보이는 사람인지) -> HandleInvite
//     검사(자기 자신, 내 시야에 없음, 1초 쿨타임, 파티장 아님, 가득, 상대가 파티 중, 상대가 다른 초대를 받는 중)
//     -> 초대 저장(번호표) + 만료 DoTimer -> 받은 사람에게 S_PARTY_INVITE(팝업), 보낸 사람에게 S_PARTY_RESULT. 답이 없으면 만료 때 양쪽에 EXPIRED
//   답장   C_PARTY_INVITE_REPLY -> HandleInviteReply: 번호표 확인 -> 거절이면 A에게 DECLINED
//     -> 수락이면 다시 검사 -> A가 파티장인 파티를 만들거나 A의 파티에 추가 -> 파티원 전원에게 S_PARTY_INFO (클라는 이 목록으로 이름표 색)
//   끊기면 걸린 초대 취소(상대에게 CANCELED) + 파티에서 빠짐 (파티장은 members[0]이 이어받음, 1명 남으면 해체 -> party_id 0)
//   레벨업 방 줄(Room::GiveExp) -> UpdateLevel -> 파티원 전원에게 S_PARTY_INFO (파티 창의 레벨)
//
// 순서: 초대만 방을 거쳐서, 같은 사람이 초대 직후(1~2ms 안) 탈퇴를 보내면 탈퇴가 먼저 올 수 있음
//   -> 그 초대는 취소되지 않고 "새로 파티하자"는 초대로 남음 (파티가 없는 사람의 초대와 같음)

// 0 이하(인자를 안 줌)면 기본값 그대로 (기본값은 PartyQueue 안에만)
void PartyQueue::SetInviteExpire(uint64 seconds)
{
	if (seconds > 0)
		_inviteExpireMs = seconds * 1000;
}

PartyQueue::OnlinePlayer* PartyQueue::Find(uint64 id)
{
	auto it = _players.find(id);
	return (it != _players.end()) ? &it->second : nullptr;
}

// name은 값으로 받아서(이미 Job 안의 복사본) 내용물만 옮김 -> 문자열을 한 번 더 복사하지 않음
void PartyQueue::Login(uint64 id, string name, int32 level, GameSessionRef session)
{
	OnlinePlayer& player = _players[id];	// 없는 키라서 빈 OnlinePlayer를 만들고 그 참조를 돌려줌
	player.name = std::move(name);
	player.level = level;
	player.session = session;
}

void PartyQueue::Logout(uint64 id)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;

	CancelInvitesOf(id);
	RemoveFromParty(id, *player);
	_players.erase(id);		// 맨 뒤에: 위 두 함수가 player를 씀
}

void PartyQueue::UpdateLevel(uint64 id, int32 level)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;

	player->level = level;
	// 파티 중이면 파티원 전원에게 목록을 다시 (S_LEVEL_UP은 보이는 사람에게만 가므로 멀리 있는 / 다른 방의 파티원용)
	if (Party* party = _partyManager.FindParty(player->partyId))
		SendPartyInfo(*party);
}

// C_PARTY_INVITE: 검사 -> 초대 저장 + 만료 예약 -> 받은 사람에게 팝업(S_PARTY_INVITE), 보낸 사람에게 결과(S_PARTY_RESULT)
//   visible: 방이 확인한 "대상이 내 화면에 보이는가"
//   검사 순서: 입력 자체가 틀림(자기 자신, 없는 / 안 보이는 대상) -> 쿨타임 -> 내 상태(파티장인가, 가득) -> 상대 상태(파티 중, 다른 초대를 받는 중)
//   거절은 쿨타임을 안 씀 (채팅과 같음)
void PartyQueue::HandleInvite(uint64 id, uint64 targetId, bool visible)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;		// 줄에 들어오기 전에 나감

	OnlinePlayer* target = Find(targetId);
	Party* myParty = _partyManager.FindParty(player->partyId);	// 파티가 없으면(0) nullptr
	const int64 nowUs = NowUs();
	Protocol::PartyResult reject = Protocol::PARTY_RESULT_NONE;
	if (targetId == id)
		reject = Protocol::PARTY_RESULT_SELF;
	else if (target == nullptr || visible == false)
		reject = Protocol::PARTY_RESULT_TARGET_NOT_FOUND;	// 우클릭 전제: 내 화면에 보이는 사람만. 끊긴 사람과 같은 응답
	else if (nowUs < player->inviteReadyUs)
		reject = Protocol::PARTY_RESULT_COOLDOWN;
	else if (myParty != nullptr && myParty->leaderId != id)
		reject = Protocol::PARTY_RESULT_NOT_LEADER;			// 파티원은 초대 못 함
	else if (myParty != nullptr && _partyManager.IsFull(*myParty))
		reject = Protocol::PARTY_RESULT_PARTY_FULL;
	else if (target->partyId != 0)
		reject = Protocol::PARTY_RESULT_TARGET_IN_PARTY;	// 같은 파티원을 다시 초대해도 여기
	else if (_partyManager.FindInviteFor(targetId) != nullptr)
		reject = Protocol::PARTY_RESULT_TARGET_BUSY;

	if (reject != Protocol::PARTY_RESULT_NONE)
	{
		LogLine() << "[Party] reject invite: player " << id << " -> " << targetId << ", reason " << Protocol::PartyResult_Name(reject);
		SendResult(*player, reject, targetId, "", 0);	// 이름은 안 실음 (안 보이는 사람의 이름이 새지 않게)
		return;
	}
	player->inviteReadyUs = nowUs + INVITE_COOLDOWN_US;

	const uint64 inviteId = _partyManager.AddInvite(id, targetId);
	DoTimer(_inviteExpireMs, &PartyQueue::ExpireInvite, targetId, inviteId);

	Protocol::S_PARTY_INVITE pkt;
	pkt.set_invite_id(inviteId);
	pkt.set_inviter_id(id);
	pkt.set_inviter_name(player->name);
	pkt.set_expire_ms(static_cast<int32>(_inviteExpireMs));
	SendTo(*target, ClientPacketHandler::MakeSendBuffer(pkt));

	SendResult(*player, Protocol::PARTY_RESULT_INVITE_SENT, targetId, target->name, inviteId);
	LogLine() << "[Party] invite " << inviteId << ": " << id << " -> " << targetId;
}

// C_PARTY_INVITE_REPLY: 번호표 확인 -> 초대 꺼냄 -> 거절이면 A에게 DECLINED
//   수락이면 초대한 뒤 바뀌었을 수 있는 것을 다시 검사 -> 결성(또는 A의 파티에 추가) -> 파티원 전원에게 S_PARTY_INFO
void PartyQueue::HandleInviteReply(uint64 id, uint64 inviteId, bool accept)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;		// 줄에 들어오기 전에 나감

	PartyInvite invite;
	if (_partyManager.TakeInvite(id, inviteId, invite) == false)
	{
		SendResult(*player, Protocol::PARTY_RESULT_EXPIRED, 0, "", inviteId);	// 이미 만료 / 취소된 번호: 팝업 닫기
		return;
	}
	OnlinePlayer* inviter = Find(invite.inviterId);

	if (accept == false)
	{
		LogLine() << "[Party] invite " << inviteId << " declined";
		if (inviter != nullptr)
			SendResult(*inviter, Protocol::PARTY_RESULT_DECLINED, id, player->name, inviteId);
		return;
	}

	// 수락: 다시 검사 (초대와 수락 사이 최대 30초 동안 다른 일이 먼저 처리됐을 수 있음)
	//   fail은 A에게 보낼 이유, B에게는 CANCELED (가득이면 둘 다 PARTY_FULL)
	Party* party = nullptr;
	Protocol::PartyResult fail = Protocol::PARTY_RESULT_NONE;
	if (inviter == nullptr)
		fail = Protocol::PARTY_RESULT_CANCELED;				// 방어용: A가 나가면 초대가 지워져서 위 TakeInvite에서 EXPIRED로 끝남
	else if (player->partyId != 0)
		fail = Protocol::PARTY_RESULT_TARGET_IN_PARTY;		// B가 그사이 다른 사람을 초대해서 자기 파티를 만듦
	else
	{
		party = _partyManager.FindParty(inviter->partyId);
		if (party != nullptr && party->leaderId != invite.inviterId)
			fail = Protocol::PARTY_RESULT_NOT_LEADER;		// A가 그사이 다른 파티의 파티원이 됨
		else if (party != nullptr && _partyManager.IsFull(*party))
			fail = Protocol::PARTY_RESULT_PARTY_FULL;		// 초대를 여러 개 보내서 먼저 수락한 사람들로 가득 참
	}
	if (fail != Protocol::PARTY_RESULT_NONE)
	{
		LogLine() << "[Party] accept failed: invite " << inviteId << ", reason " << Protocol::PartyResult_Name(fail);
		const Protocol::PartyResult mine = (fail == Protocol::PARTY_RESULT_PARTY_FULL) ? fail : Protocol::PARTY_RESULT_CANCELED;
		SendResult(*player, mine, invite.inviterId, "", inviteId);
		if (inviter != nullptr)
			SendResult(*inviter, fail, id, "", inviteId);
		return;
	}

	// 결성: A가 파티가 없으면 A를 파티장으로 새로 만듦 -> B를 넣음. partyId는 members와 같이 바꿈 (불변식)
	if (party == nullptr)
	{
		party = &_partyManager.CreateParty(invite.inviterId);
		inviter->partyId = party->partyId;
	}
	_partyManager.AddMember(*party, id);
	player->partyId = party->partyId;

	LogLine() << "[Party] party " << party->partyId << " joined by " << id
		<< " (leader " << party->leaderId << ", members " << party->members.size() << ")";
	SendPartyInfo(*party);
}

// C_PARTY_LEAVE: 파티에서 나감 -> 남은 사람에게 S_PARTY_INFO(또는 해체), 나에게 "파티 없음"
//   파티장이 보낸 초대도 취소: 남겨 두면 나간 뒤에 수락됐을 때 "그 파티"가 아니라 나를 파티장으로 새 파티가 생김
//   파티가 없으면 "파티 없음"만 다시 보냄 (에러 코드 대신 화면을 맞춰 줌)
//   파티가 없는 사람이 보낸 초대("같이 파티를 만들자")는 그대로 둠
void PartyQueue::HandleLeave(uint64 id)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;		// 줄에 들어오기 전에 나감

	if (player->partyId != 0)
	{
		CancelInvitesOf(id);
		RemoveFromParty(id, *player);
	}
	SendNoParty(*player);
}

// 파티장이 파티원 한 명에게 하는 일(강퇴, 위임)의 공통 앞부분
//   검사 순서: 내가 파티 없음(화면 맞춰 줌) -> 파티장 아님 -> 자기 자신 -> 대상이 내 파티에 없음
//   거절이면 응답(S_PARTY_INFO 0 또는 S_PARTY_RESULT)까지 보내고 false. 통과하면 true + outParty, outTarget을 채움
//   시야는 안 봄 (파티 창에서 누름. 파티원은 멀리 있어도, 다른 방에 있어도 됨)
//   outParty, outTarget은 "포인터 변수 자체"의 참조 (Party*&): 여기서 대입하면 부르는 쪽 변수가 바뀜
//   확장: 파티장만 하는 다른 일도 이 함수로 시작
bool PartyQueue::CheckLeaderOnMember(uint64 id, OnlinePlayer& player, uint64 targetId, const char* action, Party*& outParty, OnlinePlayer*& outTarget)
{
	Party* party = _partyManager.FindParty(player.partyId);
	if (party == nullptr)
	{
		SendNoParty(player);	// 클라 화면이 늦음 (그사이 해체 등) -> 맞춰 줌
		return false;
	}

	OnlinePlayer* target = Find(targetId);
	Protocol::PartyResult reject = Protocol::PARTY_RESULT_NONE;
	if (party->leaderId != id)
		reject = Protocol::PARTY_RESULT_NOT_LEADER;
	else if (targetId == id)
		reject = Protocol::PARTY_RESULT_SELF;
	else if (target == nullptr || target->partyId != party->partyId)
		reject = Protocol::PARTY_RESULT_TARGET_NOT_FOUND;	// 그사이 나갔거나 우리 파티가 아님

	if (reject != Protocol::PARTY_RESULT_NONE)
	{
		LogLine() << "[Party] reject " << action << ": player " << id << " -> " << targetId << ", reason " << Protocol::PartyResult_Name(reject);
		SendResult(player, reject, targetId, "", 0);
		return false;
	}

	outParty = party;
	outTarget = target;
	return true;
}

// C_PARTY_KICK: 파티장이 파티원을 내보냄 -> 대상에게 KICKED + "파티 없음", 남은 사람에게 S_PARTY_INFO (1명 남으면 해체)
//   검사는 CheckLeaderOnMember (자기 자신이면 SELF: 파티장이 나가려면 탈퇴를 쓰면 됨)
//   대상이 보낸 초대는 그대로 둠: 파티원은 초대를 못 보내서, 남아 있다면 파티에 들기 전에 보낸 "같이 파티를 만들자" 초대
void PartyQueue::HandleKick(uint64 id, uint64 targetId)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;		// 줄에 들어오기 전에 나감

	Party* party = nullptr;
	OnlinePlayer* target = nullptr;
	if (CheckLeaderOnMember(id, *player, targetId, "kick", party, target) == false)
		return;

	// 로그는 RemoveFromParty 전에: 해체되면 party가 가리키던 자리가 사라짐 -> 이 뒤로 party를 쓰지 않음
	LogLine() << "[Party] player " << targetId << " kicked from party " << party->partyId << " by " << id;
	RemoveFromParty(targetId, *target);
	SendResult(*target, Protocol::PARTY_RESULT_KICKED, id, player->name, 0);
	SendNoParty(*target);
}

// C_PARTY_SET_LEADER: 파티장을 다른 파티원에게 넘김 -> 파티원 전원에게 S_PARTY_INFO (leader_id만 바뀜, 순서 그대로)
//   예전 파티장이 보내 둔 초대는 그대로 둠: 수락 때 재검사(NOT_LEADER)에 걸려서 받은 사람은 CANCELED
//   위임은 파티를 지우지 않으므로 SetLeader 뒤에도 party를 써도 됨
void PartyQueue::HandleSetLeader(uint64 id, uint64 targetId)
{
	OnlinePlayer* player = Find(id);
	if (player == nullptr)
		return;		// 줄에 들어오기 전에 나감

	Party* party = nullptr;
	OnlinePlayer* target = nullptr;
	if (CheckLeaderOnMember(id, *player, targetId, "set leader", party, target) == false)
		return;

	_partyManager.SetLeader(*party, targetId);
	LogLine() << "[Party] party " << party->partyId << " leader " << id << " -> " << targetId;
	SendPartyInfo(*party);
}

// 초대 만료: 번호가 같은 초대가 아직 있으면 지우고 양쪽에 EXPIRED
//   이미 답했거나 새 초대로 바뀌었으면 TakeInvite가 false -> 아무것도 안 함
//   그사이 나간 사람은 Find가 못 찾아서 그 사람에게는 안 보냄
void PartyQueue::ExpireInvite(uint64 inviteeId, uint64 inviteId)
{
	PartyInvite invite;
	if (_partyManager.TakeInvite(inviteeId, inviteId, invite) == false)
		return;

	LogLine() << "[Party] invite " << inviteId << " expired";
	if (OnlinePlayer* inviter = Find(invite.inviterId))
		SendResult(*inviter, Protocol::PARTY_RESULT_EXPIRED, inviteeId, "", inviteId);
	if (OnlinePlayer* invitee = Find(inviteeId))
		SendResult(*invitee, Protocol::PARTY_RESULT_EXPIRED, invite.inviterId, "", inviteId);	// 이 번호의 팝업을 닫음
}

// 나가는 사람이 받은 초대 / 보낸 초대를 지우고 상대에게 CANCELED
//   만료 타이머는 그대로 둠: 나중에 울려도 TakeInvite가 번호를 못 찾아서 아무것도 안 함 (번호표)
void PartyQueue::CancelInvitesOf(uint64 id)
{
	xvector<PartyInvite> canceled;
	_partyManager.TakeInvitesOf(id, canceled);
	for (const PartyInvite& invite : canceled)
	{
		const uint64 otherId = (invite.inviterId == id) ? invite.inviteeId : invite.inviterId;
		LogLine() << "[Party] invite " << invite.inviteId << " canceled (player " << id << " left)";
		if (OnlinePlayer* other = Find(otherId))
			SendResult(*other, Protocol::PARTY_RESULT_CANCELED, id, "", invite.inviteId);	// 이름은 이미 팝업 / INVITE_SENT로 받음
	}
}

// 파티에서 빼기. 남은 사람 2명 이상: (파티장이 나갔으면 이어받고) 남은 전원에게 S_PARTY_INFO
//   1명만 남음: 해체 -> 그 사람에게 "파티 없음"
//   부르는 곳: 끊김(Logout), 탈퇴(HandleLeave), 강퇴(HandleKick)
void PartyQueue::RemoveFromParty(uint64 id, OnlinePlayer& player)
{
	Party* party = _partyManager.FindParty(player.partyId);
	if (party == nullptr)
		return;		// 파티 없음

	const uint64 partyId = party->partyId;
	_partyManager.RemoveMember(*party, id);
	player.partyId = 0;		// members와 같이 바꿈 (불변식)

	if (party->members.size() >= 2)
	{
		LogLine() << "[Party] party " << partyId << " left by " << id
			<< " (leader " << party->leaderId << ", members " << party->members.size() << ")";
		SendPartyInfo(*party);
		return;
	}

	// 해체: 남은 사람 id를 먼저 꺼내 둠 (DisbandParty 뒤에는 party가 가리키던 자리가 사라짐)
	const uint64 lastId = party->members.empty() ? 0 : party->members[0];
	_partyManager.DisbandParty(partyId);
	LogLine() << "[Party] party " << partyId << " disbanded";

	if (OnlinePlayer* last = Find(lastId))
	{
		last->partyId = 0;
		SendNoParty(*last);
	}
}

// S_PARTY_RESULT 한 명에게. 이름은 부르는 쪽이 정함 (모르거나 실으면 안 되면 "")
void PartyQueue::SendResult(OnlinePlayer& to, Protocol::PartyResult result, uint64 otherId, const string& otherName, uint64 inviteId)
{
	Protocol::S_PARTY_RESULT pkt;
	pkt.set_result(result);
	pkt.set_other_id(otherId);
	pkt.set_other_name(otherName);
	pkt.set_invite_id(inviteId);
	SendTo(to, ClientPacketHandler::MakeSendBuffer(pkt));
}

// S_PARTY_INFO: 목록 전체를 파티원 전원에게 (패킷 하나를 만들어 같은 버퍼를 여러 명에게)
//   members는 항상 접속 중 (끊기면 Logout에서 빠짐). 못 찾은 사람을 빼는 건 방어용
//   level은 보낸 순간의 값 (레벨업하면 UpdateLevel이 다시 보냄)
void PartyQueue::SendPartyInfo(const Party& party)
{
	Protocol::S_PARTY_INFO pkt;
	pkt.set_party_id(party.partyId);
	pkt.set_leader_id(party.leaderId);

	xvector<OnlinePlayer*> online;
	for (uint64 memberId : party.members)
	{
		OnlinePlayer* member = Find(memberId);
		if (member == nullptr)
			continue;
		Protocol::PartyMember* out = pkt.add_members();
		out->set_object_id(memberId);
		out->set_name(member->name);
		out->set_level(member->level);
		online.push_back(member);
	}

	SendBufferRef sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
	for (OnlinePlayer* member : online)
		SendTo(*member, sendBuffer);
}

// 파티 없음: party_id 0, 목록 비움 -> 클라는 이름표 색을 원래대로
void PartyQueue::SendNoParty(OnlinePlayer& to)
{
	Protocol::S_PARTY_INFO pkt;
	pkt.set_party_id(0);
	SendTo(to, ClientPacketHandler::MakeSendBuffer(pkt));
}

// 바로 보냄 (Room처럼 틱 끝에 모으지 않음: 파티 패킷은 드물고 이 줄에는 틱이 없음)
//   Send는 여러 스레드에서 불러도 됨: Room이 같은 세션에 PushSend 중이어도 세션 안의 락이 순서를 지킴
void PartyQueue::SendTo(OnlinePlayer& to, SendBufferRef sendBuffer)
{
	if (GameSessionRef session = to.session.lock())
		session->Send(sendBuffer);
}

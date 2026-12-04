#pragma once

// 파티 초대 하나. 받은 사람 한 명에 하나만 (다른 초대를 받는 중이면 TARGET_BUSY)
struct PartyInvite
{
	uint64	inviteId = 0;	// 번호표 (1, 2, 3 ... 다시 쓰지 않음)
	uint64	inviterId = 0;
	uint64	inviteeId = 0;
};

// 파티 하나. 파티원은 object id로만 (Player는 Room이 들고 있음)
struct Party
{
	uint64			partyId = 0;
	uint64			leaderId = 0;
	xvector<uint64>	members;	// 들어온 순서 (members[0] = 가장 오래된 사람). 파티장이 나가면 members[0]이 이어받음
};

// 파티 자료 + 규칙 (초대 목록, 파티 목록)
//   JobQueue가 아님: Room이 멤버로 들고 Room 줄 안에서만 부름 -> 락 없음
//   플레이어 찾기, 패킷 보내기는 Room이 함. 여기는 id만 다룸
//   (방이 여러 개가 되면 이 클래스를 따로 JobQueue로 옮기기 쉽게)
class PartyManager
{
public:
	static constexpr int32	MAX_MEMBERS = 4;

	// 이 사람이 받은 초대. 없으면 nullptr
	//   돌려준 포인터는 바로 쓰고 버림 (다음 AddInvite에서 map이 늘어나면 가리키던 자리가 무효가 될 수 있음)
	const PartyInvite*	FindInviteFor(uint64 inviteeId) const;

	// 초대 저장 + 번호표 반환. 받은 초대가 없는 사람에게만 (Room이 FindInviteFor로 먼저 확인)
	uint64	AddInvite(uint64 inviterId, uint64 inviteeId);

	// 이 번호의 초대를 꺼냄: 목록에서 지우고 out에 복사. 없거나 번호가 다르면 false (out은 그대로)
	//   번호를 비교하는 이유: 옛 만료 타이머 / 옛 팝업 답장이 그사이 새로 온 초대를 지우지 않게
	bool	TakeInvite(uint64 inviteeId, uint64 inviteId, PartyInvite& out);

	// 나갈 때: 이 사람이 받은 초대 + 보낸 초대를 모두 꺼냄 (목록에서 지우고 out에 붙임)
	void	TakeInvitesOf(uint64 playerId, xvector<PartyInvite>& out);

	// 파티. 돌려준 Party* / Party&도 바로 쓰고 버림 (다음 CreateParty에서 map이 늘어나면 무효가 될 수 있음)
	Party*	FindParty(uint64 partyId);		// 없으면 nullptr (partyId 0 = "파티 없음"도 nullptr: 번호는 1부터)
	Party&	CreateParty(uint64 leaderId);	// 새 파티 (파티장 = leaderId, members = [leaderId])
	void	AddMember(Party& party, uint64 playerId);
	// 파티에서 뺌. 파티장이 빠지면 남은 사람 중 가장 먼저 들어온 사람(members[0])이 파티장
	void	RemoveMember(Party& party, uint64 playerId);
	// 파티장 바꾸기 (위임). playerId는 이 파티의 파티원이어야 함 (Room이 확인)
	void	SetLeader(Party& party, uint64 playerId);
	// 파티를 지움. 이 뒤로는 그 파티의 Party& / Party*를 쓰면 안 됨 (가리키던 자리가 사라짐)
	void	DisbandParty(uint64 partyId);
	bool	IsFull(const Party& party) const { return static_cast<int32>(party.members.size()) >= MAX_MEMBERS; }

private:
	xunordered_map<uint64, PartyInvite>	_invites;	// 받은 사람 id -> 초대
	uint64	_nextInviteId = 1;
	xunordered_map<uint64, Party>		_parties;	// partyId -> Party
	uint64	_nextPartyId = 1;
};

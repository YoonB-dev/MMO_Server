#pragma once
#include "JobQueue.h"
#include "Party.h"		// PartyManager를 멤버로 (값으로) 들고 있어서 크기를 알아야 함 -> 이름만 선언으로는 안 됨
#include "Enum.pb.h"	// Protocol::PartyResult

// 파티 전용 줄. 서버에 하나 -> 파티원이 어느 방(채널, 던전)에 있든 파티 일은 여기서 한 줄로 처리
//   Player를 들고 있지 않음: Player의 값은 그 방의 줄에서 계속 바뀌어서 여기서 같이 읽으면 데이터 경쟁
//     -> 필요한 것만 복사해서 들고 있음 (이름은 게임 중 안 바뀜, 레벨은 바뀌면 방이 UpdateLevel로 알려 줌)
//   방향은 항상 방 -> 파티 줄. 서로 DoAsync로 넘기기만 하고 기다리지 않음 -> 데드락 없음
//   흐름은 PartyQueue.cpp 맨 위, 규칙(초대 / 파티 목록)은 Party.h
class PartyQueue : public JobQueue
{
	static constexpr int64	INVITE_COOLDOWN_US = 1'000'000;			// 1초에 한 번 초대
	static constexpr uint64	DEFAULT_INVITE_EXPIRE_MS = 30'000;		// 답 없으면 30초 뒤 만료

	// 접속 중인 플레이어 하나 (파티가 없는 사람도). 키는 object id
	struct OnlinePlayer
	{
		string	name;
		int32	level = 1;
		uint64	partyId = 0;				// 0 = 파티 없음. _partyManager의 members와 항상 같이 바꿈
		int64	inviteReadyUs = 0;			// 이 시각(NowUs)부터 다시 초대 가능 (연타 방지). 0 = 바로 가능
		weak_ptr<GameSession>	session;	// 패킷 보낼 곳. weak: 끊긴 세션을 붙잡아 두지 않음
	};

public:
	void	SetInviteExpire(uint64 seconds);	// main에서 한 번 (워커가 뜨기 전), 0이면 기본 30초 그대로

	// 접속 / 끊김. 방의 입장 / 퇴장이 아님 -> 방을 옮겨도 파티는 그대로
	void	Login(uint64 id, string name, int32 level, GameSessionRef session);	// DB 줄 (SetPlayer보다 먼저)
	void	Logout(uint64 id);													// 걸린 초대 취소 + 파티에서 빠짐
	void	UpdateLevel(uint64 id, int32 level);								// 방 줄 (레벨업)

	// 패킷. 초대만 방을 거침 (보이는 사람인지는 방만 앎), 나머지는 핸들러가 바로
	void	HandleInvite(uint64 id, uint64 targetId, bool visible);		// C_PARTY_INVITE
	void	HandleInviteReply(uint64 id, uint64 inviteId, bool accept);	// C_PARTY_INVITE_REPLY
	void	HandleLeave(uint64 id);										// C_PARTY_LEAVE
	void	HandleKick(uint64 id, uint64 targetId);						// C_PARTY_KICK
	void	HandleSetLeader(uint64 id, uint64 targetId);				// C_PARTY_SET_LEADER

private:
	OnlinePlayer*	Find(uint64 id);	// 없으면 nullptr (끊김). 돌려준 포인터는 그 사람이 Logout할 때까지 유효

	void	ExpireInvite(uint64 inviteeId, uint64 inviteId);	// 초대 만료 (HandleInvite의 DoTimer)
	void	CancelInvitesOf(uint64 id);							// 받은 / 보낸 초대 취소 -> 상대에게 CANCELED
	void	RemoveFromParty(uint64 id, OnlinePlayer& player);	// 파티에서 빼기 (끊김, 탈퇴, 강퇴)
	// 파티장이 파티원에게 하는 일(강퇴, 위임)의 공통 검사. 거절이면 응답까지 보내고 false
	bool	CheckLeaderOnMember(uint64 id, OnlinePlayer& player, uint64 targetId, const char* action, Party*& outParty, OnlinePlayer*& outTarget);

	void	SendResult(OnlinePlayer& to, Protocol::PartyResult result, uint64 otherId, const string& otherName, uint64 inviteId);	// S_PARTY_RESULT 한 명에게
	void	SendPartyInfo(const Party& party);		// S_PARTY_INFO: 목록 전체를 파티원 전원에게
	void	SendNoParty(OnlinePlayer& to);			// S_PARTY_INFO{party_id 0}: "파티 없음"
	void	SendTo(OnlinePlayer& to, SendBufferRef sendBuffer);

	// 전부 이 줄 안에서만 -> 락 없음
	xunordered_map<uint64, OnlinePlayer>	_players;
	PartyManager	_partyManager;		// 초대 목록, 파티 목록 (id만 다룸)
	uint64			_inviteExpireMs = DEFAULT_INVITE_EXPIRE_MS;	// --party-invite-expire-sec (테스트에서 짧게)
};

extern shared_ptr<PartyQueue> GPartyQueue;

#pragma once
#include "Session.h"
#include "AuthClient.h"	// LoginInfo (GLogins)

// 더미 클라이언트 쪽 서버 연결 하나
class ServerSession : public PacketSession
{
public:
	ServerSession();

	int32 GetClientId() const { return _clientId; }

	virtual void OnConnected() override;
	virtual void OnDisconnected() override;
	virtual void OnRecvPacket(BYTE* buffer, int32 len) override;
	virtual void OnSend(int32 len) override;

public:
	// 이 세션의 패킷 핸들러에서만 접근 (한 세션의 recv는 한 번에 하나씩 처리되므로 락 없음)
	uint64	myId = 0;				// S_ENTER_GAME으로 받은 내 캐릭터 id
	int64	enterSentUs = 0;		// C_ENTER_GAME을 보낸 시각 (NowUs). S_ENTER_GAME을 받으면 빼서 입장 지연(enter_ms)
									//   OnConnected가 쓰고 RegisterRecv 뒤의 수신 핸들러가 읽음 -> 순서가 보장돼서 락 없음
	uint64	moveStartTick = 0;		// --move-test: 내가 처음 MOVING으로 찍힌 server_tick
	bool	moveStopSent = false;	// --move-test: 멈춤 입력을 보냈는지
	set<uint64>	monsterIds;			// S_SPAWN으로 받은 몬스터 id, S_DIE로 빠짐 (S_MOVE에서 플레이어/몬스터 항목 구분용)
	float	myX = 0.f;				// 내 캐릭터의 마지막으로 받은 위치 (S_ENTER_GAME, 내 S_MOVE 항목)
	float	myZ = 0.f;
	uint64	chaseTargetId = 0;		// --chase-test: 쫓아갈 몬스터 id (0 = 아직 안 고름)
	float	chaseTargetX = 0.f;		// --chase-test: 그 몬스터의 마지막으로 받은 위치
	float	chaseTargetZ = 0.f;
	uint32	chaseSeq = 0;			// --chase-test: 보낸 이동 입력 번호
	bool	chaseStopSent = false;	// --chase-test: 5m 안에 들어와서 멈춤 입력을 보냈는지
	bool	chaseDone = false;		// --chase-test: 결과를 출력했는지
	bool	turnStrafeSent = false;	// --turn-test: 옆으로 피하는 입력을 보냈는지
	int32	lastTargetState = 0;	// --turn-test: 타겟 몬스터의 직전 항목 MoveState (MOVING -> MOVING 구분용)
	bool	attackBurstSent = false;	// --attack-test: 검증용 공격 묶음을 보냈는지 (이후 S_PING마다 자동 공격)
	int64	lastSkillUs = 0;		// --attack-test: 마지막으로 내 스킬이 확정된(S_SKILL) 시각. 클라 쪽 쿨타임 계산용
	int32	autoAttackCount = 0;	// --attack-test: 보낸 자동 공격 수 (0: 먼 몬스터, 1: 허공, 이후: 타겟)
	bool	rangedShotSent = false;	// --ranged-test: 원거리 스킬을 보냈는지
	bool	dodgeSent = false;		// --dodge-test: 몬스터 예고를 보고 피하는 입력을 보냈는지
	bool	chatReplied = false;	// --chat-reply: 답장을 보냈는지 (한 번만)
	std::map<int32, std::pair<int32, int32>>	slots;	// 내 인벤토리: 칸 -> (아이템, 개수). 서버가 보낸 칸 패킷으로만 바꿈
	bool	moveItemTestSent = false;	// --move-item-test: 옮기기 묶음을 보냈는지 (한 번만)
	float	botTargetX = 0.f;		// --bot: 지금 걸어가는 목표 지점
	float	botTargetZ = 0.f;
	int64	botPickUs = 0;			// --bot: 목표를 고른 시각 (오래 못 가면 새로 고름). --bot-attack에서는 보스 쪽으로 방향을 다시 잡은 시각
	uint64	botBossId = 0;			// --bot-attack: 때릴 보스 id (S_SPAWN 몬스터 중 HP가 가장 큰 것, 0 = 아직 없음)
	int32	botBossHp = 0;			// --bot-attack: 그 보스를 고를 때의 HP (더 큰 몬스터가 보이면 바꿈)
	float	botBossX = 0.f;			// --bot-attack: 보스의 마지막으로 받은 위치
	float	botBossZ = 0.f;
	float	botSpotX = 0.f;			// --bot-attack: 보스 기준 내 자리 (처음 한 번 무작위로. 모두가 한 점에 겹치지 않게)
	float	botSpotZ = 0.f;
	bool	botStopped = false;		// --bot-attack: 사거리 안이라 멈춤 입력을 보냈는지
	int64	botAttackUs = 0;		// --bot-attack: 마지막으로 공격을 보낸 시각
	set<uint64>		partySeen;			// --party-invite / --party-reject-test: 한 번이라도 본 다른 플레이어 (같은 사람을 두 번 줄 세우지 않게)
	deque<uint64>	partyInviteQueue;	// --party-invite: 아직 초대 안 한 다른 플레이어 (S_SPAWN 순서)
	int64			partyInviteUs = 0;	// --party-invite: 마지막으로 초대를 보낸 시각 (서버 쿨타임 1초보다 넉넉히 1.5초 간격)
	bool			partyRejectSent = false;	// --party-reject-test: 거절 묶음을 보냈는지 (한 번만)
	uint64			partyId = 0;		// S_PARTY_INFO로 받은 내 파티 (0 = 없음). --party-invite-in-party가 봄
	bool			partyLeaveSent = false;	// --party-leave-at: 탈퇴를 보냈는지 (한 번만)
	bool			partyKickSent = false;	// --party-kick-at: 강퇴 요청 묶음을 보냈는지 (한 번만)
	bool			partyLeadSent = false;	// --party-lead-at: 위임 요청 묶음을 보냈는지 (한 번만)
	bool			changeChannelSent = false;	// --change-channel: 채널 옮기기를 보냈는지 (한 번만)
	int32			channel = 0;		// S_CHANGE_ROOM으로 받은 지금 채널 (0 = 아직 모름)
	int32			homeChannel = 0;	// --change-channel-return: 처음 들어간 채널 (NOT_FOUND 답으로 알게 됨)

private:
	int32 _clientId = 0;	// 이 프로세스 안에서 1, 2, 3 ... (로그 구분용)
};

// main에서 접속 전에 한 번 정하고 이후 읽기만 함
extern bool GInputTest;	// --input-test: 입장하면 검증용 입력 묶음을 한 번 보냄
extern bool GMoveTest;	// --move-test: 입장하면 오른쪽으로 약 1초 이동 후 멈추고 결과 판정
extern bool GMonsterLog;	// --monster-log: S_MOVE의 몬스터 항목을 한 줄씩 출력
extern bool GChaseTest;	// --chase-test: 가장 가까운 몬스터 쪽으로 걸어가서, 몬스터가 쫓아와 멈추는지 판정
extern bool GTurnTest;	// --turn-test: chase-test 후 옆으로 피하면서, 몬스터 방향이 꺾일 때 바로 오는 S_MOVE 확인
extern bool GFleeTest;	// --flee-test: chase-test 후 몬스터 반대 방향으로 도망 (몬스터 복귀 확인용)
extern bool GAttackTest;	// --attack-test: chase-test 후 앞에 멈춘 몬스터를 공격 (검증용 묶음 + 1초마다 기본 공격)
extern bool GRangedTest;	// --ranged-test: 몬스터에게서 10m 떨어진 곳에 멈춰 원거리 스킬 (어그로, MP 확인용)
extern bool GDodgeTest;	// --dodge-test: chase-test 후 나를 노린 몬스터 예고 공격을 보고 반대로 달려서 피함
extern bool GDeathTest;	// --death-test: chase-test 후 몬스터에게 맞아 죽으면, 죽은 상태에서 이동/공격을 보냄 (거절 확인)
extern bool GChatTest;	// --chat-test: 입장 후 거절될 채팅 3개(빈 문자열, 101글자, 줄바꿈) + 주변 "hello" + 바로 방 "again"(쿨타임 거절)
extern bool GChatReply;	// --chat-reply: 다른 사람의 주변 채팅을 처음 받으면 방 전체로 "reply"
extern bool GPartyInvite;		// --party-invite: S_SPAWN으로 본 다른 플레이어를 S_PING마다 한 명씩 초대 (1.5초 간격)
extern bool GPartyRejectTest;	// --party-reject-test: 처음 본 다른 플레이어 X로 자기 자신 / 없는 id / X / 바로 X 또 (SELF, NOT_FOUND, SENT, COOLDOWN)
extern bool GPartyInviteInParty;	// --party-invite-in-party: --party-invite와 같지만 내가 파티에 들어간 뒤에만 보냄 (파티원 초대 = NOT_LEADER 확인용)
// --party-reply: 초대 팝업(S_PARTY_INVITE)을 받으면 바로 할 답 (None = 답 안 함 -> 만료)
enum class PartyReply { None, Accept, Decline };
extern PartyReply GPartyReply;
extern int32 GPartyLeaveAt;		// --party-leave-at N: S_PARTY_INFO의 파티가 N명 이상이 되면 한 번 탈퇴 (0 = 안 함)
extern int32 GPartyKickAt;		// --party-kick-at N: 파티가 N명 이상이 되면 한 번 강퇴 요청 묶음 (자기 자신, 없는 id, 마지막 파티원. 0 = 안 함)
extern int32 GPartyLeadAt;		// --party-lead-at N: 파티가 N명 이상이 되면 한 번 위임 요청 묶음 (자기 자신, 없는 id, 마지막 파티원. 0 = 안 함)
extern int32 GChangeChannel;			// --change-channel N: 한 번 없는 채널 -> N번 채널로 옮기기 요청 (0 = 안 함)
extern int32 GChangeChannelAtParty;	// --change-channel-at-party M: 입장할 때 말고 파티가 M명 이상이 됐을 때 옮김 (0 = 입장할 때)
extern bool GChangeChannelReturn;	// --change-channel-return: 옮긴 뒤 S_PING(1초)마다 처음 채널로 돌아가기 요청 (5초 동안 COOLDOWN, 그 뒤 SUCCESS)
extern bool GChangeChannelQuit;		// --change-channel-quit: --change-channel을 보내자마자 끊음 (서버 방 줄에 [옮기기] -> [퇴장]이 같이 서게)
extern bool GPickupTest;	// --pickup-test: S_PING(1초)마다 C_PICKUP (서버가 주울 게 있으면 가장 가까운 것을 줌)
extern bool GMoveItemTest;	// --move-item-test: 인벤토리에 젤리 50/10, 검 2개가 생기면 옮기기 / 바꾸기 / 합치기 / 거절 3종을 보냄
extern bool GBot;		// --bot: 부하 테스트용. ±GBotArea 안의 무작위 지점을 계속 돌아다니고, 받은 패킷마다 찍는 로그는 끔
extern float GBotArea;	// --area: 봇이 돌아다니는 범위 (m, 기본 100 = 서버 월드 200x200 전체)
extern bool GBotAttack;	// --bot-attack: 봇이 보스(HP가 가장 큰 몬스터)에게 가서 멈추고 기본 공격을 계속 함 (보스전 부하 테스트)
extern std::vector<LoginInfo> GLogins;	// 클라 번호 순서의 입장 정보 (토큰 + 캐릭터, [0] = Client 1)

int64 NowUs();

// 여러 IOCP 스레드가 동시에 출력해도 줄이 섞이지 않게, 완성된 한 줄을 락 안에서 한 번에 출력
void Log(const string& line);
void Log(int32 clientId, const string& message);	// "[Client 2] message"

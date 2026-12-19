#include "pch.h"
#include "Service.h"
#include "ThreadManager.h"
#include "ServerSession.h"
#include "ServerPacketHandler.h"
#include "AuthClient.h"

// 접속 확인용 더미 클라이언트: N명이 아웃게임 서버에 로그인 -> 게임 서버에 접속해서 토큰으로 입장하고, 1초마다 C_PING -> S_PING 왕복 시간 출력
//   DummyClient.exe [--count N] [--ip 127.0.0.1] [--port 7777] [--account-prefix dummy] [--auth-host localhost] [--auth-port 7100] [--token T] [--character-id N] [--no-ping] [--input-test] [--move-test] [--monster-log] [--chase-test] [--turn-test] [--flee-test] [--attack-test] [--ranged-test] [--dodge-test] [--death-test] [--chat-test] [--chat-reply] [--pickup-test] [--move-item-test] [--party-invite] [--party-reject-test] [--party-invite-in-party] [--party-reply accept|decline] [--party-leave-at N] [--party-kick-at N] [--party-lead-at N] [--change-channel N] [--change-channel-at-party M] [--change-channel-return] [--change-channel-quit] [--bot] [--bot-attack] [--area M]
//   부하 테스트(Test/Load/Run-Load.ps1)는 --bot --area 100 --no-ping (보스전은 -Boss -> --bot-attack 추가)
//   인자 없이 실행하면 3명, 127.0.0.1:7777, ping 사용 (Test/Run-Test.ps1에서 옵션을 넘겨서 사용)
static const int32 IOCP_THREAD_COUNT = 2;

struct ClientOptions
{
	wstring	ip = L"127.0.0.1";
	uint16	port = 7777;
	int32	count = 3;
	string	accountPrefix = "dummy";	// 계정 이름 = prefix_1, prefix_2 ... (없으면 가입부터)
	wstring	authHost = L"localhost";	// 아웃게임 서버 (개발 인증서가 localhost용이라 IP가 아니라 이름)
	uint16	authPort = 7100;
	bool	useToken = false;			// --token을 줬으면 로그인 없이 모든 클라가 token을 그대로 보냄 (토큰 공격 테스트용, 빈 값도 가능)
	string	token;
	int64	characterId = 0;			// --token과 같이 쓰는 입장 캐릭터 (--character-id). 로그인할 때는 로비 목록의 첫 캐릭터
	bool	ping = true;
	bool	inputTest = false;	// 입장 후 검증용 이동 입력 묶음 전송
	bool	moveTest = false;	// 입장 후 오른쪽 이동 -> 멈춤 -> 위치 판정
	bool	monsterLog = false;	// S_MOVE의 몬스터 항목 출력
	bool	chaseTest = false;	// 가장 가까운 몬스터 쪽으로 걸어가서 추적 판정
	bool	turnTest = false;	// chaseTest 후 옆으로 피하면서 꺾임 전송 확인
	bool	fleeTest = false;	// chaseTest 후 반대 방향으로 도망 (몬스터 복귀 확인)
	bool	attackTest = false;	// chaseTest 후 앞에 멈춘 몬스터 공격 (ping이 켜져 있어야 1초마다 공격)
	bool	rangedTest = false;	// 몬스터에게서 10m 떨어진 곳에 멈춰 원거리 스킬 (타겟 고르기/조준은 chaseTest 것을 씀)
	bool	dodgeTest = false;	// chaseTest 후 나를 노린 몬스터 예고 공격을 보고 반대로 달려서 피함
	bool	deathTest = false;	// chaseTest 후 맞아 죽으면, 죽은 상태에서 이동/공격을 보냄
	bool	chatTest = false;	// 입장 후 거절될 채팅 3개 + 주변 채팅 + 바로 방 채팅(쿨타임 거절)
	bool	chatReply = false;	// 다른 사람의 주변 채팅을 처음 받으면 방 전체로 답장
	bool	pickupTest = false;	// S_PING(1초)마다 줍기 키 (C_PICKUP)
	bool	moveItemTest = false;	// 인벤토리에 젤리 50/10, 검 2개가 생기면 칸 옮기기 묶음 (C_MOVE_ITEM)
	bool	partyInvite = false;	// S_SPAWN으로 본 다른 플레이어를 S_PING마다 한 명씩 파티 초대 (1.5초 간격)
	bool	partyRejectTest = false;	// 처음 본 다른 플레이어로 거절될 파티 초대 묶음 (자기 자신, 없는 id, 쿨타임)
	bool	partyInviteInParty = false;	// partyInvite와 같지만 내가 파티에 들어간 뒤에만 보냄
	PartyReply	partyReply = PartyReply::None;	// 초대 팝업을 받으면 바로 수락 / 거절 (없으면 답 안 함)
	int32	partyLeaveAt = 0;	// 파티가 이 인원 이상이 되면 한 번 탈퇴 (0 = 안 함)
	int32	partyKickAt = 0;	// 파티가 이 인원 이상이 되면 한 번 강퇴 요청 묶음 (0 = 안 함)
	int32	partyLeadAt = 0;	// 파티가 이 인원 이상이 되면 한 번 위임 요청 묶음 (0 = 안 함)
	int32	changeChannel = 0;	// 옮겨 갈 채널 번호 (0 = 안 함). 입장하면 없는 채널 -> 이 채널 순서로 한 번
	int32	changeChannelAtParty = 0;	// 입장할 때 말고 파티가 이 인원 이상이 됐을 때 옮김 (0 = 입장할 때)
	bool	changeChannelReturn = false;	// 옮긴 뒤 S_PING(1초)마다 원래 채널로 돌아가기 요청 (돌아갈 때까지)
	bool	changeChannelQuit = false;	// 채널 옮기기를 보내자마자 끊음 (옮기는 순간의 끊김 확인용)
	bool	bot = false;		// 부하 테스트: 무작위 지점을 계속 돌아다님 + 패킷마다 찍는 로그 끔
	bool	botAttack = false;	// 보스전 부하 테스트: 봇이 보스에게 가서 멈추고 계속 기본 공격 (--bot도 같이 켜짐)
	float	area = 100.f;		// 봇이 돌아다니는 범위 ±area (m)
};

ClientOptions ParseOptions(int argc, char* argv[])
{
	ClientOptions options;

	// argv[0]은 실행 파일 경로라서 1부터
	for (int32 i = 1; i < argc; i++)
	{
		const string arg = argv[i];
		const bool hasValue = (i + 1 < argc);

		if (arg == "--count" && hasValue)
			options.count = ::atoi(argv[++i]);
		else if (arg == "--port" && hasValue)
			options.port = static_cast<uint16>(::atoi(argv[++i]));
		else if (arg == "--ip" && hasValue)
		{
			const string ip = argv[++i];
			options.ip.assign(ip.begin(), ip.end());	// IP는 ASCII라 한 글자씩 wchar로 옮겨도 됨
		}
		else if (arg == "--account-prefix" && hasValue)
			options.accountPrefix = argv[++i];
		else if (arg == "--auth-host" && hasValue)
		{
			const string host = argv[++i];
			options.authHost.assign(host.begin(), host.end());	// 호스트 이름도 ASCII
		}
		else if (arg == "--auth-port" && hasValue)
			options.authPort = static_cast<uint16>(::atoi(argv[++i]));
		else if (arg == "--token" && hasValue)
		{
			options.useToken = true;
			options.token = argv[++i];
		}
		else if (arg == "--character-id" && hasValue)
			options.characterId = ::_atoi64(argv[++i]);
		else if (arg == "--no-ping")
			options.ping = false;
		else if (arg == "--input-test")
			options.inputTest = true;
		else if (arg == "--move-test")
			options.moveTest = true;
		else if (arg == "--monster-log")
			options.monsterLog = true;
		else if (arg == "--chase-test")
			options.chaseTest = true;
		else if (arg == "--turn-test")
			options.turnTest = true;
		else if (arg == "--flee-test")
			options.fleeTest = true;
		else if (arg == "--attack-test")
			options.attackTest = true;
		else if (arg == "--ranged-test")
			options.rangedTest = true;
		else if (arg == "--dodge-test")
			options.dodgeTest = true;
		else if (arg == "--death-test")
			options.deathTest = true;
		else if (arg == "--chat-test")
			options.chatTest = true;
		else if (arg == "--chat-reply")
			options.chatReply = true;
		else if (arg == "--pickup-test")
			options.pickupTest = true;
		else if (arg == "--move-item-test")
			options.moveItemTest = true;
		else if (arg == "--party-invite")
			options.partyInvite = true;
		else if (arg == "--party-reject-test")
			options.partyRejectTest = true;
		else if (arg == "--party-invite-in-party")
			options.partyInviteInParty = true;
		else if (arg == "--party-reply" && hasValue)
		{
			const string value = argv[++i];
			if (value == "accept")
				options.partyReply = PartyReply::Accept;
			else if (value == "decline")
				options.partyReply = PartyReply::Decline;
			else
				Log("[Client] Unknown --party-reply: " + value + " (accept | decline)");
		}
		else if (arg == "--party-leave-at" && hasValue)
			options.partyLeaveAt = ::atoi(argv[++i]);
		else if (arg == "--party-kick-at" && hasValue)
			options.partyKickAt = ::atoi(argv[++i]);
		else if (arg == "--party-lead-at" && hasValue)
			options.partyLeadAt = ::atoi(argv[++i]);
		else if (arg == "--change-channel" && hasValue)
			options.changeChannel = ::atoi(argv[++i]);
		else if (arg == "--change-channel-at-party" && hasValue)
			options.changeChannelAtParty = ::atoi(argv[++i]);
		else if (arg == "--change-channel-return")
			options.changeChannelReturn = true;
		else if (arg == "--change-channel-quit")
			options.changeChannelQuit = true;
		else if (arg == "--bot")
			options.bot = true;
		else if (arg == "--bot-attack")
			options.botAttack = true;
		else if (arg == "--area" && hasValue)
			options.area = static_cast<float>(::atof(argv[++i]));
		else
			Log("[Client] Unknown option: " + arg);
	}

	return options;
}

int main(int argc, char* argv[])
{
	::SetConsoleOutputCP(CP_UTF8);

	const ClientOptions options = ParseOptions(argc, argv);
	GInputTest = options.inputTest;
	GMoveTest = options.moveTest;
	GMonsterLog = options.monsterLog;
	// turn/flee/attack/dodge/death-test는 chase-test 과정을 먼저 거침, ranged-test는 타겟 고르기/조준만 같이 씀
	GChaseTest = options.chaseTest || options.turnTest || options.fleeTest || options.attackTest || options.rangedTest
		|| options.dodgeTest || options.deathTest;
	GTurnTest = options.turnTest;
	GFleeTest = options.fleeTest;
	GAttackTest = options.attackTest;
	GRangedTest = options.rangedTest;
	GDodgeTest = options.dodgeTest;
	GDeathTest = options.deathTest;
	GChatTest = options.chatTest;
	GChatReply = options.chatReply;
	GPickupTest = options.pickupTest;
	GMoveItemTest = options.moveItemTest;
	GPartyInvite = options.partyInvite || options.partyInviteInParty;	// in-party도 초대 줄은 같은 것을 씀
	GPartyRejectTest = options.partyRejectTest;
	GPartyInviteInParty = options.partyInviteInParty;
	GPartyReply = options.partyReply;
	GPartyLeaveAt = options.partyLeaveAt;
	GPartyKickAt = options.partyKickAt;
	GPartyLeadAt = options.partyLeadAt;
	GChangeChannel = options.changeChannel;
	GChangeChannelAtParty = options.changeChannelAtParty;
	GChangeChannelReturn = options.changeChannelReturn;
	GChangeChannelQuit = options.changeChannelQuit;
	GBot = options.bot || options.botAttack;	// 보스 공격 봇도 봇 (로그 끔, 보스를 못 봤을 때는 돌아다님)
	GBotArea = options.area;
	GBotAttack = options.botAttack;

	this_thread::sleep_for(1s); // 같이 실행할 때 서버가 먼저 열리도록 잠깐 대기

	// 입장 토큰 준비 (접속 전에 전부 끝냄 -> OnConnected에서는 읽기만 하므로 락 없음)
	if (options.useToken)
	{
		GLogins.assign(options.count, LoginInfo{ options.token, options.characterId });
		Log("[Client] Using the given token for all " + to_string(options.count) + " client(s), character " + to_string(options.characterId));
	}
	else
	{
		GLogins = LoginAll(options.authHost, options.authPort, options.accountPrefix, options.count);
		for (const LoginInfo& login : GLogins)
		{
			if (login.token.empty())
			{
				Log("[Client] Login failed (is OutGameServer running on port " + to_string(options.authPort) + "?)");
				return -1;
			}
		}
		Log("[Client] Logged in " + to_string(options.count) + " account(s) as " + options.accountPrefix + "_N");
	}

	ServerPacketHandler::Init();

	ClientServiceRef service = MakeShared<ClientService>(
		NetAddress(options.ip, options.port),
		MakeShared<IocpCore>(),
		MakeShared<ServerSession>,
		options.count);

	if (service->Start() == false)
	{
		Log("[Client] Failed to start client service");
		return -1;
	}

	for (int32 i = 0; i < IOCP_THREAD_COUNT; i++)
	{
		GThreadManager->Launch([service]()
			{
				while (true)
				{
					service->GetIocpCore()->Dispatch();
				}
			});
	}

	while (true)
	{
		this_thread::sleep_for(1s);

		if (options.ping == false)
			continue;

		Protocol::C_PING pingPkt;
		pingPkt.set_client_time_us(NowUs());
		service->Brodcast(ServerPacketHandler::MakeSendBuffer(pingPkt));
	}

	GThreadManager->Join();
}

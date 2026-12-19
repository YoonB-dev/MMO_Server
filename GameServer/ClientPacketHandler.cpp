#include "pch.h"
#include "ClientPacketHandler.h"
#include "GameSession.h"
#include "Player.h"
#include "Room.h"
#include "JwtVerifier.h"
#include "DBQueue.h"
#include "PartyQueue.h"

// ClientPacketHandler.h는 빌드할 때마다 Protocol.proto에서 생성된다 (Common/protoc-21.12-win64/bin/GenPackets.bat)
//   -> C_로 시작하는 패킷을 proto에 추가하면 여기에 Handle_C_XXX를 만들어야 링크된다
// 핸들러는 IOCP 워커 스레드에서 동시에 실행됨 -> 게임 상태는 직접 만지지 않고 플레이어가 있는 방의 줄(DoAsyncInRoom)이나 파티 줄(DoAsyncInParty)로 넘김
PacketHandleFunc GPacketHandler[UINT16_MAX];

// 입장한 플레이어의 요청을 그 플레이어가 지금 있는 방의 줄로 넘김 (게임 상태를 만지는 핸들러 공통 입구)
//   입장 전이면(플레이어 없음) false. 방이 없으면(사라진 방으로 늦게 온 패킷) 버림
//   func: Room의 멤버 함수, args: 그 함수의 PlayerRef 뒤 인자들 (JobQueue::DoAsync와 같은 모양)
//   Args는 func의 타입과 넘긴 인자 양쪽에서 정해짐 -> 개수나 타입이 틀리면 빌드에서 걸림
template<typename... Args>
static bool DoAsyncInRoom(PacketSessionRef& session, void(Room::*func)(PlayerRef, Args...), Args... args)
{
	PlayerRef player = static_pointer_cast<GameSession>(session)->GetPlayer();
	if (player == nullptr)
		return false;	// 아직 입장 안 한 세션
	RoomRef room = player->GetRoom();
	if (room == nullptr)
		return false;
	room->DoAsync(func, player, std::move(args)...);	// args를 펼쳐서 하나씩 move (문자열 등을 Job으로 복사 없이)
	return true;
}

// 파티 요청을 파티 줄로 넘김 (DoAsyncInRoom과 같은 모양). 방을 거치지 않음 -> 어느 방에 있든, 방을 옮기는 중이든 처리됨
//   Player가 아니라 id만 넘김: 파티 줄은 Player를 만지지 않음 (id는 생성 뒤 안 바뀌어서 여기서 읽어도 안전)
template<typename... Args>
static bool DoAsyncInParty(PacketSessionRef& session, void(PartyQueue::*func)(uint64, Args...), Args... args)
{
	PlayerRef player = static_pointer_cast<GameSession>(session)->GetPlayer();
	if (player == nullptr)
		return false;	// 아직 입장 안 한 세션
	GPartyQueue->DoAsync(func, player->GetObjectId(), std::move(args)...);
	return true;
}

bool Handle_INVALID(PacketSessionRef& session, BYTE* buffer, int32 len)
{
	PacketHeader* header = reinterpret_cast<PacketHeader*>(buffer);
	LogLine() << "Invalid packet received - ID: " << header->id << ", Size: " << header->size;
	return false;
}

bool Handle_C_PING(PacketSessionRef& session, Protocol::C_PING& pkt)
{
	Protocol::S_PING pongPkt;
	pongPkt.set_client_time_us(pkt.client_time_us());
	session->Send(ClientPacketHandler::MakeSendBuffer(pongPkt));
	return true;
}

// 입장: 토큰 검증(여기, 계산만) -> 캐릭터 불러오기(DB 큐) -> 입장(Room 줄)
//   실패해도 연결은 끊지 않음 (클라가 토큰을 갱신해서 다시 보낼 수 있게)
bool Handle_C_ENTER_GAME(PacketSessionRef& session, Protocol::C_ENTER_GAME& pkt)
{
	GameSessionRef gameSession = static_pointer_cast<GameSession>(session);

	// 이미 입장했거나 처리 중이면 거절 (같은 세션에서 두 번 보내기)
	if (gameSession->TryBeginEnter() == false)
	{
		Protocol::S_ENTER_GAME fail;
		fail.set_success(false);
		fail.set_error(Protocol::ENTER_GAME_ERROR_ALREADY_ENTERED);
		session->Send(ClientPacketHandler::MakeSendBuffer(fail));
		return true;
	}
	gameSession->enterRecvUs = NowUs();	// 입장 구간 시작 (Room::Enter가 입장 응답을 보낼 때까지 -> [Room] enter 통계)

	// 아웃게임 서버가 발급한 Access Token(JWT) 검증. HMAC 계산 한 번이라 이 IOCP 스레드에서 바로 함 (DB 안 씀)
	const JwtVerifier::Result auth = GJwtVerifier.Verify(pkt.access_token());
	if (auth.error != Protocol::ENTER_GAME_ERROR_NONE)
	{
		gameSession->FailEnter(auth.error);
		return true;
	}

	// 캐릭터 불러오기는 이 계정의 DB 줄에서 (IOCP 스레드도 Room 줄도 DB를 기다리지 않게)
	//   내 계정 캐릭터인지는 DB가 account_id까지 같이 보고 판단
	GDBRouter->RequestLoad(gameSession, auth.accountId, pkt.character_id());
	return true;
}

bool Handle_C_MOVE_INPUT(PacketSessionRef& session, Protocol::C_MOVE_INPUT& pkt)
{
	// 검증과 저장은 Room의 줄에서 (Player의 입력 상태는 Room 안에서만 만짐)
	return DoAsyncInRoom(session, &Room::HandleMoveInput, pkt.dir_x(), pkt.dir_z(), pkt.buttons(), pkt.seq());
}

bool Handle_C_SKILL(PacketSessionRef& session, Protocol::C_SKILL& pkt)
{
	// 검사와 처리는 전부 Room의 줄에서 (쿨타임, 몬스터 위치/HP는 Room 안에서만 만짐)
	return DoAsyncInRoom(session, &Room::HandleSkill, pkt.skill_id(), pkt.target_id());
}

bool Handle_C_CHAT(PacketSessionRef& session, Protocol::C_CHAT& pkt)
{
	// 검사와 전송은 Room의 줄에서 (쿨타임, 시야 목록은 Room 안에서만 만짐)
	//   문자열은 복사 대신 move: pkt는 이 함수가 끝나면 사라지므로 내용물을 Job으로 옮김
	return DoAsyncInRoom(session, &Room::HandleChat, pkt.channel(), std::move(*pkt.mutable_message()));
}

bool Handle_C_PICKUP(PacketSessionRef& session, Protocol::C_PICKUP& pkt)
{
	// 무엇을 주울지는 Room 줄에서 고름 (드랍 목록, 인벤토리는 Room 안에서만 만짐)
	return DoAsyncInRoom(session, &Room::HandlePickup);
}

bool Handle_C_MOVE_ITEM(PacketSessionRef& session, Protocol::C_MOVE_ITEM& pkt)
{
	// 칸 검사와 옮기기는 Room 줄에서 (인벤토리는 Room 안에서만 만짐 -> 줍기와 섞이지 않음)
	return DoAsyncInRoom(session, &Room::HandleMoveItem, pkt.from_slot(), pkt.to_slot());
}

// 파티: 초대만 방을 거침 (상대가 내 화면에 보이는지는 방만 앎). 나머지는 바로 파티 줄로
bool Handle_C_PARTY_INVITE(PacketSessionRef& session, Protocol::C_PARTY_INVITE& pkt)
{
	return DoAsyncInRoom(session, &Room::HandlePartyInvite, pkt.target_id());
}

bool Handle_C_PARTY_INVITE_REPLY(PacketSessionRef& session, Protocol::C_PARTY_INVITE_REPLY& pkt)
{
	return DoAsyncInParty(session, &PartyQueue::HandleInviteReply, pkt.invite_id(), pkt.accept());
}

bool Handle_C_PARTY_LEAVE(PacketSessionRef& session, Protocol::C_PARTY_LEAVE& pkt)
{
	(void)pkt;		// 실을 게 없음 (누가 나가는지는 세션으로 앎)
	return DoAsyncInParty(session, &PartyQueue::HandleLeave);
}

bool Handle_C_PARTY_KICK(PacketSessionRef& session, Protocol::C_PARTY_KICK& pkt)
{
	return DoAsyncInParty(session, &PartyQueue::HandleKick, pkt.target_id());
}

bool Handle_C_PARTY_SET_LEADER(PacketSessionRef& session, Protocol::C_PARTY_SET_LEADER& pkt)
{
	return DoAsyncInParty(session, &PartyQueue::HandleSetLeader, pkt.target_id());
}

bool Handle_C_CHANGE_CHANNEL(PacketSessionRef& session, Protocol::C_CHANGE_CHANNEL& pkt)
{
	// 지금 있는 방의 줄에서 검사하고 새 방으로 넘김
	return DoAsyncInRoom(session, &Room::HandleChangeChannel, pkt.channel());
}

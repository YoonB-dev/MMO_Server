#pragma once

// 방 목록 + 채널 배정. 지금은 필드 채널만 (같은 필드를 여러 벌, 서로 안 보임)
//   목록(_fields)은 main이 워커 스레드를 띄우기 전에 다 채우고 그 뒤로 안 바뀜. 바뀌는 건 인원수뿐 -> 그것만 락
class RoomManager
{
public:
	void	AddField(RoomRef room);			// main에서만 (워커 스레드가 뜨기 전). 채널 번호 순서대로 1부터
	RoomRef	AssignField();					// 사람이 가장 적은 채널을 골라 한 명 더함 (DB 줄: 캐릭터를 불러온 뒤)
	RoomRef	JoinField(int32 channel);		// 그 번호의 채널에 한 명 더함. 없는 번호면 nullptr (Room 줄: 클라가 고른 채널로 옮길 때)
	void	ReleaseField(int32 channel);	// 한 명 뺌 (Room::Leave, 다른 채널로 옮긴 뒤, 또는 배정하고 입장 못 했을 때)
	RoomRef	DefaultField();					// 채널 1 (방을 못 찾을 때)

private:
	// 인원수를 Room::_players와 따로 셈: _players는 그 방의 줄에서만 만질 수 있는데 배정은 DB 줄에서 함
	//   배정 ~ Leave까지 셈 -> 아직 입장 대기 중인 사람도 들어 있음 (몰릴 때 한 채널로 쏠리지 않음)
	struct Field
	{
		RoomRef	room;
		int32	players = 0;
	};

	USE_LOCK;
	xvector<Field>	_fields;	// [채널 번호 - 1]
};

extern shared_ptr<RoomManager> GRoomManager;

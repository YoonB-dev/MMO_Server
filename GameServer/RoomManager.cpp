#include "pch.h"
#include "RoomManager.h"
#include "Room.h"

// main에서 생성 (전역 변수 초기화 시점에는 ServerCore의 GMemory가 아직 없을 수 있음)
shared_ptr<RoomManager> GRoomManager;

void RoomManager::AddField(RoomRef room)
{
	WRITE_LOCK;
	ASSERT_CRASH(room->GetChannel() == static_cast<int32>(_fields.size()) + 1);	// [채널 번호 - 1]로 바로 찾으므로 순서가 맞아야 함
	_fields.push_back(Field{ room, 0 });
}

RoomRef RoomManager::AssignField()
{
	// 고르기와 더하기를 락 하나로 묶음: 나누면 DB 줄 여러 개가 동시에 같은 채널을 "가장 적다"고 고를 수 있음
	WRITE_LOCK;
	Field* best = &_fields[0];
	for (Field& field : _fields)
	{
		if (field.players < best->players)	// 같으면 앞 번호 채널
			best = &field;
	}
	best->players++;
	return best->room;
}

// channel은 클라가 보낸 값이라 아무 숫자나 올 수 있음 -> 범위를 먼저 확인 (안 하면 _fields 밖을 읽음)
RoomRef RoomManager::JoinField(int32 channel)
{
	WRITE_LOCK;
	if (channel < 1 || channel > static_cast<int32>(_fields.size()))
		return nullptr;
	Field& field = _fields[channel - 1];
	field.players++;
	return field.room;
}

void RoomManager::ReleaseField(int32 channel)
{
	WRITE_LOCK;
	Field& field = _fields[channel - 1];
	ASSERT_CRASH(field.players > 0);	// 배정 한 번에 빼기 한 번. 두 번 빼면 여기서 바로 드러남
	field.players--;
}

RoomRef RoomManager::DefaultField()
{
	READ_LOCK;
	return _fields[0].room;
}

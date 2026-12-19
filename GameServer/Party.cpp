#include "pch.h"
#include "Party.h"
#include <algorithm>	// std::find

const PartyInvite* PartyManager::FindInviteFor(uint64 inviteeId) const
{
	auto it = _invites.find(inviteeId);
	return (it != _invites.end()) ? &it->second : nullptr;
}

uint64 PartyManager::AddInvite(uint64 inviterId, uint64 inviteeId)
{
	const uint64 inviteId = _nextInviteId++;
	_invites[inviteeId] = PartyInvite{ inviteId, inviterId, inviteeId };
	return inviteId;
}

bool PartyManager::TakeInvite(uint64 inviteeId, uint64 inviteId, PartyInvite& out)
{
	auto it = _invites.find(inviteeId);
	if (it == _invites.end() || it->second.inviteId != inviteId)
		return false;

	out = it->second;		// 지우기 전에 복사 (지우면 it->second는 사라짐)
	_invites.erase(it);
	return true;
}

// 받은 사람으로는 바로 찾지만 보낸 사람으로는 못 찾음 -> 전체를 훑음
//   ("보낸 사람 -> 초대" map을 하나 더 두면 두 map을 항상 같이 고쳐야 함. 초대는 많아야 접속자 수, 나갈 때 한 번뿐)
void PartyManager::TakeInvitesOf(uint64 playerId, xvector<PartyInvite>& out)
{
	for (auto it = _invites.begin(); it != _invites.end(); )
	{
		const PartyInvite& invite = it->second;
		if (invite.inviteeId == playerId || invite.inviterId == playerId)
		{
			out.push_back(invite);		// 지우기 전에 복사
			it = _invites.erase(it);	// erase는 다음 칸을 돌려줌 (지운 it는 더 쓰면 안 됨)
		}
		else
			++it;
	}
}

Party* PartyManager::FindParty(uint64 partyId)
{
	auto it = _parties.find(partyId);
	return (it != _parties.end()) ? &it->second : nullptr;
}

Party& PartyManager::CreateParty(uint64 leaderId)
{
	const uint64 partyId = _nextPartyId++;
	Party& party = _parties[partyId];	// 없는 키라서 빈 Party를 만들고 그 참조를 돌려줌
	party.partyId = partyId;
	party.leaderId = leaderId;
	party.members.push_back(leaderId);
	return party;
}

// 파티에 들어오는 길은 여기 하나 (나중에 "들어옴" 알림 같은 것도 여기에)
void PartyManager::AddMember(Party& party, uint64 playerId)
{
	party.members.push_back(playerId);
}

// 파티에서 나가는 길은 여기 하나 (끊김, 확장: 탈퇴 / 추방)
void PartyManager::RemoveMember(Party& party, uint64 playerId)
{
	auto it = std::find(party.members.begin(), party.members.end(), playerId);
	if (it == party.members.end())
		return;
	party.members.erase(it);		// 뒤 사람들이 한 칸씩 당겨짐 -> 들어온 순서 유지 -> members[0] = 가장 오래된 사람
	if (party.leaderId == playerId && party.members.empty() == false)
		party.leaderId = party.members[0];
}

// 파티장이 바뀌는 길: 위임은 여기, 나감은 RemoveMember 안 (members[0])
void PartyManager::SetLeader(Party& party, uint64 playerId)
{
	party.leaderId = playerId;
}

void PartyManager::DisbandParty(uint64 partyId)
{
	_parties.erase(partyId);
}

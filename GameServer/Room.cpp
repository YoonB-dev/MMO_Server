#include "pch.h"
#include "Room.h"
#include "Player.h"
#include "Monster.h"
#include "GameSession.h"
#include "ClientPacketHandler.h"
#include "MoveSendPolicy.h"
#include "GameData.h"
#include "DBQueue.h"
#include "SendQueue.h"
#include "RoomManager.h"
#include "Drop.h"
#include <cmath>
#include <limits>
#include <algorithm>
#include <chrono>
#include <random>

// Room: 게임 월드 하나 (지금은 필드 채널, 채널마다 하나. 목록과 배정은 RoomManager). JobQueue라서 이 객체의 함수는 한 번에 한 스레드만 실행함
//   -> _players, _monsters와 플레이어/몬스터 상태는 Room 안에서만 만지고 락이 없음
//   패킷 핸들러(IOCP 워커)는 직접 만지지 않고 그 플레이어의 방(Player::GetRoom)에 DoAsync로 일을 넘김
//
// 틱 (50ms마다 DoTimer로 다음 틱 예약)
//   1초마다   ResetInputCounts, UpdatePlayerStats (자연 회복)
//   매 틱     UpdatePlayers (입력 적용 -> 이동) -> UpdateMonsters (AI) -> UpdateViews (플레이어마다 시야 안의 것만 S_SPAWN / S_DESPAWN / S_MOVE)
//   10초마다  LogStats (틱 간격, 처리 시간, 몬스터 전송 수, 스킬 거절/빗나감 수)
//   60초마다  SaveAllPlayers (전원 값을 복사해서 DB 줄로. 틱은 DB를 기다리지 않음)
//
// 입장 / 퇴장
//   DB 줄(LoadCharacter)이 캐릭터를 불러온 뒤 Enter (다음 틱이 가까우면 대기 목록 -> 틱 끝에 남는 시간만큼) -> S_ENTER_GAME, 시야 안의 객체를 S_SPAWN (나에게 주변, 상한이 남은 주변에게 나)
//   끊기면 Leave -> 나를 보던 사람에게 S_DESPAWN + 값을 복사해서 DB 줄(LeaveCharacter)에 저장 요청
//
// 시야 (AOI)
//   플레이어마다 "지금 보이는 객체 목록"(Player::visible)을 들고, 매 틱 Grid로 주변 후보만 찾아서 거리로 판정
//   30m 안에 들어오면 S_SPAWN, 35m 밖으로 나가면 S_DESPAWN, 계속 보이는 것 중 움직인 것만 S_MOVE
//   몰린 상황 대책: 다른 플레이어는 상한(50명)까지만 (가까운 순 + 이미 보이던 사람 우대), 멀수록 S_MOVE를 덜 자주 (10m 매 틱 / 20m 2틱 / 그 밖 4틱)
//   이벤트(S_SKILL, S_CHANGE_HP, S_DIE, S_REVIVE)는 그 객체가 보이는 사람에게만 (BroadcastToViewers) -> 상한 밖이라 안 보이는 사람의 이벤트도 안 감
//
// 채팅 (C_CHAT -> HandleChat)
//   검사(범위 값, 빈 문자열, 100글자, 제어 문자) -> 0.5초 쿨타임 -> S_CHAT(보낸 사람 이름 포함)
//   주변은 BroadcastToViewers (나를 보는 사람 + 나), 방 전체는 _players 전원
//
// 전투 (C_SKILL -> HandleSkill)
//   검사 6개 (타겟 문제는 대상 필수 스킬이면 거절, 아니면 빗나감) -> 확정(쿨타임, MP) -> S_SKILL
//   -> 빗나감이면 끝, 맞았으면 ApplyDamage(S_CHANGE_HP)
//   몬스터 공격은 AI가 정함 (Monster::UpdateChase -> StartAttack: BroadcastSkill로 예고 -> UpdateAttack: 판정 -> HitPlayer)
//   플레이어 HP 0 -> KillPlayer (시체로 남음, S_DIE) -> 5초 뒤 RevivePlayer (시작 위치, S_REVIVE)
//   -> HitMonster: HP 0이면 KillMonster (S_DIE, 보상, 리스폰 예약), 아니면 Monster::OnDamaged (어그로)
//
// 파티 (C_PARTY_INVITE -> HandlePartyInvite). 자료는 _partyManager (Party.h, id만 다룸), 찾기 / 보내기는 Room
//   검사(자기 자신, 내 시야에 없음, 1초 쿨타임, 파티장 아님, 가득, 상대가 파티 중, 상대가 다른 초대를 받는 중)
//   -> 초대 저장(번호표) + 만료 DoTimer -> 받은 사람에게 S_PARTY_INVITE(팝업), 보낸 사람에게 S_PARTY_RESULT. 답이 없으면 만료 때 양쪽에 EXPIRED
//   답장(C_PARTY_INVITE_REPLY -> HandlePartyInviteReply): 번호표 확인 -> 거절이면 A에게 DECLINED
//   -> 수락이면 다시 검사 -> A가 파티장인 파티를 만들거나 A의 파티에 추가 -> 파티원 전원에게 S_PARTY_INFO (클라는 이 목록으로 이름표 색)
//   끊기면(Leave) 걸린 초대 취소(상대에게 CANCELED) + 파티에서 빠짐 (파티장은 members[0]이 이어받음, 1명 남으면 해체 -> party_id 0)

void Room::SetMonsterSendPolicy(const MoveSendPolicy* policy)
{
	_monsterSendPolicy = policy;
	LogLine() << "[Room] monster send policy: " << policy->Name();
}

static double MeasureCyclesPerUs();	// 아래 틱 측정 함수들 옆에 정의 (Start가 먼저 나와서 이름만 먼저 알림)

void Room::Start()
{
	SpawnMonsters();	// 서버가 열리기 전(main 스레드만 실행 중)이라 바로 호출해도 안전
	_cyclesPerUs = MeasureCyclesPerUs();	// 워커가 뜨기 전에 한 번 -> 그 뒤로 Room 줄에서 읽기만 (락 없음)
	LogLine() << "[Room] cpu cycles per us " << _cyclesPerUs << " (busy loop 20ms, base for cpu busy %)";

	const uint64 now = ::GetTickCount64();
	_nextTickTime = now + TICK_INTERVAL_MS;
	_logStartTime = now;
	DoTimer(TICK_INTERVAL_MS, &Room::Tick);
}

// 스폰 위치와 종류는 DB(data_monster_spawn)에서 읽어 둔 것 (main의 LoadGameData)
void Room::SpawnMonsters()
{
	for (const MonsterSpawnData& spawn : GetMonsterSpawns())
		SpawnMonster(spawn);

	SpawnLoadMonsters();
	SpawnLoadBoss();
}

// 부하 테스트용 보스 (--load-boss <monster_id>): 입장 위치 (0, 0)에 한 마리
//   스폰 줄을 DB에 안 넣는 이유: 평소 게임과 회귀 테스트에는 안 나오게. 진짜 필드보스는 data_monster_spawn에 줄만 추가하면 같은 코드로 나옴
//   리스폰도 일반 몬스터처럼 이 줄로 함 (Monster가 복사해 둠)
void Room::SpawnLoadBoss()
{
	if (_loadBossType == 0)
		return;

	if (FindMonsterData(_loadBossType) == nullptr)
	{
		LogLine() << "[Room] load boss skipped: monster type " << _loadBossType << " not in data_monster";
		return;
	}

	MonsterSpawnData spawn;
	spawn.spawnId = LOAD_BOSS_SPAWN_ID;
	spawn.monsterId = _loadBossType;
	spawn.respawnMs = LOAD_RESPAWN_MS;	// x, z는 기본값 0
	SpawnMonster(spawn);

	LogLine() << "[Room] load boss: monster type " << _loadBossType << " at (0, 0)";
}

// 부하 테스트용 몬스터 (--load-monsters N --load-area M): ±M m 안의 무작위 위치에 N마리
//   시드 고정 -> 실행할 때마다 배치가 똑같음 (AOI 적용 전/후를 같은 조건으로 비교하려고)
//   스폰 줄은 기획 데이터와 안 겹치게 번호를 크게 잡고, 리스폰도 일반 몬스터처럼 이 줄로 함 (Monster가 복사해 둠)
void Room::SpawnLoadMonsters()
{
	if (_loadMonsterCount == 0)
		return;

	if (FindMonsterData(LOAD_MONSTER_TYPE) == nullptr)
	{
		LogLine() << "[Room] load monsters skipped: monster type " << LOAD_MONSTER_TYPE << " not in data_monster";
		return;
	}

	mt19937 rng(LOAD_MONSTER_SEED);
	uniform_real_distribution<float> pos(-_loadMonsterArea, _loadMonsterArea);

	for (int32 i = 0; i < _loadMonsterCount; i++)
	{
		MonsterSpawnData spawn;
		spawn.spawnId = LOAD_SPAWN_ID_BASE + i;
		spawn.monsterId = LOAD_MONSTER_TYPE;
		spawn.x = pos(rng);
		spawn.z = pos(rng);
		spawn.respawnMs = LOAD_RESPAWN_MS;
		SpawnMonster(spawn);
	}

	LogLine() << "[Room] load monsters: " << _loadMonsterCount << " in +-" << _loadMonsterArea << "m (seed " << LOAD_MONSTER_SEED << ")";
}

// 스폰 줄 하나로 몬스터 한 마리 생성. 시작할 때와 리스폰(KillMonster의 DoTimer) 때 같이 씀
//   S_SPAWN은 여기서 보내지 않음: 다음 틱 UpdateView가 주변 사람에게만 보냄 (최대 50ms 뒤)
//   spawn을 값으로 받음: DoTimer로 넘길 때 넘기는 값과 매개변수 타입이 정확히 같아야 해서
void Room::SpawnMonster(MonsterSpawnData spawn)
{
	const MonsterData* data = FindMonsterData(spawn.monsterId);	// LoadGameData가 검사해 둬서 항상 있음
	MonsterRef monster = MakeShared<Monster>(*data, spawn);
	_monsters[monster->GetObjectId()] = monster;
	_grid.Add(monster);

	LogLine() << "[Room] spawn monster " << monster->GetObjectId() << " (type " << spawn.monsterId << ")"
		<< " at (" << spawn.x << ", " << spawn.z << ")";
}

void Room::Span::Add(int64 us)
{
	const uint64 v = static_cast<uint64>((std::max)(us, int64(0)));
	count++;
	sumUs += v;
	maxUs = (std::max)(maxUs, v);
}

// 이 스레드가 지금까지 CPU에서 돈 시간 (커널 + 사용자, 마이크로초)
//   FILETIME은 100ns 단위의 64비트 값을 32비트 두 개(High, Low)로 나눠 담음 -> (High << 32) | Low로 합침
//   Windows는 이 값을 시계 인터럽트(약 15.6ms)마다 올림 -> 100ms 넘게 튄 틱을 가르는 데는 충분, 작은 차이는 못 봄
static int64 ThreadCpuUs()
{
	FILETIME creation, exit, kernel, user;
	if (::GetThreadTimes(::GetCurrentThread(), &creation, &exit, &kernel, &user) == FALSE)
		return 0;
	auto to64 = [](const FILETIME& f) { return (static_cast<int64>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
	return (to64(kernel) + to64(user)) / 10;	// 100ns -> us
}

// 이 스레드가 지금까지 CPU 위에서 돈 사이클 수 (커널 + 사용자)
//   GetThreadTimes와 달리 15.6ms 단위가 아니라 사이클 단위로 정확함. OS가 스레드를 밀어낸 동안은 안 셈
//   Microsoft 문서: 이 값을 시간으로 바꾸지 말 것 -> 시간이 아니라 MeasureCyclesPerUs와 비교한 비율로만 씀
static uint64 ThreadCycles()
{
	ULONG64 cycles = 0;
	::QueryThreadCycleTime(::GetCurrentThread(), &cycles);
	return cycles;
}

// 기준값: 20ms 동안 쉬지 않고 돌면서 1µs에 몇 사이클이 세지는지 (Start에서 한 번)
//   나중에 "쓴 사이클 / (걸린 시간 x 이 값)"이 100%에 가까우면 그동안 CPU에서 계속 일함, 낮으면 밀려났거나 커널에서 기다림
static double MeasureCyclesPerUs()
{
	const uint64 startCycles = ThreadCycles();
	const int64 startUs = NowUs();
	int64 nowUs = startUs;
	while (nowUs - startUs < 20'000)
		nowUs = NowUs();
	return static_cast<double>(ThreadCycles() - startCycles) / static_cast<double>(nowUs - startUs);
}

void Room::RecordTickCost(int64 workUs, const int64 (&partUs)[7], const int64 (&partLockUs)[7], int64 cpuUs, uint32 cpuStart, uint32 cpuEnd, uint64 viewChanges,
	uint64 tickCycles, uint64 flushCycles, const FlushStats& flush, const LogCost (&partLog)[7], uint64 viewCycles)
{
	for (int32 i = 0; i < TICK_PART_COUNT; i++)
	{
		_tickStats.part[i].Add(partUs[i]);
		_tickStats.lock[i].Add(partLockUs[i]);
		_tickStats.logLines[i] += partLog[i].lines;
		_tickStats.logWait[i].Add(static_cast<int64>(partLog[i].waitUs));
		_tickStats.logWrite[i].Add(static_cast<int64>(partLog[i].writeUs));
	}

	if (workUs <= _slowTick.workUs)
		return;		// 이번 10초에서 가장 느린 틱만 남김

	_slowTick.tick = _tick;
	_slowTick.workUs = workUs;
	_slowTick.cpuUs = cpuUs;
	for (int32 i = 0; i < TICK_PART_COUNT; i++)
	{
		_slowTick.partUs[i] = partUs[i];
		_slowTick.partLockUs[i] = partLockUs[i];
		_slowTick.partLog[i] = partLog[i];
	}
	_slowTick.cpuStart = cpuStart;
	_slowTick.cpuEnd = cpuEnd;
	_slowTick.viewChanges = viewChanges;
	_slowTick.tickCycles = tickCycles;
	_slowTick.flushCycles = flushCycles;
	_slowTick.flush = flush;
	_slowTick.view = _viewCost;
	_slowTick.viewCycles = viewCycles;
	// 가장 느린 틱이 바뀔 때만 읽음. work 측정이 끝난 뒤라 틱 시간에 안 들어감
	//   PC 전체 CPU(GetSystemTimes)는 여기서 재지 않음: PC가 바쁠 때 틱 안에서 부르면 Room 스레드가 43~200ms 못 돎 -> Run-Load가 서버 밖에서 잼
	::GetLocalTime(&_slowTick.at);
}

void Room::Tick()
{
	_tick++;

	// 틱 사이 간격 최댓값: 200틱 평균은 한 번 300ms 밀려도 51.6ms 정도로 묻힘
	const int64 tickStartUs = NowUs();
	if (_lastTickStartUs != 0)
		_intervalMaxUs = (std::max)(_intervalMaxUs, static_cast<uint64>(tickStartUs - _lastTickStartUs));
	_lastTickStartUs = tickStartUs;

	// 게임 처리에 걸린 시간 측정 (GetTickCount64는 약 15ms 단위라 짧은 시간은 steady_clock으로)
	const auto workStart = chrono::steady_clock::now();

	// 틱 조각 측정: 조각 사이마다 시각 한 번 + 스레드 CPU 시간 / CPU 번호 / 시야 변화 수 (측정만, 동작은 그대로)
	const int64 cpuStartUs = ThreadCpuUs();
	const uint64 tickStartCycles = ThreadCycles();
	const uint32 cpuStart = ::GetCurrentProcessorNumber();
	const uint64 viewBefore = _viewSpawned + _viewDespawned;
	int64 part[TICK_PART_COUNT] = {};
	int64 partLock[TICK_PART_COUNT] = {};
	int64 partStartUs = NowUs();
	uint64 lockStartUs = LLockWaitUs;	// ServerCore TLS: 이 스레드가 락을 기다린 시간 누적 (틱은 한 스레드에서 끝까지 돎)
	LogCost partLog[TICK_PART_COUNT] = {};
	LogCost logStart = { LLogLines, LLogWaitUs, LLogWriteUs };	// LogLine.h TLS: 이 스레드의 로그 출력 누적 (락 대기와 같은 방식)
	// [&]: 바깥의 part, partStartUs 등을 참조로 잡음 -> 부를 때마다 바깥 값을 바꾸고 이어서 씀
	auto mark = [&](int32 index)
		{
			const int64 nowUs = NowUs();
			part[index] = nowUs - partStartUs;
			partLock[index] = static_cast<int64>(LLockWaitUs - lockStartUs);	// 이 조각에서 락을 기다린 시간
			partLog[index] = { LLogLines - logStart.lines, LLogWaitUs - logStart.waitUs, LLogWriteUs - logStart.writeUs };	// 이 조각에서 찍은 로그
			partStartUs = nowUs;
			lockStartUs = LLockWaitUs;
			logStart = { LLogLines, LLogWaitUs, LLogWriteUs };
		};

	if (_tick % TICKS_PER_SECOND == 0)
	{
		ResetInputCounts();
		UpdatePlayerStats();
		ExpireDrops();
	}
	mark(0);	// stats

	if (_tick % _saveIntervalTicks == 0)
		SaveAllPlayers();
	mark(1);	// save

	// 이번 틱에 바뀐 이동을 전체 목록(pkt)에 모은 뒤, 플레이어마다 시야 안의 것만 골라서 보냄
	//   플레이어 먼저 -> 몬스터는 이번 틱에 움직인 플레이어 위치를 보고 판단
	//   pkt는 그대로 보내지 않음 (UpdateView가 항목을 골라 복사하는 원본)
	Protocol::S_MOVE pkt;
	pkt.set_server_tick(_tick);
	UpdatePlayers(pkt);
	mark(2);	// players
	UpdateMonsters(pkt);
	mark(3);	// monsters
	_viewCost = ViewCost{};		// 값 초기화: 멤버를 전부 기본값(0)으로. UpdateView가 한 명씩 더함
	const uint64 viewStartCycles = ThreadCycles();	// 사이클(시스템 호출)은 views 앞뒤로만. 사람마다 부르지 않음
	UpdateViews(pkt);
	const uint64 viewCycles = ThreadCycles() - viewStartCycles;
	mark(4);	// views
	FlushHpChanges();	// 시야 다음: 이번 틱에 새로 보인 사람은 S_SPAWN에 지금 HP가 이미 실려 있음
	mark(5);	// hp
	const uint64 flushStartCycles = ThreadCycles();
	FlushStats flushStats;	// 틱 안의 지역 변수 (Room 줄 안이라 락 없음). FlushSends가 참조로 받아 채움
	FlushSends(flushStats);		// 맨 끝: 이번 틱(과 지난 틱 이후 잡)에서 쌓인 패킷을 세션마다 WSASend 한 번
	const uint64 flushCycles = ThreadCycles() - flushStartCycles;
	mark(6);	// flush

	const uint64 workUs = chrono::duration_cast<chrono::microseconds>(chrono::steady_clock::now() - workStart).count();
	_workTimeSumUs += workUs;
	if (workUs > _workTimeMaxUs)
		_workTimeMaxUs = workUs;
	RecordTickCost(static_cast<int64>(workUs), part, partLock, ThreadCpuUs() - cpuStartUs, cpuStart, ::GetCurrentProcessorNumber(),
		_viewSpawned + _viewDespawned - viewBefore, ThreadCycles() - tickStartCycles, flushCycles, flushStats, partLog, viewCycles);

	// 입장 대기 목록: work(틱 일)와 섞이지 않게 기록 다음에. 다음 틱 예약(now) 전에 해야 예약 시각이 이만큼 밀리지 않음
	DrainPendingEnters();

	const uint64 now = ::GetTickCount64();

	if (_tick % TICK_LOG_INTERVAL == 0)
		LogStats(now);

	// 목표 시각을 누적해서 다음 틱 예약 -> 한 번 늦게 실행돼도 다음 간격이 밀리지 않음
	_nextTickTime += TICK_INTERVAL_MS;
	if (now > _nextTickTime + MAX_TICK_DELAY_MS)
		_nextTickTime = now;	// 너무 밀렸으면(서버 멈춤 등) 몰아서 따라잡지 않고 기준을 새로 잡음

	const uint64 delay = (_nextTickTime > now) ? (_nextTickTime - now) : 0;
	DoTimer(delay, &Room::Tick);
}

// 200틱(10초) 동안의 통계 출력 후 다음 구간을 위해 0으로
//   avg interval: 틱 사이 간격 (50ms면 정상), work: 틱 안에서 게임 처리에 쓴 시간, monster moves: 보낸 몬스터 이동 수
//   players / monsters: 지금 방 인원, sent: 10초 동안 보낸 패킷 수와 바이트 (부하 테스트 Test/Load/Run-Load.ps1이 이 줄을 읽음)
void Room::LogStats(uint64 now)
{
	const double avgMs = static_cast<double>(now - _logStartTime) / TICK_LOG_INTERVAL;
	const double workAvgMs = _workTimeSumUs / 1000.0 / TICK_LOG_INTERVAL;
	const double workMaxMs = _workTimeMaxUs / 1000.0;

	LogLine() << "[Room] tick " << _tick << ", avg interval " << avgMs << "ms"
		<< ", work avg " << workAvgMs << "ms max " << workMaxMs << "ms"
		<< ", monster moves " << _monsterMovesSent << " (" << _monsterSendPolicy->Name() << ")"
		<< ", players " << _players.size() << ", monsters " << _monsters.size()
		<< ", sent " << _sentPackets << " packets " << (_sentBytes / 1024) << " KB"
		<< ", interval max " << (_intervalMaxUs / 1000.0) << "ms"
		<< ", channel " << _channel;	// 맨 끝에 붙임 -> 앞부분 모양이 그대로라 Run-Load.ps1이 그대로 읽음

	// 틱 7조각 + 가장 느린 틱 (Run-Load.ps1의 [Room] tick 정규식은 "tick (숫자)," 모양이라 아래 두 줄에는 안 걸림)
	//   LogLine을 이름 있는 변수로 만들어서 for문으로 이어 붙임 -> 블록 끝에서 소멸하며 한 줄로 출력
	static const char* const names[TICK_PART_COUNT] = { "stats", "save", "players", "monsters", "views", "hp", "flush" };
	{
		auto avgMs = [](const Span& s) { return s.count > 0 ? s.sumUs / 1000.0 / s.count : 0.0; };
		LogLine line;
		line << "[Room] tick cost (";
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
			line << (i > 0 ? ", " : "") << names[i] << " avg " << avgMs(_tickStats.part[i]) << " max " << (_tickStats.part[i].maxUs / 1000.0);
		line << ") ms, lock wait (";
		bool any = false;	// 락을 한 번도 안 기다린 조각은 생략
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
		{
			if (_tickStats.lock[i].maxUs == 0)
				continue;
			line << (any ? ", " : "") << names[i] << " avg " << avgMs(_tickStats.lock[i]) << " max " << (_tickStats.lock[i].maxUs / 1000.0);
			any = true;
		}
		line << ") ms, log (";
		any = false;	// 로그를 한 줄도 안 찍은 조각은 생략. max = 한 틱의 그 조각에서 로그에 쓴 시간
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
		{
			if (_tickStats.logLines[i] == 0)
				continue;
			line << (any ? ", " : "") << names[i] << " " << _tickStats.logLines[i] << " lines wait max " << (_tickStats.logWait[i].maxUs / 1000.0)
				<< " write max " << (_tickStats.logWrite[i].maxUs / 1000.0);
			any = true;
		}
		line << ") ms, channel " << _channel;
	}
	{
		const SlowTick& s = _slowTick;
		LogLine line;
		line << "[Room] slowest tick " << s.tick << ": work " << (s.workUs / 1000.0) << "ms, thread cpu " << (s.cpuUs / 1000.0) << "ms"
			<< ", cpu " << s.cpuStart << " -> " << s.cpuEnd << ", view changes " << s.viewChanges << " (";
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
			line << (i > 0 ? ", " : "") << names[i] << " " << (s.partUs[i] / 1000.0);
		line << ") ms, lock wait (";
		bool any = false;
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
		{
			if (s.partLockUs[i] == 0)
				continue;
			line << (any ? ", " : "") << names[i] << " " << (s.partLockUs[i] / 1000.0);
			any = true;
		}
		line << ") ms";

		// 송신으로 넘긴 세션 수 + CPU를 쓴 비율 (사이클 / (걸린 시간 x 기준값)). 정수 %로 반올림
		auto busyPercent = [this](uint64 cycles, int64 us)
			{
				if (us <= 0 || _cyclesPerUs <= 0)
					return 0;
				return static_cast<int32>(100.0 * static_cast<double>(cycles) / (static_cast<double>(us) * _cyclesPerUs) + 0.5);
			};
		line << ", flush sessions " << s.flush.sessions
			<< ", cpu busy tick " << busyPercent(s.tickCycles, s.workUs) << "%, flush " << busyPercent(s.flushCycles, s.partUs[6]) << "%";

		// 그 틱에서 로그를 찍은 조각만: 줄 수, 락 대기, 출력 시간
		line << ", log (";
		any = false;
		for (int32 i = 0; i < TICK_PART_COUNT; i++)
		{
			const LogCost& log = s.partLog[i];
			if (log.lines == 0)
				continue;
			line << (any ? ", " : "") << names[i] << " " << log.lines << " lines wait " << (log.waitUs / 1000.0) << " write " << (log.writeUs / 1000.0);
			any = true;
		}
		line << ") ms";

		// 그 틱이 끝난 시각 (process.csv의 time, machine_cpu_pct, outgame_cores, bots_cores와 맞춰 봄)
		//   snprintf: %02d = 두 자리, 빈 자리는 0 (9시 -> "09")
		char at[16];
		::snprintf(at, sizeof(at), "%02d:%02d:%02d.%03d", s.at.wHour, s.at.wMinute, s.at.wSecond, s.at.wMilliseconds);

		// views 조각 안: select(고르기 + 항목 넣기) / send(MakeSendBuffer + SendTo), 합과 한 명 최대 + views 동안 CPU를 쓴 비율
		line << ", views (select " << (s.view.selectUs / 1000.0) << " max " << (s.view.selectMaxUs / 1000.0)
			<< ", send " << (s.view.sendUs / 1000.0) << " max " << (s.view.sendMaxUs / 1000.0) << ") ms busy " << busyPercent(s.viewCycles, s.partUs[4]) << "%";
		line << ", at " << at << ", channel " << _channel;
	}
	_tickStats = TickStats{};
	_slowTick = SlowTick{};

	// 입장 구간: 이 10초에 입장(송신까지 끝난 것)이 하나라도 있었을 때만
	if (_enterStats.total.count > 0)
	{
		auto avgMs = [](const Span& s) { return s.count > 0 ? s.sumUs / 1000.0 / s.count : 0.0; };
		auto maxMs = [](const Span& s) { return s.maxUs / 1000.0; };
		const EnterStats& e = _enterStats;
		LogLine() << "[Room] enter " << e.total.count
			<< " (db avg " << avgMs(e.db) << " max " << maxMs(e.db)
			<< ", room wait avg " << avgMs(e.roomWait) << " max " << maxMs(e.roomWait)
			<< ", run avg " << avgMs(e.run) << " max " << maxMs(e.run)
			<< ", send wait avg " << avgMs(e.sendWait) << " max " << maxMs(e.sendWait)
			<< ", total avg " << avgMs(e.total) << " max " << maxMs(e.total) << ") ms"
			<< ", deferred " << _enterDeferred << ", queue max " << _enterQueueMax;	// 맨 끝 -> Run-Load.ps1 정규식은 그대로

		// Enter 비용 쪼개기 (run = ①~⑤, ⑥ flush는 run 밖). 따로 줄을 둬서 위 줄의 정규식에 영향 없음
		const double perEnter = static_cast<double>(e.total.count);
		LogLine() << "[Room] enter cost " << e.total.count
			<< " (enter pkt avg " << avgMs(e.enterPkt) << " max " << maxMs(e.enterPkt)
			<< ", select avg " << avgMs(e.select) << " max " << maxMs(e.select)
			<< ", notify avg " << avgMs(e.notify) << " max " << maxMs(e.notify)
			<< ", objects avg " << avgMs(e.objects) << " max " << maxMs(e.objects)
			<< ", spawn send avg " << avgMs(e.spawnSend) << " max " << maxMs(e.spawnSend)
			<< ", flush avg " << avgMs(e.flush) << " max " << maxMs(e.flush) << ") ms"
			<< ", notify " << (e.notifyOthers / perEnter) << " others per enter";
	}

	// 시야: 한 명이 지금 보고 있는 객체 수 (AOI 효과를 숫자로 보려고. 지금 순간의 값)
	if (_players.empty() == false)
	{
		uint64 visibleSum = 0;
		for (auto& [id, player] : _players)
			visibleSum += player->visible.size();
		LogLine() << "[Room] view: avg " << (static_cast<double>(visibleSum) / _players.size()) << " objects per player"
			<< " (enter " << VIEW_ENTER_RADIUS << "m, leave " << VIEW_LEAVE_RADIUS << "m), drops on ground " << _drops.size()
			<< ", view changes +" << _viewSpawned << " -" << _viewDespawned;	// 10초 동안 새로 보임 / 안 보이게 됨 (상한 경계 교체가 잦으면 커짐)
	}

	// 스킬 명중 + 스킬 처리 시간: 이 구간에 명중이 하나라도 있었을 때만 (보스 부하 테스트에서 봇이 실제로 때리는지, 그 비용이 얼마인지)
	if (_skillHits > 0)
		LogLine() << "[Room] skill hits " << _skillHits << ", skill work " << (_skillWorkUs / 1000.0) << " ms";

	// 스킬 거절 / 빗나감: 이 구간에 하나라도 있었을 때만 출력
	//   거절은 정상 플레이에서 거의 0 (핵 의심용), 빗나감은 허공 공격이라 정상 플레이에서도 생김
	const SkillRejectStats& r = _skillRejects;
	const TargetFailStats& rt = r.target;
	if (r.dead + r.unknownSkill + r.cooldown + r.noMp + rt.noTarget + rt.badTarget + rt.invulnerable + rt.outOfRange > 0)
	{
		LogLine() << "[Room] skill rejects: dead " << r.dead << ", unknown-skill " << r.unknownSkill << ", cooldown " << r.cooldown
			<< ", no-mp " << r.noMp << ", no-target " << rt.noTarget << ", bad-target " << rt.badTarget
			<< ", invulnerable " << rt.invulnerable << ", out-of-range " << rt.outOfRange;
	}

	const TargetFailStats& m = _skillMisses;
	if (m.noTarget + m.badTarget + m.invulnerable + m.outOfRange > 0)
	{
		LogLine() << "[Room] skill misses: no-target " << m.noTarget << ", bad-target " << m.badTarget
			<< ", invulnerable " << m.invulnerable << ", out-of-range " << m.outOfRange;
	}

	_logStartTime = now;
	_enterStats = EnterStats{};
	_enterDeferred = 0;
	_enterQueueMax = 0;
	_intervalMaxUs = 0;
	_workTimeSumUs = 0;
	_workTimeMaxUs = 0;
	_monsterMovesSent = 0;
	_sentPackets = 0;
	_sentBytes = 0;
	_viewSpawned = 0;
	_viewDespawned = 0;
	_skillHits = 0;
	_skillWorkUs = 0;
	_skillRejects = {};
	_skillMisses = {};
}

// (x, z)까지의 거리 제곱. 반경도 제곱해서 비교 -> sqrt를 안 씀
static float DistSq(GameObject& object, float x, float z)
{
	const Protocol::PosInfo* pos = object.GetPosInfo();
	const float dx = pos->x() - x;
	const float dz = pos->z() - z;
	return dx * dx + dz * dz;
}

// object가 보이는 플레이어마다 func(const PlayerRef&) 호출. object가 플레이어면 본인도 포함
//   "보인다" = 그 플레이어의 visible에 object가 있음 -> S_MOVE를 받는 사람과 이벤트를 받는 사람이 정확히 같음
//   보이는 사람은 object에서 나가는 반경 안에 있으므로 Grid로 그 주변 칸만 찾아봄
//   (+ 여유: 틱 도중 몬스터 공격 같은 이벤트는 위치가 마지막 시야 계산 뒤로 한 틱만큼 움직인 상태일 수 있음)
template<typename Func>
void Room::ForEachViewer(GameObject& object, Func&& func)
{
	const uint64 objectId = object.GetObjectId();
	const Protocol::PosInfo* pos = object.GetPosInfo();
	_grid.ForEachPlayer(pos->x(), pos->z(), VIEW_LEAVE_RADIUS + VIEW_EVENT_SLACK, [&](const PlayerRef& player)
		{
			if (player->GetObjectId() == objectId || player->visible.count(objectId) > 0)
				func(player);
		});
}

void Room::BroadcastToViewers(GameObject& object, SendBufferRef sendBuffer)
{
	ForEachViewer(object, [&](const PlayerRef& player)
		{
			SendTo(player, sendBuffer);
		});
}

// 입장 즉시 시야 채우기 (다음 틱까지 기다리지 않음)
//   나에게: 들어오는 반경 안의 플레이어(상한까지, 가까운 순) + 몬스터 + 드랍을 S_SPAWN 한 번에
//   주변 플레이어에게: "나"를 바로 S_SPAWN. 단 그 사람이 지금 보는 플레이어 수가 상한 미만일 때만
//     (상한이 찬 사람은 다음 틱 그 사람의 UpdateView가 우선순위로 정함)
//     바로 넣는 이유: 다음 틱까지 기다리면 입장 직후 50ms 동안 내 채팅 / 스킬 같은 이벤트가 주변에 안 감
void Room::EnterView(const PlayerRef& player)
{
	const float x = player->GetPosInfo()->x();
	const float z = player->GetPosInfo()->z();
	const float enterSq = VIEW_ENTER_RADIUS * VIEW_ENTER_RADIUS;

	Protocol::S_SPAWN aroundPkt;	// 나에게 보낼 주변 객체들
	SendBufferRef mePkt;			// 주변에게 보낼 "나" (처음 필요할 때 한 번만 만들고 같은 버퍼를 여러 명에게)

	// Enter 비용 ②~⑤: 구간 사이마다 시각 한 번 (NowUs 한 번이 수십 ns라 결과에 거의 영향 없음)
	const int64 t0 = NowUs();
	SelectVisiblePlayers(*player, x, z);	// 입장 직후라 전부 "새로 보임" -> 들어오는 반경 안에서 가까운 순으로 상한까지
	for (const ViewCandidate& c : _viewCandidates)
	{
		player->AddVisible(*c.player, _tick);
		*aroundPkt.add_objects() = c.player->GetObjectInfo();
	}
	const int64 t1 = NowUs();

	_grid.ForEachPlayer(x, z, VIEW_ENTER_RADIUS, [&](const PlayerRef& other)
		{
			if (other == player || DistSq(*other, x, z) > enterSq)
				return;
			// 반경 안인 사람만 셈 (조건 순서는 예전 한 줄짜리 ||와 같음 -> 계산하는 일은 그대로)
			_enterStats.notifyOthers++;
			other->CheckVisiblePlayerCount();	// Debug만: 숫자가 맞는지 다시 셈 (Release는 아무것도 안 함)
			if (other->VisiblePlayerCount() >= _maxVisiblePlayers)	// 숫자 하나 읽기 (예전: 그 사람의 시야 목록 전체를 훑어서 셈)
				return;

			if (mePkt == nullptr)
			{
				Protocol::S_SPAWN pkt;
				*pkt.add_objects() = player->GetObjectInfo();
				mePkt = ClientPacketHandler::MakeSendBuffer(pkt);
			}
			other->AddVisible(*player, _tick);
			SendTo(other, mePkt);
		});
	const int64 t2 = NowUs();

	_grid.ForEachMonster(x, z, VIEW_ENTER_RADIUS, [&](const MonsterRef& monster)
		{
			if (DistSq(*monster, x, z) > enterSq)
				return;

			player->AddVisible(*monster, _tick);
			*aroundPkt.add_objects() = monster->GetObjectInfo();
		});

	_grid.ForEachDrop(x, z, VIEW_ENTER_RADIUS, [&](const DropRef& drop)
		{
			if (DistSq(*drop, x, z) > enterSq)
				return;

			player->AddVisible(*drop, _tick);
			*aroundPkt.add_objects() = drop->GetObjectInfo();
		});
	const int64 t3 = NowUs();

	if (aroundPkt.objects_size() > 0)
		SendSpawns(player, aroundPkt);
	const int64 t4 = NowUs();

	_enterStats.select.Add(t1 - t0);
	_enterStats.notify.Add(t2 - t1);
	_enterStats.objects.Add(t3 - t2);
	_enterStats.spawnSend.Add(t4 - t3);
}

// 보일 다른 플레이어를 _viewCandidates에 모음
//   반경: 이미 보이던 사람은 나가는 반경(35m), 새로 보일 사람은 들어오는 반경(30m) 안 (경계 깜빡임 방지, 지금과 같음)
//   상한(_maxVisiblePlayers)을 넘으면 우선순위 점수가 작은 순으로 상한까지만 남김
//     순위는 VIEW_RESELECT_INTERVAL_TICKS(0.5초)마다 다시 매김. 그 사이 틱은 보이던 사람을 그대로 두고 빈자리만 가까운 순으로 채움
//   std::nth_element: 앞쪽 N개가 "가장 작은 N개"가 되게만 놓음 (그 안의 순서는 안 맞춤) -> 전체 정렬보다 빠름
void Room::SelectVisiblePlayers(Player& viewer, float x, float z)
{
	const uint64 myId = viewer.GetObjectId();
	const float enterSq = VIEW_ENTER_RADIUS * VIEW_ENTER_RADIUS;
	const float leaveSq = VIEW_LEAVE_RADIUS * VIEW_LEAVE_RADIUS;

	_viewCandidates.clear();	// 크기만 0으로, 잡아 둔 메모리는 그대로 (다음 플레이어가 재사용)
	_grid.ForEachPlayer(x, z, VIEW_LEAVE_RADIUS, [&](const PlayerRef& other)
		{
			if (other->GetObjectId() == myId)
				return;
			const float distSq = DistSq(*other, x, z);
			const bool wasVisible = viewer.visible.count(other->GetObjectId()) > 0;
			if (distSq > (wasVisible ? leaveSq : enterSq))
				return;
			_viewCandidates.push_back(ViewCandidate{ other.get(), distSq, wasVisible, 0.f });
		});

	if (static_cast<int32>(_viewCandidates.size()) <= _maxVisiblePlayers)
		return;		// 상한 안: 전부 보임 (지금까지와 같음)

	// 순위를 다시 매기는 틱인지. objectId를 더해서 플레이어마다 다른 틱에 돌게 함 (400명이 같은 틱에 몰리지 않게)
	//   매 틱 다시 매기면 몰린 곳에서는 경계를 넘나드는 사람이 늘 있어서 거의 매 틱 S_SPAWN / S_DESPAWN이 나감 (측정: 400명 기준 한 명당 초당 22번)
	const bool reselect = (_tick + viewer.GetObjectId()) % VIEW_RESELECT_INTERVAL_TICKS == 0;

	for (ViewCandidate& c : _viewCandidates)
	{
		if (c.wasVisible && reselect == false)
			c.score = std::numeric_limits<float>::lowest();	// 사이 틱: 보이던 사람은 무조건 남김 -> 빈자리만 새 사람으로 채움
		else
			c.score = ViewPriority(viewer, *c.player, c.distSq, c.wasVisible);
	}
	std::nth_element(_viewCandidates.begin(), _viewCandidates.begin() + _maxVisiblePlayers, _viewCandidates.end(),
		[](const ViewCandidate& a, const ViewCandidate& b) { return a.score < b.score; });
	_viewCandidates.resize(_maxVisiblePlayers);	// 뒤쪽(우선순위 낮은 사람)은 이번 틱에 확인 안 됨 -> 이미 보이던 사람이면 S_DESPAWN
}

// 다른 플레이어를 보여 줄 우선순위 점수 (작을수록 먼저). 상한이 꽉 차면 점수가 작은 사람이 큰 사람 자리를 뺏음
//   ① 작은 시야 안:                거리 - 끈적임(보이던 사람) / 거리(새 사람)
//   ② 작은 시야 밖, 보이던 사람:   VIEW_TIER_STEP + 거리      -> 밖에서 새로 온 사람에게는 안 밀림 (①이 밀어낼 때는 먼 사람부터)
//   ③ 작은 시야 밖, 새 사람:       VIEW_TIER_STEP * 2 + 거리  -> 빈자리가 있을 때만
//   -> 자리를 뺏을 수 있는 건 작은 시야(전투 거리) 안에 들어온 사람뿐이라, 바깥끼리는 교체가 거의 없음
//   확장 지점: 파티원 / 길드원 / 내 공격 대상 / 나를 공격 중인 사람은 ①보다 앞(음수 구역)으로 -> 이 함수 하나만 고치면 됨
float Room::ViewPriority(Player& viewer, Player& other, float distSq, bool wasVisible)
{
	(void)viewer;	// 지금은 안 씀 (파티 등이 생기면 viewer와 other의 관계를 봄)
	(void)other;
	const float dist = std::sqrt(distSq);
	const float nearRadius = wasVisible ? VIEW_NEAR_LEAVE_RADIUS : VIEW_NEAR_ENTER_RADIUS;
	if (dist <= nearRadius)
		return wasVisible ? dist - VIEW_STICKY_BONUS : dist;
	return (wasVisible ? VIEW_TIER_STEP : VIEW_TIER_STEP * 2) + dist;
}

// 거리별 이동 전송 간격 (틱): 가까울수록 자주. 사이는 클라가 dir * speed로 예측
//   확장 지점: 객체 종류별 (보스는 거리와 상관없이 매 틱 등)
uint64 Room::MoveIntervalFor(GameObject& object, float distSq)
{
	(void)object;
	if (distSq <= LOD_NEAR_RADIUS * LOD_NEAR_RADIUS)
		return 1;
	if (distSq <= LOD_MID_RADIUS * LOD_MID_RADIUS)
		return LOD_MID_INTERVAL_TICKS;
	return LOD_FAR_INTERVAL_TICKS;
}

// 이번 틱에 보일 객체 하나
//   처음 보임: visible에 넣고 S_SPAWN (지금 상태가 실림 -> sentTick도 지금)
//   이미 보임: seenTick 갱신 + "아직 안 보낸 이동 변화가 있고(moveTick > sentTick) 거리별 간격이 지났으면" 지금 이동 상태를 S_MOVE에
//     이번 틱 목록의 항목이 아니라 지금 상태를 보냄 -> 멀어서 건너뛴 틱에 멈췄어도 간격이 지나면 반드시 멈춤이 전달됨
void Room::ShowInView(Player& viewer, GameObject& other, float distSq, Protocol::S_SPAWN& spawnPkt, Protocol::S_MOVE& movePkt)
{
	auto it = viewer.visible.find(other.GetObjectId());
	if (it == viewer.visible.end())
	{
		viewer.AddVisible(other, _tick);
		*spawnPkt.add_objects() = other.GetObjectInfo();
		return;
	}

	ViewEntry& entry = it->second;	// 참조: map 안의 값 자체를 바꿈
	entry.seenTick = _tick;
	if (other.moveTick > entry.sentTick && _tick - entry.sentTick >= MoveIntervalFor(other, distSq))
	{
		Protocol::MoveEntry* move = movePkt.add_moves();
		move->set_object_id(other.GetObjectId());
		*move->mutable_move_info() = *other.GetMoveInfo();
		entry.sentTick = _tick;
	}
}

void Room::UpdateViews(const Protocol::S_MOVE& tickMoves)
{
	for (auto& [id, player] : _players)
		UpdateView(player, tickMoves);
}

// 한 플레이어의 시야를 다시 계산해서 바뀐 것만 보냄
//   1. 다른 플레이어: SelectVisiblePlayers가 반경 안의 후보를 모으고 상한이면 우선순위 순으로 자름
//   2. 몬스터, 드랍: 반경 안이면 전부 (상한 없음 -> 보스, 사냥 대상은 항상 보임)
//      반경: 이미 보이는 것은 35m, 새로 보일 것은 30m (30 ~ 35m에서는 지금 상태 그대로 -> 경계에서 깜빡이지 않음)
//   3. 보일 것마다 ShowInView: 새로 보임 -> S_SPAWN, 계속 보임 -> 확인 표시 + 거리별 간격으로 S_MOVE
//   4. visible에서 이번 틱 확인 표시가 없는 것 = 안 보이게 됨(멀어짐, 상한 밖으로 밀림, 순간이동) -> S_DESPAWN에 담고 지움
//   보내는 순서: S_DESPAWN -> S_SPAWN -> S_MOVE (새로 보인 것은 S_SPAWN에 지금 위치가 있어서 S_MOVE에 안 넣음)
void Room::UpdateView(const PlayerRef& player, const Protocol::S_MOVE& tickMoves)
{
	const int64 startUs = NowUs();	// 측정: select / send 두 조각 (NowUs는 시스템 호출이 아니라 가벼움)
	const float x = player->GetPosInfo()->x();
	const float z = player->GetPosInfo()->z();
	const float enterSq = VIEW_ENTER_RADIUS * VIEW_ENTER_RADIUS;
	const float leaveSq = VIEW_LEAVE_RADIUS * VIEW_LEAVE_RADIUS;

	Protocol::S_SPAWN spawnPkt;
	Protocol::S_MOVE movePkt;
	movePkt.set_server_tick(_tick);

	// 내 이동은 항상 매 틱 (ack_seq로 내 입력이 적용된 걸 확인해야 함)
	if (player->moveTick == _tick)
		*movePkt.add_moves() = tickMoves.moves(player->moveIndex);

	// 1. 다른 플레이어 (상한 + 우선순위)
	SelectVisiblePlayers(*player, x, z);
	for (const ViewCandidate& c : _viewCandidates)
		ShowInView(*player, *c.player, c.distSq, spawnPkt, movePkt);

	// 2. 몬스터, 드랍 (상한 없음)
	auto check = [&](GameObject& other)
		{
			const float distSq = DistSq(other, x, z);
			const bool wasVisible = player->visible.count(other.GetObjectId()) > 0;
			if (distSq > (wasVisible ? leaveSq : enterSq))
				return;		// 확인 표시 안 함 -> 이미 보이던 것이면 아래 4번에서 S_DESPAWN
			ShowInView(*player, other, distSq, spawnPkt, movePkt);
		};
	_grid.ForEachMonster(x, z, VIEW_LEAVE_RADIUS, [&](const MonsterRef& monster) { check(*monster); });
	_grid.ForEachDrop(x, z, VIEW_LEAVE_RADIUS, [&](const DropRef& drop) { check(*drop); });	// 안 움직여서 S_MOVE에는 안 들어감

	// 4. 이번 틱에 확인 못 한 것 = 멀어졌거나, 상한 밖으로 밀렸거나, 다른 칸으로 멀리 갔거나(부활 순간이동)
	//    erase(it)는 지운 다음 원소를 돌려줌 -> 지우면서 도는 동안 it를 그걸로 바꿔야 함 (지운 반복자는 못 씀)
	Protocol::S_DESPAWN despawnPkt;
	for (auto it = player->visible.begin(); it != player->visible.end();)
	{
		if (it->second.seenTick != _tick)
		{
			despawnPkt.add_object_ids(it->first);
			it = player->EraseVisible(it);
		}
		else
		{
			++it;
		}
	}

	_viewSpawned += spawnPkt.objects_size();
	_viewDespawned += despawnPkt.object_ids_size();

	const int64 sendStartUs = NowUs();
	if (despawnPkt.object_ids_size() > 0)
		SendTo(player, ClientPacketHandler::MakeSendBuffer(despawnPkt));
	if (spawnPkt.objects_size() > 0)
		SendSpawns(player, spawnPkt);
	if (movePkt.moves_size() > 0)
		SendMoves(player, movePkt);
	_viewCost.Add(sendStartUs - startUs, NowUs() - sendStartUs);
}

// DB 줄 -> Room 줄 입구. 다음 틱까지 여유가 있고 기다리는 사람이 없으면 바로 (한가할 때는 예전과 같음)
//   여유가 없으면(다음 틱이 5ms 안) 대기 목록 뒤에 섬 -> 틱 끝 DrainPendingEnters가 남는 시간만큼 처리
//   기다리는 사람이 있으면 여유가 있어도 뒤에 섬 -> 들어온 순서 유지
//   대기 중인 사람은 아직 _players에 없음 -> Handle* 핸들러가 전부 _players를 먼저 봐서 그 사람의 요청은 무시됨
void Room::Enter(PlayerRef player)
{
	if (_pendingEnters.empty() && NowUs() < _lastTickStartUs + ENTER_DEADLINE_US)
	{
		ProcessEnter(player);
		return;
	}

	_pendingEnters.push_back(std::move(player));
	_enterDeferred++;
	_enterQueueMax = (std::max)(_enterQueueMax, static_cast<uint64>(_pendingEnters.size()));
}

// Tick 끝 (work 기록 다음, 다음 틱 예약 전): 다음 틱 5ms 전까지 앞에서부터 입장
//   done == 0 조건: 틱 일만으로 예산을 넘긴 틱에도 최소 1명은 진행 (입장이 멈추지 않게)
void Room::DrainPendingEnters()
{
	int32 done = 0;
	while (_pendingEnters.empty() == false && (done == 0 || NowUs() < _lastTickStartUs + ENTER_DEADLINE_US))
	{
		PlayerRef player = std::move(_pendingEnters.front());	// 복사 대신 꺼내 옴 (참조 카운트를 올렸다 내리지 않음)
		_pendingEnters.pop_front();
		ProcessEnter(player);
		done++;
	}
}

void Room::ProcessEnter(PlayerRef player)
{
	// DB 큐가 SetPlayer한 뒤 바로 끊기면, Leave가 이 Enter보다 먼저 줄에 들어갈 수 있음
	//   그 경우 세션은 이미 연결 끊김 표시라 여기서 막음 (안 막으면 아무도 내보내지 않는 유령 플레이어가 남음)
	GameSessionRef session = player->GetSession();
	if (session == nullptr || session->IsConnected() == false)
		return;

	const int64 startUs = NowUs();	// 입장 구간: DB 줄이 넘긴 뒤 이 줄에서 기다린 시간 + 이 함수의 처리 시간

	const uint64 myId = player->GetObjectId();
	_players[myId] = player;
	_grid.Add(player);

	// 1. 나에게: 내 캐릭터 정보
	{
		Protocol::S_ENTER_GAME pkt;
		pkt.set_success(true);
		*pkt.mutable_player() = player->GetObjectInfo();
		pkt.set_mp(player->mp);				// MP는 본인만 보는 정보라 ObjectInfo 밖에 따로
		pkt.set_max_mp(Player::MAX_MP);
		pkt.set_exp(player->exp);			// 경험치도 본인만 (레벨은 player.stat_info에 이미 있음)
		pkt.set_exp_to_next(GetExpToNext(player->GetLevel()));
		pkt.set_gold(player->gold);			// 골드, 인벤토리도 본인만
		pkt.set_inventory_capacity(Player::inventorySize);
		for (const ItemSlot& s : player->inventory)
		{
			if (s.itemId == 0)
				continue;	// 아이템이 있는 칸만 (빈 칸은 클라가 inventory_capacity로 그림)
			Protocol::InventorySlot* out = pkt.add_inventory();
			out->set_slot(s.slot);
			out->set_item_id(s.itemId);
			out->set_count(s.count);
		}
		SendTo(player, ClientPacketHandler::MakeSendBuffer(pkt));
	}
	_enterStats.enterPkt.Add(NowUs() - startUs);	// Enter 비용 ①

	// 2. 시야: 주변을 나에게, 나를 주변에게 (방 전체가 아니라 들어오는 반경 안만). 안에서 ②~⑤를 잼
	EnterView(player);

	// 3. 입장 응답은 틱 끝을 기다리지 않고 바로 보냄 (내 큐에 쌓인 S_ENTER_GAME + 주변 S_SPAWN을 WSASend 한 번)
	//   틱 끝 몰아 보내기는 매 틱 생기는 이동 패킷용. 입장은 사람마다 한 번이라 기다린 만큼 입장 지연만 늘어남
	//   (기준선: 빈 서버 85ms 중 47ms, 몰렸을 때 303ms 중 122ms가 이 대기)
	//   주변 사람에게 가는 "나"의 S_SPAWN은 그대로 틱 끝에 감 (그 사람들의 이동 패킷과 같이 한 번에)
	//   틱 끝 FlushSends가 이 세션을 한 번 더 불러도 괜찮음: 큐가 비었거나 보내는 중이면 FlushSend가 아무것도 안 함
	const int64 doneUs = NowUs();
	session->FlushSend();
	_enterStats.flush.Add(NowUs() - doneUs);	// Enter 비용 ⑥ (run에는 안 들어감 -> run은 기준선과 같은 범위)

	// 입장 구간 기록 (송신 대기는 이제 0. 같은 줄 모양을 유지해서 기준선과 바로 비교)
	_enterStats.db.Add(session->enterLoadedUs - session->enterRecvUs);
	_enterStats.roomWait.Add(startUs - session->enterLoadedUs);
	_enterStats.run.Add(doneUs - startUs);
	_enterStats.sendWait.Add(0);
	_enterStats.total.Add(doneUs - session->enterRecvUs);
}

void Room::Leave(PlayerRef player)
{
	const uint64 id = player->GetObjectId();
	if (_players.erase(id) > 0)
	{
		// 나를 보던 사람에게만 S_DESPAWN + 그 사람의 시야 목록에서 나를 지움
		Protocol::S_DESPAWN pkt;
		pkt.add_object_ids(id);
		SendBufferRef sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
		ForEachViewer(*player, [&](const PlayerRef& viewer)
			{
				if (viewer == player)
					return;		// 나가는 본인은 제외
				viewer->EraseVisible(id);
				SendTo(viewer, sendBuffer);
			});

		_grid.Remove(player);	// ForEachViewer가 끝난 뒤에 (도는 중에 칸 목록을 바꾸면 안 됨)

		// 파티: 걸린 초대 취소 + 파티에서 뺌
		//   _players에서 지운 뒤라 SendPartyInfo가 만드는 목록에 나는 안 들어감
		CancelPartyInvitesOf(id);
		RemoveFromParty(player);
	}

	// 방에 없었어도(Enter보다 Leave가 먼저 온 경우) 저장 + 접속 목록 정리는 반드시
	//   안 보내면 DB 줄의 접속 목록에 계속 남아서 그 계정이 다시 못 들어옴
	//   값은 지금 복사해서 넘김 (DB 줄은 이 복사본만 봄 -> Player를 같이 만지지 않음)
	GDBRouter->RequestLeave(player->ToCharacterData());

	// 채널 인원에서 뺌 (Leave는 배정된 플레이어마다 꼭 한 번 -> 배정 한 번에 빼기 한 번)
	GRoomManager->ReleaseField(_channel);
}

void Room::SetSaveInterval(uint64 seconds)
{
	_saveIntervalTicks = (seconds > 0 ? seconds : 1) * TICKS_PER_SECOND;	// 0이면 % 0이 돼서 최소 1초
}

void Room::SetDropLifetime(uint64 seconds)
{
	_dropLifetimeTicks = (seconds > 0 ? seconds : 1) * TICKS_PER_SECOND;
}

// 0 이하(인자를 안 줌)면 기본값 그대로
void Room::SetMaxVisiblePlayers(int32 count)
{
	if (count > 0)
		_maxVisiblePlayers = count;
}

// 0 이하(인자를 안 줌)면 기본값 그대로. 0을 상한으로 쓰면 AddDrop이 비어 있는 _drops.begin()을 지우려 하므로 받지 않음
void Room::SetMaxDrops(int32 count)
{
	if (count > 0)
		_maxDrops = count;
}

void Room::SetLoadMonsters(int32 count, float area)
{
	_loadMonsterCount = (std::max)(count, 0);
	_loadMonsterArea = (std::min)((std::max)(area, 0.f), WORLD_HALF_SIZE);	// 월드 밖에 놓으면 움직이자마자 벽에 걸림
}

// 주기 저장: 전원의 지금 값을 복사해서 한 번에 넘김 (Room 줄은 DB를 기다리지 않음)
//   Room은 한 줄이라 "주기 저장 복사 -> Leave 복사" 순서로 그 계정의 DB 줄에 들어감 -> 옛 값이 나중 값을 덮어쓰지 않음
void Room::SaveAllPlayers()
{
	if (_players.empty())
		return;

	xvector<CharacterData> rows;
	rows.reserve(_players.size());
	for (auto& [id, player] : _players)
		rows.push_back(player->ToCharacterData());

	GDBRouter->RequestSave(std::move(rows));	// rows는 여기서 끝이라 복사 대신 move (입구가 계정별로 나눠서 줄마다)
}

void Room::HandleMoveInput(PlayerRef player, float dirX, float dirZ, uint32 buttons, uint32 seq)
{
	// 입력이 줄에서 기다리는 사이 이미 Leave가 처리된 플레이어
	if (_players.find(player->GetObjectId()) == _players.end())
		return;

	// 개수 제한: 검사보다 먼저 센다 (이상한 입력을 무한히 보내는 것도 막기 위해)
	if (++player->inputCount > MAX_INPUTS_PER_SECOND)
		return RejectInput(player, seq, "rate");

	// 죽은 동안은 못 움직임 (부활할 때 Revive가 정지 상태로 세움)
	if (player->IsDead())
		return RejectInput(player, seq, "dead");

	// 순서: 이미 받은 번호 이하면 옛날 입력이거나 중복
	if (seq <= player->lastInput.seq)
		return RejectInput(player, seq, "old seq");

	// 값: NaN이나 무한대면 이후 위치 계산이 전부 망가짐
	if (std::isfinite(dirX) == false || std::isfinite(dirZ) == false)
		return RejectInput(player, seq, "invalid dir");

	// 길이 정리: 1보다 길면 방향은 유지하고 길이만 1로 (속도 핵 방지), 거의 0이면 멈춤
	const float length = std::sqrt(dirX * dirX + dirZ * dirZ);
	if (length < MIN_DIR_LENGTH)
	{
		dirX = 0.f;
		dirZ = 0.f;
	}
	else if (length > 1.f)
	{
		dirX /= length;
		dirZ /= length;
	}

	// 같은 틱 안에 또 오면 덮어씀 -> 틱은 마지막 입력 하나만 적용
	player->lastInput = MoveInput{ dirX, dirZ, buttons, seq };
	player->hasNewInput = true;
}

// C_SKILL 처리: 클라가 고른 타겟을 믿지 않고 서버 데이터로 다시 검사
//   나 자신:  1 스킬 존재   2 쿨타임   3 MP
//   타겟:     4 방에 있는 몬스터   5 무적(복귀 중) 아님   6 서버 위치 거리 <= 사거리 + 여유  (CheckTarget)
//   1~3에 걸리면 거절: 이유별 횟수만 세고 끝 (클라에는 아무것도 안 보냄, 쿨타임/MP 안 씀)
//   4~6에 걸리면 대상 필수 스킬은 거절, 아니면 빗나감 (S_SKILL target 0, 쿨타임은 씀)
//   통과하면 쿨타임과 MP를 쓰고 S_SKILL -> 맞았으면 데미지
// 범위({ })가 끝날 때 소멸자가 걸린 시간을 total에 더함 (RAII: 중간에 return해도 소멸자는 반드시 불림)
struct ScopedTimerUs
{
	uint64&	total;
	chrono::steady_clock::time_point	start = chrono::steady_clock::now();
	~ScopedTimerUs() { total += chrono::duration_cast<chrono::microseconds>(chrono::steady_clock::now() - start).count(); }
};

void Room::HandleSkill(PlayerRef player, int32 skillId, uint64 targetId)
{
	// 이 함수 전체(브로드캐스트 포함)에 쓴 시간. 틱 밖의 잡이라 work에 안 잡혀서 따로 셈
	ScopedTimerUs timer{ _skillWorkUs };

	// 요청이 줄에서 기다리는 사이 이미 Leave가 처리된 플레이어
	if (_players.find(player->GetObjectId()) == _players.end())
		return;

	// 죽은 동안은 스킬을 못 씀
	if (player->IsDead())
	{
		_skillRejects.dead++;
		return;
	}

	// 1. 스킬 존재 (data_skill). 몬스터 스킬(101번부터)은 플레이어가 못 씀
	const SkillData* skill = FindSkillData(skillId);
	if (skill == nullptr || skillId >= MONSTER_SKILL_ID_BEGIN)
	{
		_skillRejects.unknownSkill++;
		return;
	}

	// 2. 쿨타임 (1틱 여유)
	//    readyTick - 1 대신 반대쪽에 더함: uint64라 0 - 1이 아주 큰 수가 됨
	//    []는 키가 없으면 0으로 칸을 만듦 -> 스킬 검사 뒤에 둬야 아무 id로나 칸이 생기지 않음
	uint64& readyTick = player->skillReadyTick[skillId];
	if (_tick + COOLDOWN_SLACK_TICKS < readyTick)
	{
		_skillRejects.cooldown++;
		return;
	}

	// 3. MP (비용 0인 스킬은 항상 통과)
	if (player->mp < skill->mpCost)
	{
		_skillRejects.noMp++;
		return;
	}

	// 4~6. 타겟. 문제가 있으면 target은 nullptr 그대로
	MonsterRef target;
	const TargetCheck check = CheckTarget(player, *skill, targetId, target);
	if (check != TargetCheck::Ok)
	{
		if (skill->requiresTarget)
		{
			CountTargetFail(_skillRejects.target, check);	// 대상 필수 -> 거절
			return;
		}
		CountTargetFail(_skillMisses, check);				// 대상 없어도 됨 -> 빗나감으로 계속
	}

	// ---- 여기부터 확정 ----
	// ms -> 틱은 올림: 설계값보다 짧아지지 않게 (500ms -> 10틱, 520ms -> 11틱)
	const uint64 cooldownTicks = (static_cast<uint64>(skill->cooldownMs) + TICK_INTERVAL_MS - 1) / TICK_INTERVAL_MS;
	readyTick = _tick + cooldownTicks;

	// MP는 모든 검사를 통과한 뒤에 깎음 -> 거절된 요청은 MP를 안 씀
	if (skill->mpCost > 0)
	{
		player->mp -= skill->mpCost;
		SendMp(player);
	}

	// 맞았고 멈춰 있을 때만 타겟 쪽으로 돌아봄 (이동 중엔 이동 방향 yaw를 유지하고, 클라가 상체만 돌림)
	//   빗나감이면 지금 yaw 그대로 -> 그 방향으로 허공을 휘두름
	Protocol::PosInfo* myPos = player->GetPosInfo();
	if (target != nullptr && player->GetMoveInfo()->state() == Protocol::MOVE_STATE_IDLE)
	{
		const Protocol::PosInfo* targetPos = target->GetPosInfo();
		myPos->set_yaw(std::atan2(targetPos->x() - myPos->x(), targetPos->z() - myPos->z()) * RAD_TO_DEG);
	}

	// 모두에게: 누가 무슨 스킬을 어느 방향으로 썼고, 누가 맞았나 (빗나감이면 target 0)
	BroadcastSkill(*player, *skill, target != nullptr ? target->GetObjectId() : 0);

	if (target == nullptr)
		return;		// 빗나감: 데미지 없음

	_skillHits++;
	HitMonster(target, player->GetObjectId(), skill->damage);
}

// HandleSkill의 4~6번 타겟 검사. Ok면 outTarget에 몬스터를 채움 (아니면 건드리지 않음)
Room::TargetCheck Room::CheckTarget(const PlayerRef& player, const SkillData& skill, uint64 targetId, MonsterRef& outTarget)
{
	// 4. 방에 있는 몬스터 (0은 허공, 없는 id / 이미 죽은 몬스터 / 플레이어 id는 BadTarget)
	if (targetId == 0)
		return TargetCheck::NoTarget;

	auto it = _monsters.find(targetId);
	if (it == _monsters.end())
		return TargetCheck::BadTarget;

	const MonsterRef& monster = it->second;

	// 5. 복귀(Return) 중이면 무적: 끌고 가서 반격 없이 때리는 것 방지
	if (monster->IsInvulnerable())
		return TargetCheck::Invulnerable;

	// 6. 거리: 클라가 본 위치가 아니라 서버 위치로 잼 (+ 지연 여유). 제곱끼리 비교 -> sqrt 안 씀
	const Protocol::PosInfo* myPos = player->GetPosInfo();
	const Protocol::PosInfo* targetPos = monster->GetPosInfo();
	const float dx = targetPos->x() - myPos->x();
	const float dz = targetPos->z() - myPos->z();
	const float maxRange = skill.range + SKILL_RANGE_SLACK;
	if (dx * dx + dz * dz > maxRange * maxRange)
		return TargetCheck::OutOfRange;

	outTarget = monster;	// shared_ptr 복사: 죽어서 맵에서 빠져도 HandleSkill 끝까지 살아 있음
	return TargetCheck::Ok;
}

// 타겟 문제를 이유별로 셈 (거절, 빗나감 공통)
void Room::CountTargetFail(TargetFailStats& stats, TargetCheck result)
{
	switch (result)
	{
	case TargetCheck::NoTarget:		stats.noTarget++;		break;
	case TargetCheck::BadTarget:	stats.badTarget++;		break;
	case TargetCheck::Invulnerable:	stats.invulnerable++;	break;
	case TargetCheck::OutOfRange:	stats.outOfRange++;		break;
	case TargetCheck::Ok:			break;
	}
}

PlayerRef Room::FindPlayer(uint64 objectId)
{
	auto it = _players.find(objectId);
	return (it != _players.end()) ? it->second : nullptr;
}

// (x, z)에서 range 안에 있는 가장 가까운 살아 있는 플레이어. 없으면 nullptr
//   방 전체가 아니라 Grid에서 range에 걸친 칸의 플레이어만 봄 (몬스터 감지 8m -> 보통 1~4칸)
PlayerRef Room::FindNearestPlayer(float x, float z, float range)
{
	PlayerRef nearest = nullptr;
	float nearestDistSq = range * range;	// 이보다 가까워야 후보 -> 범위 밖은 자연히 빠짐

	_grid.ForEachPlayer(x, z, range, [&](const PlayerRef& player)
		{
			if (player->IsDead())
				return;		// 시체는 감지하지 않음

			const float distSq = DistSq(*player, x, z);
			if (distSq <= nearestDistSq)
			{
				nearest = player;
				nearestDistSq = distSq;
			}
		});
	return nearest;
}

void Room::ResetInputCounts()
{
	for (auto& [id, player] : _players)
		player->inputCount = 0;
}

// 1초마다 플레이어 스탯 갱신 (자연 회복). 계산은 Player::Regen, 누구에게 보낼지는 여기서
void Room::UpdatePlayerStats()
{
	for (auto& [id, player] : _players)
	{
		const Player::RegenResult result = player->Regen();
		if (result.hpChanged)
			player->hpDirty = true;		// HP는 모두가 보는 정보 -> 틱 끝 FlushHpChanges가 보는 사람에게 (Regen이 값은 이미 바꿈)
		if (result.mpChanged)
			SendMp(player);				// MP는 본인만
	}
}

// MP는 본인만 보는 정보 -> Broadcast가 아니라 SendTo
void Room::SendMp(const PlayerRef& player)
{
	Protocol::S_CHANGE_MP pkt;
	pkt.set_mp(player->mp);
	SendTo(player, ClientPacketHandler::MakeSendBuffer(pkt));
}

void Room::UpdatePlayers(Protocol::S_MOVE& pkt)
{
	const bool resendTick = (_tick % MOVE_RESEND_TICKS == 0);

	for (auto& [id, player] : _players)
	{
		const bool changed = ApplyInput(player);
		MovePlayer(player);
		_grid.Update(player);	// 칸이 바뀌었으면 옮김 -> 이어서 도는 몬스터 감지가 새 위치로 찾음

		// 방향이 바뀌었으면 바로, 움직이는 중이면 4틱마다 보냄 (멈춰 있으면 안 보냄)
		const bool moving = (player->GetMoveInfo()->state() == Protocol::MOVE_STATE_MOVING);
		if (changed || (moving && resendTick))
		{
			player->moveTick = _tick;				// UpdateView가 "이번 틱에 움직였나"를 이걸로 봄
			player->moveIndex = pkt.moves_size();	// 지금 추가하는 항목의 번호
			Protocol::MoveEntry* entry = pkt.add_moves();
			entry->set_object_id(id);
			*entry->mutable_move_info() = *player->GetMoveInfo();
			entry->set_ack_seq(player->lastInput.seq);	// 받아들인 입력은 위 ApplyInput에서 전부 적용됐으므로 = 적용한 마지막 번호
		}
	}
}

void Room::UpdateMonsters(Protocol::S_MOVE& pkt)
{
	const bool resendTick = (_tick % MOVE_RESEND_TICKS == 0);

	for (auto& [id, monster] : _monsters)
	{
		monster->Update(*this, TICK_DT);
		_grid.Update(monster);

		// 보낼지는 전송 정책이 결정 (마지막으로 보낸 이동 vs 지금 이동)
		const Protocol::MoveInfo& now = *monster->GetMoveInfo();
		if (_monsterSendPolicy->ShouldSend(monster->lastSentMove, now, resendTick) == false)
			continue;

		monster->moveTick = _tick;
		monster->moveIndex = pkt.moves_size();
		Protocol::MoveEntry* entry = pkt.add_moves();
		entry->set_object_id(id);
		*entry->mutable_move_info() = now;
		// ack_seq는 0 그대로 (몬스터는 클라 입력이 없음)

		monster->lastSentMove = now;
		_monsterMovesSent++;
	}
}

// 우편함에 새 입력이 있으면 이동 방향/상태에 반영. 반영했으면 true
bool Room::ApplyInput(const PlayerRef& player)
{
	if (player->hasNewInput == false)
		return false;
	player->hasNewInput = false;	// 꺼냈으니 다음 틱엔 "새 입력 없음"

	const MoveInput& input = player->lastInput;
	Protocol::MoveInfo* moveInfo = player->GetMoveInfo();
	moveInfo->set_dir_x(input.dirX);
	moveInfo->set_dir_z(input.dirZ);

	// 거의 0인 방향은 HandleMoveInput에서 정확히 0으로 바꿔 두었으므로 == 비교로 충분
	const bool stop = (input.dirX == 0.f && input.dirZ == 0.f);
	moveInfo->set_state(stop ? Protocol::MOVE_STATE_IDLE : Protocol::MOVE_STATE_MOVING);
	moveInfo->set_speed(stop ? 0.f : MOVE_SPEED);

	// 바라보는 방향 (서버 좌표: +z = 0도, +x = 90도). 멈출 때는 마지막으로 보던 방향 유지
	if (stop == false)
		moveInfo->mutable_pos_info()->set_yaw(std::atan2(input.dirX, input.dirZ) * RAD_TO_DEG);

	return true;
}

void Room::MovePlayer(const PlayerRef& player)
{
	Protocol::MoveInfo* moveInfo = player->GetMoveInfo();
	if (moveInfo->state() != Protocol::MOVE_STATE_MOVING)
		return;

	const float step = MOVE_SPEED * TICK_DT;	// 한 틱에 0.25m
	Protocol::PosInfo* pos = moveInfo->mutable_pos_info();
	pos->set_x(std::clamp(pos->x() + moveInfo->dir_x() * step, -WORLD_HALF_SIZE, WORLD_HALF_SIZE));
	pos->set_z(std::clamp(pos->z() + moveInfo->dir_z() * step, -WORLD_HALF_SIZE, WORLD_HALF_SIZE));
	// y(높이)는 쓰지 않음 (점프 없음)
}

void Room::RejectInput(PlayerRef player, uint32 seq, const char* reason)
{
	LogLine() << "[Room] reject input: player " << player->GetObjectId()
		<< ", seq " << seq << ", reason " << reason;
}

// target의 HP를 깎음(0 아래로는 안 내려감). 죽음 처리는 호출한 쪽에서 (HitMonster / HitPlayer)
//   HP는 GameObject(ObjectInfo)에 있으므로 Monster / Player 구분 없이 GameObject로 받음
//   보내는 것
//     데미지 숫자: 바로, 당사자에게만 (때린 플레이어 = 내가 준 데미지, 맞은 플레이어 = 내가 받은 데미지)
//     HP바:        SetHp가 hpDirty를 켜면 틱 끝 FlushHpChanges가 간격마다 보는 사람 전원에게 한 번
//   -> 400명이 보스를 때려도 보스 HP 송신은 "맞은 횟수 x 400"이 아니라 "간격당 400"
void Room::ApplyDamage(GameObject& target, uint64 attackerId, int32 damage)
{
	int32 hp = target.GetStatInfo()->hp() - damage;
	if (hp < 0)
		hp = 0;		// std::max는 Windows.h의 max 매크로와 부딪혀서 안 씀
	SetHp(target, hp);

	SendBufferRef sendBuffer = MakeHpPacket(target, damage, attackerId);
	if (PlayerRef attacker = FindPlayer(attackerId))
		SendTo(attacker, sendBuffer);
	// if (초기화; 조건): victim은 이 if 안에서만 쓰는 변수 (C++17)
	if (PlayerRef victim = FindPlayer(target.GetObjectId()); victim != nullptr && victim->GetObjectId() != attackerId)
		SendTo(victim, sendBuffer);
}

// HP를 바꾸는 한 입구: 값 + "아직 안 보냄" 표시. 보는 사람에게는 틱 끝 FlushHpChanges가 간격마다 한 번
//   확장: 지속 데미지, 회복 스킬, 물약도 이것만 부르면 HP바가 맞음
void Room::SetHp(GameObject& target, int32 hp)
{
	target.GetStatInfo()->set_hp(hp);
	target.hpDirty = true;
}

// 틱 끝 (UpdateViews 다음): HP가 바뀐 객체를 간격마다 한 번, 마지막 값만 (damage 0, attacker 0 = HP바만)
//   objectId를 더해서 객체마다 다른 틱에 보냄 (모든 객체가 같은 틱에 몰리지 않게, 시야 재선정과 같은 방식)
//   hpDirty는 보낼 때까지 그대로 -> 사이 틱에 여러 번 바뀌어도 다음 차례에 한 번
//   죽은 몬스터는 KillMonster가 _monsters에서 빼서 여기 안 옴 (죽음은 S_DIE가 바로 감)
void Room::FlushHpChanges()
{
	auto flush = [&](GameObject& object)
		{
			if (object.hpDirty == false)
				return;
			if ((_tick + object.GetObjectId()) % HpSyncIntervalFor(object) != 0)
				return;
			object.hpDirty = false;
			BroadcastToViewers(object, MakeHpPacket(object, 0, 0));
		};

	for (auto& [id, player] : _players)
		flush(*player);
	for (auto& [id, monster] : _monsters)
		flush(*monster);
}

// HP바 갱신 간격 (틱). 지금은 모두 같음
//   확장 지점: 종류별로 (보스는 길게, 파티원은 매 틱 등) -> 이 함수 하나만 고치면 됨
uint64 Room::HpSyncIntervalFor(GameObject& object)
{
	(void)object;
	return HP_SYNC_INTERVAL_TICKS;
}

// 채팅 내용 검사. 문제가 있으면 거절 이유, 없으면 nullptr
//   UTF-8 형식 자체는 protobuf가 파싱할 때 검사함 (proto3 string은 잘못된 UTF-8이면 파싱 실패)
static const char* CheckChatText(const string& text, int32 maxChars)
{
	int32 chars = 0;
	bool onlySpaces = true;
	for (const unsigned char c : text)
	{
		if (c < 0x20 || c == 0x7F)
			return "control_char";		// 줄바꿈 등: 다른 줄인 척하는 가짜 시스템 메시지 방지
		if (c != ' ')
			onlySpaces = false;
		if ((c & 0xC0) != 0x80)			// UTF-8에서 10xxxxxx는 앞 글자의 이어지는 바이트 -> 글자 시작만 셈
			chars++;
	}
	if (onlySpaces)
		return "empty";					// 빈 문자열, 공백만
	if (chars > maxChars)
		return "too_long";
	return nullptr;
}

// C_CHAT: 검사 -> 쿨타임 -> 범위 안 전원에게 S_CHAT (보낸 사람 포함)
//   내용 검사에서 거절되면 쿨타임을 안 씀 (오타 때문에 0.5초 묶이지 않게)
void Room::HandleChat(PlayerRef player, Protocol::ChatChannel channel, string message)
{
	if (_players.count(player->GetObjectId()) == 0)
		return;		// 줄에 들어오기 전에 나감

	const char* reason = nullptr;
	if (Protocol::ChatChannel_IsValid(channel) == false)
		reason = "bad_channel";			// proto3 enum은 모르는 숫자도 그대로 들어옴
	else
		reason = CheckChatText(message, CHAT_MAX_CHARS);
	if (reason == nullptr && _tick < player->chatReadyTick)
		reason = "cooldown";

	if (reason != nullptr)
	{
		LogLine() << "[Room] reject chat: player " << player->GetObjectId() << ", reason " << reason;
		return;
	}
	player->chatReadyTick = _tick + CHAT_COOLDOWN_TICKS;

	// 패킷은 한 번만 만들고 같은 버퍼를 여러 명에게 (내용, 이름은 로그에 안 남김: 개인정보 + 콘솔 한글 깨짐)
	Protocol::S_CHAT pkt;
	pkt.set_object_id(player->GetObjectId());
	pkt.set_channel(channel);
	pkt.set_message(std::move(message));
	pkt.set_sender_name(player->GetObjectInfo().name());
	SendBufferRef sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);

	if (channel == Protocol::CHAT_CHANNEL_NEARBY)
	{
		BroadcastToViewers(*player, sendBuffer);	// 나를 visible에 가진 사람 + 나 (AOI 그대로)
	}
	else
	{
		for (auto& [id, other] : _players)
			SendTo(other, sendBuffer);
	}
}

// S_SKILL을 시전자가 보이는 사람에게. 플레이어 스킬(HandleSkill)과 몬스터 예고 공격(Monster::StartAttack) 공통
//   yaw는 시전자의 지금 방향. cast_ms, range, hit_angle은 클라가 예고 범위를 그리는 데 씀 (즉시 스킬은 cast 0)
void Room::BroadcastSkill(GameObject& caster, const SkillData& skill, uint64 targetId)
{
	Protocol::S_SKILL pkt;
	pkt.set_object_id(caster.GetObjectId());
	pkt.set_skill_id(skill.skillId);
	pkt.set_target_id(targetId);
	pkt.set_yaw(caster.GetPosInfo()->yaw());
	pkt.set_cast_ms(skill.castMs);
	pkt.set_range(skill.range);
	pkt.set_hit_angle(skill.hitAngleDeg);
	BroadcastToViewers(caster, ClientPacketHandler::MakeSendBuffer(pkt));
}

// S_CHANGE_HP: target의 지금 HP. 데미지 숫자(ApplyDamage, 당사자에게)와 HP바(FlushHpChanges, damage 0)가 같이 씀
SendBufferRef Room::MakeHpPacket(GameObject& target, int32 damage, uint64 attackerId)
{
	Protocol::S_CHANGE_HP pkt;
	pkt.set_object_id(target.GetObjectId());
	pkt.set_hp(target.GetStatInfo()->hp());
	pkt.set_damage(damage);
	pkt.set_attacker_id(attackerId);
	return ClientPacketHandler::MakeSendBuffer(pkt);
}

// 몬스터 죽음: 보던 사람에게 알리고, 방에서 빼고, 같은 스폰 줄로 리스폰 예약
//   HandleSkill(틱 밖의 job)에서만 부름 -> UpdateMonsters가 _monsters를 도는 도중에 지우는 일이 없음 (반복자 무효화 방지)
//   monster를 값(shared_ptr 복사)으로 받음: erase로 맵의 shared_ptr이 사라진 뒤에도 GetSpawn()을 써야 해서
void Room::KillMonster(MonsterRef monster, uint64 killerId)
{
	const uint64 monsterId = monster->GetObjectId();

	// 보던 사람에게 S_DIE + 시야 목록에서 지움 (클라는 S_DIE로 몬스터를 치움 -> S_DESPAWN은 따로 안 보냄)
	Protocol::S_DIE pkt;
	pkt.set_object_id(monsterId);
	pkt.set_killer_id(killerId);
	SendBufferRef sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
	ForEachViewer(*monster, [&](const PlayerRef& viewer)
		{
			viewer->EraseVisible(monsterId);
			SendTo(viewer, sendBuffer);
		});

	_grid.Remove(monster);
	_monsters.erase(monsterId);	// 이제 공격 대상, 틱, 시야 어디에도 안 나옴

	// 처치 보상: 경험치는 마지막 공격자에게, 골드 / 아이템은 바닥에 (먼저 줍는 사람이 가져감)
	GiveExp(killerId, monster->GetData().expReward);
	SpawnDrops(*monster);

	const MonsterSpawnData& spawn = monster->GetSpawn();
	LogLine() << "[Room] monster " << monsterId << " killed by " << killerId
		<< ", respawn in " << spawn.respawnMs << "ms (spawn " << spawn.spawnId << ")";

	// 같은 객체를 되살리지 않고 respawn_ms 뒤에 새 id로 만듦. spawn은 예약된 job 안에 복사돼서 monster가 지워져도 안전
	DoTimer(static_cast<uint64>(spawn.respawnMs), &Room::SpawnMonster, spawn);
}

// 처치 경험치: 마지막 공격자에게. 경험치는 처치자에게만, 레벨업은 처치자가 보이는 사람에게
void Room::GiveExp(uint64 killerId, int32 amount)
{
	PlayerRef killer = FindPlayer(killerId);
	if (killer == nullptr || amount <= 0)
		return;

	const int32 levelsUp = killer->GainExp(amount);

	Protocol::S_CHANGE_EXP expPkt;
	expPkt.set_level(killer->GetLevel());
	expPkt.set_exp(killer->exp);
	expPkt.set_exp_to_next(GetExpToNext(killer->GetLevel()));
	expPkt.set_gained(amount);
	SendTo(killer, ClientPacketHandler::MakeSendBuffer(expPkt));

	if (levelsUp > 0)
	{
		LogLine() << "[Room] level up: player " << killerId << " -> " << killer->GetLevel();
		Protocol::S_LEVEL_UP upPkt;
		upPkt.set_object_id(killerId);
		upPkt.set_level(killer->GetLevel());
		BroadcastToViewers(*killer, ClientPacketHandler::MakeSendBuffer(upPkt));	// 처치자 본인 포함

		// 파티 중이면 파티원 전원에게 목록을 다시 (파티 창의 레벨. S_LEVEL_UP은 보이는 사람에게만 가므로 멀리 있는 파티원용)
		if (Party* party = _partyManager.FindParty(killer->partyId))
			SendPartyInfo(*party);
	}
}

// 몬스터가 죽은 자리에 골드 한 더미 + 드랍표 줄마다 확률을 굴린 아이템
//   보이는 건 다음 틱 UpdateView가 처리 (SpawnMonster와 같은 방식)
void Room::SpawnDrops(Monster& monster)
{
	const MonsterData& data = monster.GetData();
	const float x = monster.GetPosInfo()->x();
	const float z = monster.GetPosInfo()->z();
	int32 count = 0;
	int32 gold = 0;

	if (data.goldMax > 0)
	{
		gold = std::uniform_int_distribution<int32>(data.goldMin, data.goldMax)(_rng);
		if (gold > 0)
		{
			AddDrop(0, gold, x, z);
			count++;
		}
	}
	for (const MonsterDropData& drop : data.drops)
	{
		if (std::uniform_int_distribution<int32>(1, 1000)(_rng) > drop.chancePermille)
			continue;	// 1~1000 중 chance 이하가 나오면 떨어짐 (500 = 50%)
		const int32 amount = std::uniform_int_distribution<int32>(drop.minCount, drop.maxCount)(_rng);
		AddDrop(drop.itemId, amount, x, z);
		count++;
	}

	if (count > 0)
		LogLine() << "[Room] monster " << monster.GetObjectId() << " dropped " << count << " (gold " << gold << ")";
}

// 하나 만들기: 상한이면 가장 오래된 것부터 지움 -> 자리를 흩뿌림 -> 목록과 Grid에 추가
void Room::AddDrop(int32 itemId, int32 amount, float x, float z)
{
	if (static_cast<int32>(_drops.size()) >= _maxDrops)
	{
		LogLine() << "[Room] drop limit " << _maxDrops << ": removed oldest drop " << _drops.begin()->first;
		RemoveDrop(_drops.begin()->second);
	}

	// 원 안에 고르게: 각도는 그대로, 반지름은 sqrt를 씌움 (안 씌우면 가운데로 몰림)
	std::uniform_real_distribution<float> unit(0.f, 1.f);
	const float angle = unit(_rng) * 6.2831853f;
	const float radius = std::sqrt(unit(_rng)) * DROP_SCATTER_RADIUS;

	DropRef drop = MakeShared<Drop>(itemId, amount, x + std::sin(angle) * radius, z + std::cos(angle) * radius,
		_tick + DROP_PICKUP_DELAY_TICKS, _tick + _dropLifetimeTicks);
	_drops[drop->GetObjectId()] = drop;
	_grid.Add(drop);
}

// 바닥에서 없애기: 보던 사람에게 S_DESPAWN + 각자 visible에서 지움 (KillMonster의 S_DIE와 같은 순서)
//   drop을 값(shared_ptr 복사)으로 받음: _drops.begin()->second를 참조로 받으면 아래 erase가 그 원본을 지워서
//   함수 나머지에서 사라진 객체를 쓰게 됨. 복사본이 함수 끝까지 객체를 붙잡고 있음
//   pickerId: 누가 주웠으면 S_DESPAWN 대신 S_PICKUP (클라가 그 사람 쪽으로 빨려 가는 연출)
void Room::RemoveDrop(DropRef drop, uint64 pickerId)
{
	const uint64 id = drop->GetObjectId();
	SendBufferRef sendBuffer;
	if (pickerId != 0)
	{
		Protocol::S_PICKUP pkt;
		pkt.set_drop_id(id);
		pkt.set_picker_id(pickerId);
		sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
	}
	else
	{
		Protocol::S_DESPAWN pkt;
		pkt.add_object_ids(id);
		sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
	}
	ForEachViewer(*drop, [&](const PlayerRef& viewer)
		{
			viewer->EraseVisible(id);
			SendTo(viewer, sendBuffer);
		});
	_grid.Remove(drop);	// ForEachViewer가 끝난 뒤에 (도는 중에 칸 목록을 바꾸면 안 됨)
	_drops.erase(id);
}

// 이 드랍을 이 플레이어가 지금 가질 수 있나: 떨어지는 중이 아니고, 골드는 항상 / 아이템은 인벤토리 칸에 "다" 들어갈 때만
//   일부만 들어가면 못 주움 (드랍은 통째로만 주인이 바뀜 -> 바닥 드랍의 개수가 바뀌는 일이 없음)
static bool CanTake(Player& player, Drop& drop, uint64 now)
{
	if (now < drop.GetPickableTick())
		return false;	// 아직 떨어지는 중 (주변에 S_SPAWN이 나가기 전일 수 있음)

	const Protocol::DropInfo& info = drop.GetObjectInfo().drop_info();
	if (info.item_id() == 0)
		return true;	// 골드는 칸을 안 씀
	const ItemData* itemData = FindItemData(info.item_id());
	if (itemData == nullptr)
		return false;
	return player.CanAddItem(info.item_id(), info.amount(), itemData->maxStack);
}

// C_PICKUP: 주울 수 있는 드랍 중 가장 가까운 것 하나
//   "먼저 줍는 사람이 가져감"은 따로 처리 안 함: 두 사람의 C_PICKUP이 이 줄에 차례로 들어오고,
//   앞 요청이 드랍을 지운 뒤라 뒤 요청은 그 드랍을 못 찾음 (락도, 이미 주웠다는 표시도 필요 없음)
void Room::HandlePickup(PlayerRef player)
{
	if (_players.count(player->GetObjectId()) == 0 || player->IsDead() || _tick < player->pickupReadyTick)
		return;

	const float x = player->GetPosInfo()->x();
	const float z = player->GetPosInfo()->z();
	const float range = PICKUP_RANGE + SKILL_RANGE_SLACK;
	DropRef best;
	float bestSq = range * range;
	_grid.ForEachDrop(x, z, range, [&](const DropRef& drop)
		{
			const float distSq = DistSq(*drop, x, z);
			if (distSq > bestSq || CanTake(*player, *drop, _tick) == false)
				return;
			best = drop;
			bestSq = distSq;
		});
	if (best == nullptr)
		return;		// 멀거나, 이미 누가 주웠거나, 가득 참 (응답 없음. 헛손질은 쿨타임도 안 씀)

	player->pickupReadyTick = _tick + PICKUP_COOLDOWN_TICKS;
	const Protocol::DropInfo& info = best->GetObjectInfo().drop_info();
	if (info.item_id() == 0)
		GiveGold(player, info.amount());
	else
		GiveItem(player, info.item_id(), info.amount());

	LogLine() << "[Room] player " << player->GetObjectId() << " picked up drop " << best->GetObjectId()
		<< " (item " << info.item_id() << " x" << info.amount() << ")";
	RemoveDrop(best, player->GetObjectId());	// info는 best 안의 값이라 지우기 전에 다 씀
}

void Room::GiveGold(const PlayerRef& player, int64 amount)
{
	player->gold += amount;

	Protocol::S_CHANGE_GOLD pkt;
	pkt.set_gold(player->gold);
	pkt.set_gained(amount);
	SendTo(player, ClientPacketHandler::MakeSendBuffer(pkt));
}

// 인벤토리에 넣고 바뀐 칸들만 보냄 (CanTake가 "다 들어감"을 이미 확인함)
void Room::GiveItem(const PlayerRef& player, int32 itemId, int32 amount)
{
	const ItemData* itemData = FindItemData(itemId);	// CanTake에서 있는 걸 확인함
	xvector<int32> changed;
	player->AddItem(itemId, amount, itemData->maxStack, changed);

	Protocol::S_CHANGE_ITEM pkt;
	pkt.set_item_id(itemId);
	pkt.set_gained(amount);
	for (const int32 slot : changed)
	{
		const ItemSlot& s = player->inventory[slot];
		Protocol::InventorySlot* out = pkt.add_slots();
		out->set_slot(s.slot);
		out->set_item_id(s.itemId);
		out->set_count(s.count);
	}
	SendTo(player, ClientPacketHandler::MakeSendBuffer(pkt));
}

// C_MOVE_ITEM: Room 줄에서 한 번에 하나씩 -> 옮기는 중간에 줍기가 끼어들지 않음 (원자적, 락 없음)
//   아이템 수는 항상 그대로: 합치기는 +put / -put, 나머지는 두 칸의 내용 바꾸기라 생기거나 사라지는 경로가 없음
void Room::HandleMoveItem(PlayerRef player, int32 from, int32 to)
{
	if (_players.count(player->GetObjectId()) == 0)
		return;

	const int32 size = Player::inventorySize;
	if (from < 0 || from >= size || to < 0 || to >= size)
	{
		LogLine() << "[Room] reject item move: player " << player->GetObjectId() << ", out of range";
		return;		// 칸 번호부터 틀림 -> 되돌릴 칸도 없음
	}

	// 참조: 복사본이 아니라 인벤토리 안의 칸 자체 -> 아래에서 바꾸면 실제 인벤토리가 바뀜
	ItemSlot& src = player->inventory[from];
	ItemSlot& dst = player->inventory[to];
	if (from == to || src.itemId == 0)
	{
		LogLine() << "[Room] reject item move: player " << player->GetObjectId() << ", " << (from == to ? "same slot" : "empty slot");
		SendSlots(player, from, to);	// 클라가 미리 바꿔 둔 화면을 서버 값으로 되돌림
		return;
	}

	const int32 maxStack = FindItemData(src.itemId)->maxStack;	// 인벤토리에는 data_item에 있는 아이템만 들어 있음 (불러올 때 걸러짐)
	if (dst.itemId == src.itemId && dst.count < maxStack)
	{
		// 같은 아이템, 자리 남음 -> 합침. 넘치면 from에 남음
		const int32 space = maxStack - dst.count;
		const int32 put = (src.count < space) ? src.count : space;
		dst.count += put;
		src.count -= put;
		if (src.count == 0)
			src.itemId = 0;		// 다 옮겨졌으면 빈 칸
	}
	else
	{
		// 빈 칸이면 옮김, 다른 아이템(또는 같은 아이템인데 가득)이면 서로 바꿈
		//   빈 칸은 itemId 0, count 0이라 "내용 바꾸기" 하나로 둘 다 됨. 칸 번호(slot)는 그대로 둠
		std::swap(src.itemId, dst.itemId);
		std::swap(src.count, dst.count);
	}
	SendSlots(player, from, to);
}

void Room::SendSlots(const PlayerRef& player, int32 slotA, int32 slotB)
{
	Protocol::S_INVENTORY_SLOTS pkt;
	for (const int32 slot : { slotA, slotB })
	{
		const ItemSlot& s = player->inventory[slot];
		Protocol::InventorySlot* out = pkt.add_slots();
		out->set_slot(s.slot);
		out->set_item_id(s.itemId);
		out->set_count(s.count);
	}
	SendTo(player, ClientPacketHandler::MakeSendBuffer(pkt));
}

// 1초마다 (Tick): 수명이 모두 같아서 만료된 드랍은 _drops 앞쪽(오래된 쪽)에 모여 있음
//   -> 앞에서부터 지우다가 아직 안 된 게 나오면 멈춤 (전체를 돌지 않음)
void Room::ExpireDrops()
{
	int32 expired = 0;
	while (_drops.empty() == false && _drops.begin()->second->GetExpireTick() <= _tick)
	{
		RemoveDrop(_drops.begin()->second);
		expired++;
	}
	if (expired > 0)
		LogLine() << "[Room] drops expired: " << expired;
}

// 몬스터가 플레이어를 맞힘 (Monster::UpdateAttack). 몬스터 쪽 HandleSkill처럼 "데미지 + 죽음 처리"를 한 곳에서
void Room::HitPlayer(const PlayerRef& target, uint64 attackerId, int32 damage)
{
	ApplyDamage(*target, attackerId, damage);
	if (target->IsDead())
		KillPlayer(target, attackerId);
}

// 몬스터가 맞음: 데미지 + 죽음(보상, 리스폰) 또는 어그로를 한 곳에서. HitPlayer와 같은 모양
//   데미지 공통은 ApplyDamage, 죽은 뒤 처리는 종류마다 다름 (몬스터는 방에서 지움, 플레이어는 시체로 남음)
//   스킬이든 나중의 출혈 / 지속 데미지든 몬스터를 때리는 길은 전부 여기로 -> 죽음 처리가 한 곳
//   주의: KillMonster가 _monsters에서 지우므로, _monsters를 도는 루프(UpdateMonsters) 안에서는 부르면 안 됨
//         (지속 데미지는 별도 단계에서 돌거나, 죽음을 표시해 두고 루프가 끝난 뒤 처리)
void Room::HitMonster(const MonsterRef& target, uint64 attackerId, int32 damage)
{
	if (target->IsInvulnerable())
		return;		// 돌아가는 중(Return)은 무적 (스킬은 CheckTarget에서 미리 거르지만, 다른 길에서 와도 안전하게)

	ApplyDamage(*target, attackerId, damage);
	if (target->GetStatInfo()->hp() == 0)
		KillMonster(target, attackerId);	// 마지막 공격자 = 처치자 (지속 데미지로 죽어도 그 효과를 건 사람)
	else
		target->OnDamaged(attackerId);		// 어그로 + 때린 사람 기억
}

// 플레이어 죽음: 방에는 남김 (연결 유지, 시체로 보임). 멈추고, 알리고, 부활 예약
//   _players를 지우지 않으므로 UpdateMonsters 도중(몬스터 공격 판정)에 불려도 반복자 문제가 없음
void Room::KillPlayer(const PlayerRef& player, uint64 killerId)
{
	// 이동 우편함에 정지를 넣음 -> 다음 틱 ApplyInput이 멈추고 S_MOVE로 알림 (이후 입력은 HandleMoveInput이 거절)
	player->lastInput.dirX = 0.f;
	player->lastInput.dirZ = 0.f;
	player->hasNewInput = true;

	Protocol::S_DIE pkt;
	pkt.set_object_id(player->GetObjectId());
	pkt.set_killer_id(killerId);
	pkt.set_revive_ms(static_cast<int32>(Player::REVIVE_DELAY_MS));
	BroadcastToViewers(*player, ClientPacketHandler::MakeSendBuffer(pkt));

	LogLine() << "[Room] player " << player->GetObjectId() << " killed by " << killerId
		<< ", revive in " << Player::REVIVE_DELAY_MS << "ms";

	// PlayerRef가 아니라 id로 예약: 5초 사이에 나가면 RevivePlayer가 못 찾고 끝남
	//   (PlayerRef를 넘기면 job이 shared_ptr 복사본을 들고 있어서, 나간 플레이어 객체가 5초 동안 안 지워짐)
	DoTimer(Player::REVIVE_DELAY_MS, &Room::RevivePlayer, player->GetObjectId());
}

// 부활: 시작 위치에서 HP 가득, MP 절반 -> 새 위치에서 나를 보는 사람에게 S_REVIVE, 본인에게 MP
//   순간이동이라 옛 위치 주변 사람은 다음 틱 UpdateView에서 S_DESPAWN, 새 위치 주변 사람은 S_SPAWN을 받음
void Room::RevivePlayer(uint64 playerId)
{
	PlayerRef player = FindPlayer(playerId);
	if (player == nullptr || player->IsDead() == false)
		return;		// 그사이 나감

	player->Revive();
	_grid.Update(player);	// 시작 위치로 순간이동 -> 칸이 바뀌었을 수 있음

	Protocol::S_REVIVE pkt;
	*pkt.mutable_object() = player->GetObjectInfo();
	BroadcastToViewers(*player, ClientPacketHandler::MakeSendBuffer(pkt));
	SendMp(player);

	LogLine() << "[Room] player " << playerId << " revived at (" << Player::SPAWN_X << ", " << Player::SPAWN_Z << ")";
}

// 큰 패킷 나누기: 항목이 많은 S_MOVE(틱마다)와 S_SPAWN(입장할 때)은 MAX_PACKET_BODY_BYTES씩 끊어서 여러 개로 보냄
//   ServerCore의 SendBuffer 청크가 6000바이트라 그보다 큰 패킷을 만들면 ASSERT_CRASH로 서버가 죽음
//   (이동 항목 약 45바이트 -> 한 틱에 약 130개, 객체 항목 약 55바이트 -> 방에 약 110개가 한계였음)
//   ByteSizeLong: protobuf가 계산한 직렬화 크기. 반복 항목은 앞에 태그 1바이트 + 길이 1~2바이트가 더 붙어서 +3
//   나뉜 S_MOVE는 server_tick이 같음 -> 클라는 항목만 적용하면 되고, 같은 틱 번호라고 버리면 안 됨
void Room::SendMoves(const PlayerRef& player, Protocol::S_MOVE& all)
{
	// AOI 뒤로는 시야 안의 항목만이라 대부분 한 개로 충분 -> 나누지 않고 그대로
	if (all.ByteSizeLong() <= MAX_PACKET_BODY_BYTES)
	{
		SendTo(player, ClientPacketHandler::MakeSendBuffer(all));
		return;
	}

	Protocol::S_MOVE part;
	part.set_server_tick(all.server_tick());
	size_t partBytes = 0;

	for (const Protocol::MoveEntry& entry : all.moves())
	{
		const size_t entryBytes = entry.ByteSizeLong() + 3;
		if (partBytes + entryBytes > MAX_PACKET_BODY_BYTES)
		{
			SendTo(player, ClientPacketHandler::MakeSendBuffer(part));
			part.clear_moves();
			partBytes = 0;
		}
		*part.add_moves() = entry;
		partBytes += entryBytes;
	}

	if (part.moves_size() > 0)
		SendTo(player, ClientPacketHandler::MakeSendBuffer(part));
}

void Room::SendSpawns(const PlayerRef& player, const Protocol::S_SPAWN& all)
{
	Protocol::S_SPAWN part;
	size_t partBytes = 0;

	for (const Protocol::ObjectInfo& object : all.objects())
	{
		const size_t objectBytes = object.ByteSizeLong() + 3;
		if (partBytes + objectBytes > MAX_PACKET_BODY_BYTES)
		{
			SendTo(player, ClientPacketHandler::MakeSendBuffer(part));
			part.clear_objects();
			partBytes = 0;
		}
		*part.add_objects() = object;
		partBytes += objectBytes;
	}

	if (part.objects_size() > 0)
		SendTo(player, ClientPacketHandler::MakeSendBuffer(part));
}

// 방에서 나가는 패킷은 전부 여기를 지남 -> 송신량 통계도 여기서 셈
//   Room 잡큐 안에서만 불리므로(한 번에 한 스레드) 카운터는 atomic이 아니어도 됨
//   큐에 넣기만 하고(PushSend) 실제 WSASend는 틱 끝 FlushSends에서 세션마다 한 번
//     -> 한 틱에 같은 사람에게 패킷이 여러 개 가도 시스템 호출은 한 번 (틱 밖에서 생긴 패킷은 최대 한 틱 늦게 감. 입장 응답은 예외: Room::Enter가 바로 FlushSend)
void Room::SendTo(PlayerRef player, SendBufferRef sendBuffer)
{
	if (GameSessionRef session = player->GetSession())
	{
		_sentPackets++;
		_sentBytes += sendBuffer->WriteSize();
		if (session->flushPending == false)		// 한 세션은 목록에 한 번만
		{
			session->flushPending = true;
			_pendingFlush.push_back(session);
		}
		session->PushSend(sendBuffer);
	}
}

// 틱 맨 끝: 이번 틱에 PushSend한 세션 목록을 송신 줄(SendQueue)로 넘김. 실제 FlushSend(WSASend)는 다른 워커 스레드에서
//   Room 틱은 WSASend를 기다리지 않음 (가끔 세션 몇 개가 수 ms~22ms씩 멈춰서 틱이 120ms까지 튀었음)
//   _pendingFlush가 GameSessionRef(shared_ptr)를 들고 있어서 틱 사이에 끊겨도 세션 객체는 송신 줄까지 살아 있음
//   세션별 시간은 송신 줄의 [Send] 줄에 (여기서는 넘긴 세션 수만)
void Room::FlushSends(FlushStats& out)
{
	out.sessions = static_cast<int32>(_pendingFlush.size());
	for (GameSessionRef& session : _pendingFlush)
		session->flushPending = false;		// Room만 쓰는 값이라 넘기기 전에 Room에서 내림 (다음 틱 SendTo가 다시 목록에 넣음)

	GSendRouter->RequestFlush(std::move(_pendingFlush));	// 목록째 옮김 (shared_ptr 복사 없음)
	_pendingFlush.clear();	// 옮겨진 뒤 상태를 확실히 빈 목록으로 (다음 틱에 다시 채움)
}

// ==================== 파티 ====================

// 0 이하(인자를 안 줌)면 기본값 그대로 (기본값은 Room 안에만)
void Room::SetPartyInviteExpire(uint64 seconds)
{
	if (seconds > 0)
		_partyInviteExpireMs = seconds * 1000;
}

// C_PARTY_INVITE: 검사 -> 초대 저장 + 만료 예약 -> 받은 사람에게 팝업(S_PARTY_INVITE), 보낸 사람에게 결과(S_PARTY_RESULT)
//   검사 순서: 입력 자체가 틀림(자기 자신, 없는 / 안 보이는 대상) -> 쿨타임 -> 내 상태(파티장인가, 가득) -> 상대 상태(파티 중, 다른 초대를 받는 중)
//   거절은 쿨타임을 안 씀 (채팅과 같음)
void Room::HandlePartyInvite(PlayerRef player, uint64 targetId)
{
	const uint64 myId = player->GetObjectId();
	if (_players.count(myId) == 0)
		return;		// 줄에 들어오기 전에 나감

	PlayerRef target = FindPlayer(targetId);
	Party* myParty = _partyManager.FindParty(player->partyId);	// 파티가 없으면(0) nullptr
	Protocol::PartyResult reject = Protocol::PARTY_RESULT_NONE;
	if (targetId == myId)
		reject = Protocol::PARTY_RESULT_SELF;
	else if (target == nullptr || player->visible.count(targetId) == 0)
		reject = Protocol::PARTY_RESULT_TARGET_NOT_FOUND;	// 우클릭 전제: 내 화면에 보이는 사람만. 끊긴 사람과 같은 응답
	else if (_tick < player->partyInviteReadyTick)
		reject = Protocol::PARTY_RESULT_COOLDOWN;
	else if (myParty != nullptr && myParty->leaderId != myId)
		reject = Protocol::PARTY_RESULT_NOT_LEADER;			// 파티원은 초대 못 함
	else if (myParty != nullptr && _partyManager.IsFull(*myParty))
		reject = Protocol::PARTY_RESULT_PARTY_FULL;
	else if (target->partyId != 0)
		reject = Protocol::PARTY_RESULT_TARGET_IN_PARTY;	// 같은 파티원을 다시 초대해도 여기
	else if (_partyManager.FindInviteFor(targetId) != nullptr)
		reject = Protocol::PARTY_RESULT_TARGET_BUSY;

	if (reject != Protocol::PARTY_RESULT_NONE)
	{
		LogLine() << "[Party] reject invite: player " << myId << " -> " << targetId << ", reason " << Protocol::PartyResult_Name(reject);
		SendPartyResult(player, reject, targetId, "", 0);	// 이름은 안 실음 (안 보이는 사람의 이름이 새지 않게)
		return;
	}
	player->partyInviteReadyTick = _tick + PARTY_INVITE_COOLDOWN_TICKS;

	const uint64 inviteId = _partyManager.AddInvite(myId, targetId);
	DoTimer(_partyInviteExpireMs, &Room::ExpirePartyInvite, targetId, inviteId);	// 둘 다 id (값 복사)로: 30초 동안 Player를 붙잡지 않음

	Protocol::S_PARTY_INVITE pkt;
	pkt.set_invite_id(inviteId);
	pkt.set_inviter_id(myId);
	pkt.set_inviter_name(player->GetObjectInfo().name());
	pkt.set_expire_ms(static_cast<int32>(_partyInviteExpireMs));
	SendTo(target, ClientPacketHandler::MakeSendBuffer(pkt));

	SendPartyResult(player, Protocol::PARTY_RESULT_INVITE_SENT, targetId, target->GetObjectInfo().name(), inviteId);
	LogLine() << "[Party] invite " << inviteId << ": " << myId << " -> " << targetId;
}

// C_PARTY_INVITE_REPLY: 번호표 확인 -> 초대 꺼냄 -> 거절이면 A에게 DECLINED
//   수락이면 초대한 뒤 바뀌었을 수 있는 것을 다시 검사 -> 결성(또는 A의 파티에 추가) -> 파티원 전원에게 S_PARTY_INFO
void Room::HandlePartyInviteReply(PlayerRef player, uint64 inviteId, bool accept)
{
	const uint64 myId = player->GetObjectId();
	if (_players.count(myId) == 0)
		return;		// 줄에 들어오기 전에 나감

	PartyInvite invite;
	if (_partyManager.TakeInvite(myId, inviteId, invite) == false)
	{
		SendPartyResult(player, Protocol::PARTY_RESULT_EXPIRED, 0, "", inviteId);	// 이미 만료 / 취소된 번호: 팝업 닫기
		return;
	}
	PlayerRef inviter = FindPlayer(invite.inviterId);

	if (accept == false)
	{
		LogLine() << "[Party] invite " << inviteId << " declined";
		if (inviter != nullptr)
			SendPartyResult(inviter, Protocol::PARTY_RESULT_DECLINED, myId, player->GetObjectInfo().name(), inviteId);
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
		SendPartyResult(player, mine, invite.inviterId, "", inviteId);
		if (inviter != nullptr)
			SendPartyResult(inviter, fail, myId, "", inviteId);
		return;
	}

	// 결성: A가 파티가 없으면 A를 파티장으로 새로 만듦 -> B를 넣음. partyId는 members와 같이 바꿈 (불변식)
	if (party == nullptr)
	{
		party = &_partyManager.CreateParty(invite.inviterId);
		inviter->partyId = party->partyId;
	}
	_partyManager.AddMember(*party, myId);
	player->partyId = party->partyId;

	LogLine() << "[Party] party " << party->partyId << " joined by " << myId
		<< " (leader " << party->leaderId << ", members " << party->members.size() << ")";
	SendPartyInfo(*party);
}

// C_PARTY_LEAVE: 파티에서 나감 -> 남은 사람에게 S_PARTY_INFO(또는 해체), 나에게 "파티 없음"
//   파티장이 보낸 초대도 취소: 남겨 두면 나간 뒤에 수락됐을 때 "그 파티"가 아니라 나를 파티장으로 새 파티가 생김
//   파티가 없으면 "파티 없음"만 다시 보냄 (에러 코드 대신 화면을 맞춰 줌)
//   파티가 없는 사람이 보낸 초대("같이 파티를 만들자")는 그대로 둠
void Room::HandlePartyLeave(PlayerRef player)
{
	const uint64 myId = player->GetObjectId();
	if (_players.count(myId) == 0)
		return;		// 줄에 들어오기 전에 나감

	if (player->partyId != 0)
	{
		CancelPartyInvitesOf(myId);
		RemoveFromParty(player);
	}
	SendNoParty(player);
}

// 파티장이 파티원 한 명에게 하는 일(강퇴, 위임)의 공통 앞부분
//   검사 순서: 내가 파티 없음(화면 맞춰 줌) -> 파티장 아님 -> 자기 자신 -> 대상이 내 파티에 없음
//   거절이면 응답(S_PARTY_INFO 0 또는 S_PARTY_RESULT)까지 보내고 false. 통과하면 true + outParty, outTarget을 채움
//   시야는 안 봄 (파티 창에서 누름. 파티원은 멀리 있어도 됨)
//   outParty는 "포인터 변수 자체"의 참조 (Party*&): 여기서 대입하면 부르는 쪽 변수가 바뀜
//   확장: 파티장만 하는 다른 일도 이 함수로 시작
bool Room::CheckLeaderOnMember(const PlayerRef& player, uint64 targetId, const char* action, Party*& outParty, PlayerRef& outTarget)
{
	const uint64 myId = player->GetObjectId();
	Party* party = _partyManager.FindParty(player->partyId);
	if (party == nullptr)
	{
		SendNoParty(player);	// 클라 화면이 늦음 (그사이 해체 등) -> 맞춰 줌
		return false;
	}

	PlayerRef target = FindPlayer(targetId);
	Protocol::PartyResult reject = Protocol::PARTY_RESULT_NONE;
	if (party->leaderId != myId)
		reject = Protocol::PARTY_RESULT_NOT_LEADER;
	else if (targetId == myId)
		reject = Protocol::PARTY_RESULT_SELF;
	else if (target == nullptr || target->partyId != party->partyId)
		reject = Protocol::PARTY_RESULT_TARGET_NOT_FOUND;	// 그사이 나갔거나 우리 파티가 아님

	if (reject != Protocol::PARTY_RESULT_NONE)
	{
		LogLine() << "[Party] reject " << action << ": player " << myId << " -> " << targetId << ", reason " << Protocol::PartyResult_Name(reject);
		SendPartyResult(player, reject, targetId, "", 0);
		return false;
	}

	outParty = party;
	outTarget = target;
	return true;
}

// C_PARTY_KICK: 파티장이 파티원을 내보냄 -> 대상에게 KICKED + "파티 없음", 남은 사람에게 S_PARTY_INFO (1명 남으면 해체)
//   검사는 CheckLeaderOnMember (자기 자신이면 SELF: 파티장이 나가려면 탈퇴를 쓰면 됨)
//   대상이 보낸 초대는 그대로 둠: 파티원은 초대를 못 보내서, 남아 있다면 파티에 들기 전에 보낸 "같이 파티를 만들자" 초대
void Room::HandlePartyKick(PlayerRef player, uint64 targetId)
{
	const uint64 myId = player->GetObjectId();
	if (_players.count(myId) == 0)
		return;		// 줄에 들어오기 전에 나감

	Party* party = nullptr;
	PlayerRef target;
	if (CheckLeaderOnMember(player, targetId, "kick", party, target) == false)
		return;

	// 로그는 RemoveFromParty 전에: 해체되면 party가 가리키던 자리가 사라짐 -> 이 뒤로 party를 쓰지 않음
	LogLine() << "[Party] player " << targetId << " kicked from party " << party->partyId << " by " << myId;
	RemoveFromParty(target);
	SendPartyResult(target, Protocol::PARTY_RESULT_KICKED, myId, player->GetObjectInfo().name(), 0);
	SendNoParty(target);
}

// C_PARTY_SET_LEADER: 파티장을 다른 파티원에게 넘김 -> 파티원 전원에게 S_PARTY_INFO (leader_id만 바뀜, 순서 그대로)
//   예전 파티장이 보내 둔 초대는 그대로 둠: 수락 때 재검사(NOT_LEADER)에 걸려서 받은 사람은 CANCELED
//   위임은 파티를 지우지 않으므로 SetLeader 뒤에도 party를 써도 됨
void Room::HandlePartySetLeader(PlayerRef player, uint64 targetId)
{
	const uint64 myId = player->GetObjectId();
	if (_players.count(myId) == 0)
		return;		// 줄에 들어오기 전에 나감

	Party* party = nullptr;
	PlayerRef target;
	if (CheckLeaderOnMember(player, targetId, "set leader", party, target) == false)
		return;

	_partyManager.SetLeader(*party, targetId);
	LogLine() << "[Party] party " << party->partyId << " leader " << myId << " -> " << targetId;
	SendPartyInfo(*party);
}

// 초대 만료: 번호가 같은 초대가 아직 있으면 지우고 양쪽에 EXPIRED
//   이미 답했거나 새 초대로 바뀌었으면 TakeInvite가 false -> 아무것도 안 함
//   그사이 나간 사람은 FindPlayer가 못 찾아서 그 사람에게는 안 보냄 (RevivePlayer와 같은 방식)
void Room::ExpirePartyInvite(uint64 inviteeId, uint64 inviteId)
{
	PartyInvite invite;
	if (_partyManager.TakeInvite(inviteeId, inviteId, invite) == false)
		return;

	LogLine() << "[Party] invite " << inviteId << " expired";
	PlayerRef inviter = FindPlayer(invite.inviterId);
	if (inviter != nullptr)
		SendPartyResult(inviter, Protocol::PARTY_RESULT_EXPIRED, inviteeId, "", inviteId);
	PlayerRef invitee = FindPlayer(inviteeId);
	if (invitee != nullptr)
		SendPartyResult(invitee, Protocol::PARTY_RESULT_EXPIRED, invite.inviterId, "", inviteId);	// 이 번호의 팝업을 닫음
}

// S_PARTY_RESULT 한 명에게. 이름은 부르는 쪽이 정함 (모르거나 실으면 안 되면 "")
void Room::SendPartyResult(const PlayerRef& to, Protocol::PartyResult result, uint64 otherId, const string& otherName, uint64 inviteId)
{
	Protocol::S_PARTY_RESULT pkt;
	pkt.set_result(result);
	pkt.set_other_id(otherId);
	pkt.set_other_name(otherName);
	pkt.set_invite_id(inviteId);
	SendTo(to, ClientPacketHandler::MakeSendBuffer(pkt));
}

// S_PARTY_INFO: 목록 전체를 파티원 전원에게 (패킷 하나를 만들어 같은 버퍼를 여러 명에게)
//   members는 항상 접속 중 (끊기면 Leave에서 빠짐). 못 찾은 사람을 빼는 건 방어용
//   level은 보낸 순간의 값 (레벨업하면 GiveExp가 다시 보냄)
void Room::SendPartyInfo(const Party& party)
{
	Protocol::S_PARTY_INFO pkt;
	pkt.set_party_id(party.partyId);
	pkt.set_leader_id(party.leaderId);

	xvector<PlayerRef> online;
	for (uint64 memberId : party.members)
	{
		PlayerRef member = FindPlayer(memberId);
		if (member == nullptr)
			continue;
		Protocol::PartyMember* out = pkt.add_members();
		out->set_object_id(memberId);
		out->set_name(member->GetObjectInfo().name());
		out->set_level(member->GetLevel());
		online.push_back(member);
	}

	SendBufferRef sendBuffer = ClientPacketHandler::MakeSendBuffer(pkt);
	for (const PlayerRef& member : online)
		SendTo(member, sendBuffer);
}

// 나가는 사람이 받은 초대 / 보낸 초대를 지우고 상대에게 CANCELED
//   만료 타이머는 그대로 둠: 나중에 울려도 TakeInvite가 번호를 못 찾아서 아무것도 안 함 (번호표)
void Room::CancelPartyInvitesOf(uint64 playerId)
{
	xvector<PartyInvite> canceled;
	_partyManager.TakeInvitesOf(playerId, canceled);
	for (const PartyInvite& invite : canceled)
	{
		const uint64 otherId = (invite.inviterId == playerId) ? invite.inviteeId : invite.inviterId;
		LogLine() << "[Party] invite " << invite.inviteId << " canceled (player " << playerId << " left)";
		PlayerRef other = FindPlayer(otherId);
		if (other != nullptr)
			SendPartyResult(other, Protocol::PARTY_RESULT_CANCELED, playerId, "", invite.inviteId);	// 이름은 이미 팝업 / INVITE_SENT로 받음
	}
}

// 파티에서 빼기. 남은 사람 2명 이상: (파티장이 나갔으면 이어받고) 남은 전원에게 S_PARTY_INFO
//   1명만 남음: 해체 -> 그 사람에게 "파티 없음"
//   부르는 곳: 끊김(Leave), 탈퇴(HandlePartyLeave), 강퇴(HandlePartyKick)
void Room::RemoveFromParty(const PlayerRef& player)
{
	Party* party = _partyManager.FindParty(player->partyId);
	if (party == nullptr)
		return;		// 파티 없음

	const uint64 myId = player->GetObjectId();
	const uint64 partyId = party->partyId;
	_partyManager.RemoveMember(*party, myId);
	player->partyId = 0;		// members와 같이 바꿈 (불변식)

	if (party->members.size() >= 2)
	{
		LogLine() << "[Party] party " << partyId << " left by " << myId
			<< " (leader " << party->leaderId << ", members " << party->members.size() << ")";
		SendPartyInfo(*party);
		return;
	}

	// 해체: 남은 사람 id를 먼저 꺼내 둠 (DisbandParty 뒤에는 party가 가리키던 자리가 사라짐)
	const uint64 lastId = party->members.empty() ? 0 : party->members[0];
	_partyManager.DisbandParty(partyId);
	LogLine() << "[Party] party " << partyId << " disbanded";

	PlayerRef last = FindPlayer(lastId);
	if (last != nullptr)
	{
		last->partyId = 0;
		SendNoParty(last);
	}
}

// 파티 없음: party_id 0, 목록 비움 -> 클라는 이름표 색을 원래대로
void Room::SendNoParty(const PlayerRef& to)
{
	Protocol::S_PARTY_INFO pkt;
	pkt.set_party_id(0);
	SendTo(to, ClientPacketHandler::MakeSendBuffer(pkt));
}

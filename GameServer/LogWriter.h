#pragma once
#include <condition_variable>
#include <string>
#include <vector>

// 로그 전용 스레드. LogLine(아무 스레드)은 줄을 목록에 넣기만 하고, 파일(콘솔) 쓰기는 이 스레드 혼자 함
//   cout << endl(파일 쓰기)이 가끔 약 10ms 막혀서, 로그를 찍은 Room 틱이 같이 멈췄음 (Docs/LoadTest/README.md 몬스터 멈춤)
//   -> 막혀도 이 스레드만 기다림. 쌓인 줄은 한 번에 씀 (파일 쓰기 횟수도 줄어듦)
//   줄 순서: 넣은 순서대로 씀. 출력하는 스레드가 하나뿐이라 줄이 섞이지 않음 (예전 LogLine의 s_lock 역할)
//   컨테이너는 std::vector: 로그는 ServerCore의 GMemory가 생기기 전 / 사라진 뒤에도 찍힐 수 있음
class LogWriter
{
	static constexpr int64	STATS_INTERVAL_US = 10'000'000;	// [Log] 통계 간격 (Room, DB, Send 줄과 같은 10초)

public:
	// 함수 안 static: 처음 부를 때 한 번 생성 (C++11부터 여러 스레드가 동시에 불러도 한 번만)
	//   전역 변수로 두면 다른 전역 객체가 만들어지는 도중에 아직 없는 LogWriter를 쓸 수 있음
	static LogWriter&	Instance();

	void	Push(std::string line, uint64& waitUs);	// 아무 스레드: 목록에 넣고 로그 스레드를 깨움. waitUs = 락을 기다린 시간
	void	Run();									// 로그 스레드: 꺼내서 쓰기를 반복 (main에서 GThreadManager->Launch로). Stop 뒤 남은 줄을 다 쓰고 끝남
	void	Stop();									// main이 끝날 때: 로그 스레드가 남은 줄을 다 쓰고 끝날 때까지 기다림

private:
	LogWriter() = default;	// Instance()로만 만듦

	std::mutex					_lock;		// _pending만 지킴 (쓰는 동안에는 안 잡음)
	std::condition_variable		_cv;		// 목록이 비어 있으면 로그 스레드가 여기서 잠듦. Stop도 여기서 _stopped를 기다림
	std::vector<std::string>	_pending;	// 다른 스레드가 넣는 곳
	bool						_stopping = false;	// Stop이 불림 -> 로그 스레드는 남은 줄만 쓰고 끝냄 (_lock 안에서만 읽고 씀)
	bool						_stopped = false;	// 로그 스레드가 끝남 -> 이후 Push는 직접 씀 (_lock 안에서만 읽고 씀)
	std::vector<std::string>	_writing;	// 로그 스레드가 쓰는 중인 것 (swap으로 _pending과 맞바꿈, 이 스레드만 만짐)

	// 10초 통계 (로그 스레드 안에서만 읽고 씀 -> 락 없음)
	int64	_statsStartUs = 0;
	uint64	_lines = 0;			// 쓴 줄 수
	uint64	_batches = 0;		// 쓰기 횟수 (깨어날 때마다 한 번)
	uint64	_batchLinesMax = 0;	// 한 번에 가장 많이 쓴 줄 수
	int64	_writeSumUs = 0;	// cout 쓰기 + flush 시간
	int64	_writeMaxUs = 0;
};

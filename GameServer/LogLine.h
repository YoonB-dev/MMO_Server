#pragma once
#include <sstream>

// 서버 콘솔 로그 한 줄. 여러 스레드(IOCP 워커, Room 줄, DB 줄)가 동시에 찍어도 줄이 섞이지 않게 함
//   사용: LogLine() << "[DB] loaded character: account " << accountId;   (endl은 붙이지 않음)
//
//   cout << a << b << endl은 <<마다 따로 출력돼서, 그 사이에 다른 스레드의 출력이 끼어들 수 있음
//   -> 한 줄을 _line에 다 모은 뒤, 소멸자에서 락을 잡고 한 번에 출력
//   LogLine()은 이름 없는 임시 객체라 그 문장의 ; 에서 소멸함 = 줄을 다 모은 직후
//   (ServerCore가 직접 찍는 로그는 이 락을 안 써서 섞일 수 있음)

// 이 스레드가 LogLine으로 찍은 줄 수 / 락을 기다린 시간 / 출력에 걸린 시간 누적 (마이크로초)
//   thread_local: 스레드마다 따로 있음 -> 더할 때 락, atomic 없음
//   inline 변수 (C++17): 헤더에 정의해도 프로그램 전체에 스레드당 하나 (pch.h로 모든 .cpp에 들어가도 링크 오류 없음)
//   Room 틱이 조각 앞뒤 차이를 봄 (ServerCore LLockWaitUs와 같은 방식). 몬스터 조각 ~10ms 멈춤이 로그 출력인지 확인용
inline thread_local uint64 LLogLines = 0;
inline thread_local uint64 LLogWaitUs = 0;
inline thread_local uint64 LLogWriteUs = 0;

class LogLine
{
public:
	~LogLine()
	{
		const int64 startUs = NowUs();
		LockGuard guard(s_lock);
		const int64 lockedUs = NowUs();
		cout << _line.str() << endl;	// endl: 줄바꿈 + flush (파일로 돌려 놓았으면 매번 파일 쓰기)
		LLogLines++;
		LLogWaitUs += static_cast<uint64>(lockedUs - startUs);		// 다른 스레드가 찍는 중이라 기다린 시간
		LLogWriteUs += static_cast<uint64>(NowUs() - lockedUs);	// 출력 + flush
	}

	// 무엇이든(문자열, 숫자, float ...) ostringstream에 넘김. 자기 참조를 돌려줘서 << 를 이어 붙일 수 있음
	template<typename T>
	LogLine& operator<<(const T& value)
	{
		_line << value;
		return *this;
	}

private:
	ostringstream		_line;
	inline static Mutex	s_lock;		// C++17: 클래스 안에 정의해도 프로그램 전체에 하나 (모든 LogLine이 같은 락)
};

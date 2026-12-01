#pragma once
#include <sstream>
#include "LogWriter.h"

// 서버 콘솔 로그 한 줄. 여러 스레드(IOCP 워커, Room 줄, DB 줄)가 동시에 찍어도 줄이 섞이지 않게 함
//   사용: LogLine() << "[DB] loaded character: account " << accountId;   (endl은 붙이지 않음)
//
//   cout << a << b << endl은 <<마다 따로 출력돼서, 그 사이에 다른 스레드의 출력이 끼어들 수 있음
//   -> 한 줄을 _line에 다 모은 뒤, 소멸자에서 로그 스레드(LogWriter)의 목록에 넣음. 실제 출력은 로그 스레드가 넣은 순서대로
//   LogLine()은 이름 없는 임시 객체라 그 문장의 ; 에서 소멸함 = 줄을 다 모은 직후
//   (ServerCore가 직접 찍는 로그는 LogWriter를 안 거쳐서 섞일 수 있음)

// 이 스레드가 LogLine으로 찍은 줄 수 / 락을 기다린 시간 / 목록에 넣는 데 걸린 시간 누적 (마이크로초)
//   thread_local: 스레드마다 따로 있음 -> 더할 때 락, atomic 없음
//   inline 변수 (C++17): 헤더에 정의해도 프로그램 전체에 스레드당 하나 (pch.h로 모든 .cpp에 들어가도 링크 오류 없음)
//   Room 틱이 조각 앞뒤 차이를 봄 (ServerCore LLockWaitUs와 같은 방식). 몬스터 조각 ~10ms 멈춤이 로그 출력이었음을 확인한 값
//   로그 스레드로 바꾼 뒤 write = 목록에 넣기 (예전: cout << endl 파일 쓰기, 가끔 약 10ms)
inline thread_local uint64 LLogLines = 0;
inline thread_local uint64 LLogWaitUs = 0;
inline thread_local uint64 LLogWriteUs = 0;

class LogLine
{
public:
	~LogLine()
	{
		const int64 startUs = NowUs();
		uint64 waitUs = 0;
		LogWriter::Instance().Push(_line.str(), waitUs);	// str()은 새 string(임시 값) -> Push의 매개변수로 복사 없이 옮겨짐
		LLogLines++;
		LLogWaitUs += waitUs;										// 다른 스레드가 넣는 중이라 기다린 시간
		LLogWriteUs += static_cast<uint64>(NowUs() - startUs) - waitUs;	// 그 밖 (목록에 넣기 + 깨우기)
	}

	// 무엇이든(문자열, 숫자, float ...) ostringstream에 넘김. 자기 참조를 돌려줘서 << 를 이어 붙일 수 있음
	template<typename T>
	LogLine& operator<<(const T& value)
	{
		_line << value;
		return *this;
	}

private:
	ostringstream	_line;
};

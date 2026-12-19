#include "pch.h"
#include "LogWriter.h"

// 흐름
//   아무 스레드: LogLine() << ... ; -> ~LogLine -> Push -> 짧은 락 안에서 _pending에 넣기 -> notify_one
//   로그 스레드: Run -> 비어 있으면 잠듦 -> 깨어나면 _pending과 _writing을 맞바꿈 -> 락 밖에서 한 번에 쓰기 + flush

LogWriter& LogWriter::Instance()
{
	static LogWriter instance;
	return instance;
}

void LogWriter::Push(std::string line, uint64& waitUs)
{
	const int64 startUs = NowUs();
	{
		std::lock_guard<std::mutex> guard(_lock);
		waitUs = static_cast<uint64>(NowUs() - startUs);

		// 로그 스레드가 이미 끝났으면 넣어도 쓸 사람이 없음 -> 직접 씀 (락 안이라 다른 줄과 안 섞임)
		//   main이 끝난 뒤(전역 객체 소멸 중)에 찍히는 줄
		if (_stopped)
		{
			cout << line << endl;
			return;
		}

		_pending.push_back(std::move(line));	// line은 이미 이 함수 것 (값으로 받음) -> 복사 없이 옮김
	}
	_cv.notify_one();	// 락을 푼 뒤에 깨움: 깨어난 로그 스레드가 바로 락을 잡을 수 있게
}

void LogWriter::Run()
{
	_statsStartUs = NowUs();
	std::string text;	// 이번에 쓸 줄들을 합친 것 (용량을 남겨 두고 재사용)

	while (true)
	{
		{
			// unique_lock: wait가 잠드는 동안 락을 풀었다가, 깨어나면 다시 잡아야 해서 (lock_guard는 중간에 못 풂)
			std::unique_lock<std::mutex> lock(_lock);
			// 조건이 거짓이면 락을 풀고 잠듦. 깨어나면 락을 다시 잡고 조건을 다시 봄 (이유 없이 깨는 경우도 있어서 조건을 같이 넘김)
			_cv.wait(lock, [this]() { return _pending.empty() == false || _stopping; });

			// 멈추라는데 남은 줄도 없음 -> 끝. Stop에게 알림 (남은 줄이 있으면 아래에서 다 쓰고 다음 바퀴에 여기로 옴)
			if (_pending.empty())
			{
				_stopped = true;
				_cv.notify_all();	// 락을 잡은 채 알려도 됨: Stop은 이 블록이 끝나 락이 풀린 뒤에 깨어남
				return;
			}

			_pending.swap(_writing);	// 내부 포인터만 맞바꿈 -> 줄 수와 상관없이 바로 끝남. 다른 스레드는 빈 _pending에 이어서 넣음
		}

		text.clear();
		for (const std::string& line : _writing)
		{
			text += line;
			text += '\n';
		}

		const int64 startUs = NowUs();
		cout << text << flush;		// 파일(콘솔) 쓰기. 가끔 약 10ms 막혀도 이 스레드만 기다림
		const int64 writeUs = NowUs() - startUs;

		_lines += _writing.size();
		_batches++;
		_batchLinesMax = (std::max)(_batchLinesMax, static_cast<uint64>(_writing.size()));
		_writeSumUs += writeUs;
		_writeMaxUs = (std::max)(_writeMaxUs, writeUs);
		_writing.clear();	// 원소만 지우고 용량은 남김 -> 다음에 swap해서 다시 쓸 때 메모리를 새로 안 잡음

		// 10초마다 [Log] 줄. 이 스레드가 유일한 출력 스레드라 cout에 바로 씀 (Push를 거치면 자기를 기다리게 됨)
		const int64 nowUs = NowUs();
		if (nowUs - _statsStartUs >= STATS_INTERVAL_US)
		{
			cout << "[Log] lines " << _lines << ", writes " << _batches << " (lines per write max " << _batchLinesMax << ")"
				<< ", write avg " << (_writeSumUs / 1000.0 / static_cast<double>(_batches)) << " max " << (_writeMaxUs / 1000.0) << "ms" << endl;

			_statsStartUs = nowUs;
			_lines = 0;
			_batches = 0;
			_batchLinesMax = 0;
			_writeSumUs = 0;
			_writeMaxUs = 0;
		}
	}
}

void LogWriter::Stop()
{
	std::unique_lock<std::mutex> lock(_lock);
	_stopping = true;
	// notify_all: 같은 _cv에서 로그 스레드만 잠들어 있음 (Stop을 부르는 건 main 하나). 혹시 모를 경우까지 다 깨움
	_cv.notify_all();
	// 로그 스레드가 남은 줄을 다 쓰고 _stopped를 세울 때까지 기다림 (wait 동안 락을 풀어서 로그 스레드가 잡을 수 있음)
	_cv.wait(lock, [this]() { return _stopped; });
}

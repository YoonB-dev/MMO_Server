# 채널을 옮기는 순간 끊김: 옛 방의 줄에 [옮기기] -> [퇴장]이 같이 서면, 퇴장은 옮겨 간 방이 처리해야 함
#   옛 방이 그대로 처리하면 옛 채널 인원을 두 번 뺌 -> 0명에서 또 빼면 서버가 멈춤 (RoomManager::ReleaseField의 ASSERT_CRASH)
#   줄에 같이 서는지는 타이밍에 달림 (50명 중 0 ~ 11명) -> 두 번 반복하고, 넘긴 횟수(leave forwarded)는 판정하지 않음
Start-GameServer -Arguments '--channels 2'

# 50명이 채널 1, 2에 25명씩 -> 채널 1의 25명이 채널 2로 옮기기를 보내자마자 끊김 (채널 2의 25명은 SAME)
$count = 50
$saved = 0
foreach ($who in 'A', 'B')
{
	Start-DummyClients -Name $who -Count $count -Arguments '--no-ping --change-channel 2 --change-channel-quit'
	$saved += $count
	Wait-LogCount -Name server -Pattern 'saved character on leave' -Expected $saved -TimeoutSec 20
	Assert-ServerAlive
}
Assert-LogCount -Name server -Pattern 'saved character on leave' -Expected $saved	# 한 사람에 한 번씩만

# 두 채널 인원이 모두 0으로 돌아왔으면 C -> 1, D -> 2 (채널 2에 한 명이라도 남았으면 D도 1로 감)
$channel = 0
foreach ($who in 'C', 'D')
{
	$channel++
	Start-DummyClients -Name $who -Count 1 -Arguments '--no-ping'
	Wait-LogCount -Name $who -Pattern 'S_ENTER_GAME success=1' -Expected 1
	$id = Get-LogNumber -Name $who -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
	Assert-LogCount -Name server -Pattern "loaded character: .* player $id, channel $channel$" -Expected 1
}
Assert-ServerAlive

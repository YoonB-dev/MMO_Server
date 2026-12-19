# 채널 바꾸기 쿨타임(5초): 채널 2로 옮긴 A가 1초마다 채널 1로 돌아가기 요청 -> 5초 동안 COOLDOWN, 그 뒤 SUCCESS
#   쿨타임은 옛 방(채널 1)에서 시작되고 새 방(채널 2)에서 검사됨 -> 방을 옮겨도 남은 시간이 따라가는지도 같이 확인
Start-GameServer -Arguments '--channels 2'

Start-DummyClients -Name A -Count 1 -Arguments '--change-channel 2 --change-channel-return'	# S_PING마다 요청하므로 ping 켬
Wait-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SUCCESS channel=2$' -Expected 1

# 돌아가기: 1초 간격이라 5초 동안 5번쯤 거절됨 (전송 시점에 따라 한 번쯤 적을 수 있어서 4번 이상)
Wait-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SUCCESS channel=1$' -Expected 1 -TimeoutSec 12
Wait-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_COOLDOWN channel=2$' -Expected 4

# 돌아온 방이 A의 요청을 처리하고(SAME), 채널 1의 몬스터가 다시 보임 (처음 입장 1번 + 돌아와서 1번)
Wait-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SAME channel=1$' -Expected 1
Wait-LogCount -Name A -Pattern 'S_SPAWN ids:.* [1-3]\(monster' -Expected 2
Assert-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SUCCESS' -Expected 2
Assert-ServerAlive

# 파티 거절: B는 초대를 받자마자 거절 -> A에게 DECLINED(거절한 사람 이름 포함), 파티는 안 생김
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping --party-reply decline'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_DECLINED other=\d+ other_name=Bot[0-9a-f]{16} ' -Expected 1
Wait-LogCount -Name server -Pattern '\[Party\] invite \d+ declined' -Expected 1
Wait-Seconds 2		# 거절 뒤 아무것도 더 안 오는지
Assert-LogNotContains -Name A -Pattern 'S_PARTY_INFO'
Assert-LogNotContains -Name B -Pattern 'S_PARTY_INFO'
Assert-ServerAlive

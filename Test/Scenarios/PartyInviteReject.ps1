# 파티 초대 거절 이유: 자기 자신(SELF), 없는 id(TARGET_NOT_FOUND), 쿨타임(COOLDOWN), 다른 초대를 받는 중(TARGET_BUSY)
#   거절은 팝업을 만들지 않고 쿨타임도 안 씀. 초대 만료는 기본 30초라 시나리오 동안 A -> B 초대가 남아 있음
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1

# A: B를 보자마자 자기 자신 -> 없는 id -> B(SENT) -> 바로 B 또(COOLDOWN: 쿨타임 검사가 "상대 바쁨"보다 먼저)
Start-DummyClients -Name A -Count 1 -Arguments '--no-ping --party-reject-test'
Wait-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_COOLDOWN' -Expected 1
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_SELF' -Expected 1
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_TARGET_NOT_FOUND' -Expected 1
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 1

# C: A와 B를 봄 -> 1.5초 간격으로 둘 다 초대. B는 A의 초대를 받는 중이라 BUSY, A는 SENT (어느 쪽을 먼저 하든 결과는 같음)
Start-DummyClients -Name C -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_(INVITE_SENT|TARGET_BUSY)' -Expected 2
Assert-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_TARGET_BUSY' -Expected 1
Assert-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 1
Wait-LogCount -Name A -Pattern 'S_PARTY_INVITE ' -Expected 1		# C의 초대 (초대한 사람도 초대를 받을 수 있음)
Assert-LogCount -Name B -Pattern 'S_PARTY_INVITE ' -Expected 1		# A의 초대 하나뿐 (COOLDOWN, BUSY는 팝업을 안 만듦)

# 서버 거절 로그: A의 3개 + C의 BUSY 1개
Wait-LogCount -Name server -Pattern 'reject invite: .* reason PARTY_RESULT_' -Expected 4
Assert-LogCount -Name server -Pattern 'reject invite: .* reason PARTY_RESULT_' -Expected 4
Assert-ServerAlive

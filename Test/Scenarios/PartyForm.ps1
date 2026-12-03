# 파티 결성: A가 본 사람을 1.5초 간격으로 초대 -> B 4명은 받자마자 수락 -> 3명까지 들어와 4명(가득) -> 4번째 초대는 PARTY_FULL
#   이어서 C가 모두를 초대: A 파티 4명은 TARGET_IN_PARTY, 남은 B 1명은 수락 -> C가 파티장인 새 파티 (번호가 다름)
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'S_ENTER_GAME success=1' -Expected 1
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

Start-DummyClients -Name B -Count 4 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_PARTY_FULL' -Expected 1 -TimeoutSec 15
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 3
Assert-LogCount -Name B -Pattern 'S_PARTY_INVITE ' -Expected 3		# 4번째 사람은 초대 단계에서 거절 -> 팝업 없음
Wait-LogCount -Name B -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=4 " -Expected 3	# 파티장 = A
Assert-LogCount -Name A -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=4 " -Expected 1
# (A도 뒤에 들어오는 C를 초대하려다 PARTY_FULL을 한 번 더 받음 -> A의 PARTY_FULL 개수는 C가 들어오기 전에만 확인)

Start-DummyClients -Name C -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name C -Pattern 'S_PARTY_INFO .*members=2 ' -Expected 1 -TimeoutSec 15
Wait-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_TARGET_IN_PARTY' -Expected 4 -TimeoutSec 15
Assert-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 1
$aParty = Get-LogNumber -Name A -Pattern 'S_PARTY_INFO party=(\d+)'
$cParty = Get-LogNumber -Name C -Pattern 'S_PARTY_INFO party=(\d+)'
Assert-That ($aParty -ne $cParty) "two parties have different ids ($aParty, $cParty)"
Assert-ServerAlive

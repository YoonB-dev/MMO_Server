# 파티 강퇴: 3명(A 파티장, B, C)이 되는 순간 셋 다 강퇴 요청 묶음(--party-kick-at 3: 자기 자신 -> 없는 id -> 마지막 파티원 C)
#   A(파티장): SELF, TARGET_NOT_FOUND, C 강퇴 성공 -> C에게 KICKED(파티장 이름) + party=0, A와 B에게 members=2
#   B(파티원): NOT_LEADER x3 (A가 C를 먼저 내보냈든 나중이든 B는 계속 파티원)
#   C의 묶음은 A의 강퇴보다 먼저면 NOT_LEADER, 나중이면 party=0 -> 순서에 따라 달라서 C의 요청 결과는 안 봄
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping --party-reply accept --party-kick-at 3'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
Start-DummyClients -Name C -Count 1 -Arguments '--no-ping --party-reply accept --party-kick-at 3'
Wait-LogCount -Name C -Pattern 'S_ENTER_GAME success=1' -Expected 1
$cId = Get-LogNumber -Name C -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite --party-kick-at 3'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'C_PARTY_KICK sent x3' -Expected 1 -TimeoutSec 15
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

# 강퇴당한 사람: 누가 내보냈는지(파티장 id, 이름) + 파티 없음
Wait-LogCount -Name C -Pattern "S_PARTY_RESULT result=PARTY_RESULT_KICKED other=$aId other_name=Bot[0-9a-f]{16} " -Expected 1
Wait-LogCount -Name C -Pattern 'S_PARTY_INFO party=0 leader=0 members=0 ' -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] player $cId kicked from party \d+ by $aId" -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] party \d+ left by $cId \(leader $aId, members 2\)" -Expected 1

# 남은 사람: A, B 2명 (같은 목록이 B가 들어올 때 한 번, 강퇴 뒤 한 번)
Wait-LogCount -Name A -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=2 ids=$aId,$bId$" -Expected 2
Wait-LogCount -Name B -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=2 ids=$aId,$bId$" -Expected 2

# 거절: 파티장 A는 자기 자신 / 없는 id, 파티원 B는 전부 NOT_LEADER
Wait-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_NOT_LEADER' -Expected 3
Assert-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_NOT_LEADER' -Expected 3
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_SELF' -Expected 1
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_TARGET_NOT_FOUND' -Expected 1
Assert-LogNotContains -Name A -Pattern 'PARTY_RESULT_KICKED'
Assert-LogNotContains -Name B -Pattern 'PARTY_RESULT_KICKED'
Assert-ServerAlive

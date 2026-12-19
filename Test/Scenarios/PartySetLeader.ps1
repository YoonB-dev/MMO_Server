# 파티장 위임: 3명(A 파티장, B, C)이 되는 순간 A, B가 위임 요청 묶음(--party-lead-at 3: 자기 자신 -> 없는 id -> 마지막 파티원 C)
#   A(파티장): SELF, TARGET_NOT_FOUND, C에게 위임 성공 -> 전원에게 S_PARTY_INFO leader=C (순서는 그대로)
#   B(파티원): NOT_LEADER x3 (A가 C에게 넘긴 앞이든 뒤든 B는 계속 파티원)
#   C에게는 옵션을 안 줌: 위임받은 뒤에 보내면 처리 순서에 따라 성공하기도 해서 결과가 흔들림
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping --party-reply accept --party-lead-at 3'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
Start-DummyClients -Name C -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name C -Pattern 'S_ENTER_GAME success=1' -Expected 1
$cId = Get-LogNumber -Name C -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite --party-lead-at 3'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'C_PARTY_SET_LEADER sent x3' -Expected 1 -TimeoutSec 15
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

# 세 사람 모두: 파티장 = C, 목록 순서는 그대로 (A, B, C)
$newLeader = "S_PARTY_INFO party=\d+ leader=$cId members=3 ids=$aId,$bId,$cId$"
Wait-LogCount -Name A -Pattern $newLeader -Expected 1
Wait-LogCount -Name B -Pattern $newLeader -Expected 1
Wait-LogCount -Name C -Pattern $newLeader -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] party \d+ leader $aId -> $cId" -Expected 1

# 거절: 파티장 A는 자기 자신 / 없는 id, 파티원 B는 전부 NOT_LEADER
Wait-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_NOT_LEADER' -Expected 3
Assert-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_NOT_LEADER' -Expected 3
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_SELF' -Expected 1
Assert-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_TARGET_NOT_FOUND' -Expected 1
Assert-LogCount -Name server -Pattern '\[Party\] reject set leader: ' -Expected 5
Assert-ServerAlive

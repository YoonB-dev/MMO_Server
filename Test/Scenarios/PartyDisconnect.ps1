# 파티원이 끊길 때: 파티장 A가 끊기면 가장 먼저 들어온 B가 파티장 (남은 3명에게 S_PARTY_INFO)
#   -> C 2명도 끊겨서 B 혼자 남으면 해체 -> B에게 S_PARTY_INFO party=0 (클라는 이름표 색을 원래대로)
#   B를 먼저 띄워서 A의 첫 초대가 B에게 가게 함 (A는 본 순서대로 초대) -> members = [A, B, C, C]
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'S_ENTER_GAME success=1' -Expected 1
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name B -Pattern 'S_PARTY_INFO .*members=2 ' -Expected 1 -TimeoutSec 15
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

Start-DummyClients -Name C -Count 2 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name A -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=4 " -Expected 1 -TimeoutSec 15

# 파티장이 끊김 -> B가 이어받음
Stop-DummyClients -Name A
Wait-LogCount -Name B -Pattern "S_PARTY_INFO party=\d+ leader=$bId members=3 " -Expected 1
Wait-LogCount -Name C -Pattern "S_PARTY_INFO party=\d+ leader=$bId members=3 " -Expected 2
Assert-LogCount -Name server -Pattern "\[Party\] party \d+ left by $aId \(leader $bId, members 3\)" -Expected 1

# C 둘 다 끊김 -> 3명 -> 2명 -> 1명: 해체
Stop-DummyClients -Name C
Wait-LogCount -Name B -Pattern 'S_PARTY_INFO party=0 leader=0 members=0 ' -Expected 1
Wait-LogCount -Name server -Pattern '\[Party\] party \d+ disbanded' -Expected 1
Assert-LogCount -Name server -Pattern '\[Party\] party \d+ left by ' -Expected 2		# A, 첫 번째 C
Assert-ServerAlive

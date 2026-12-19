# 파티는 서버에 하나뿐인 파티 줄에서 처리: 채널마다 파티를 만들어도 번호가 겹치지 않고, 한쪽이 해체돼도 다른 쪽은 그대로
#   (방마다 파티 목록이 따로면 두 파티 모두 1번이 됨)
#   입장은 사람이 적은 채널부터: A -> 1, B -> 2, C -> 1, D -> 2. 초대는 보이는 사람에게만 -> A는 C를, B는 D를 초대
Start-GameServer -Arguments '--channels 2'

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'S_ENTER_GAME success=1' -Expected 1
Start-DummyClients -Name B -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1
Start-DummyClients -Name C -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name C -Pattern 'S_ENTER_GAME success=1' -Expected 1
Start-DummyClients -Name D -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name D -Pattern 'S_ENTER_GAME success=1' -Expected 1

$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
$cId = Get-LogNumber -Name C -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
$dId = Get-LogNumber -Name D -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

# 채널 1: A + C, 채널 2: B + D
Wait-LogCount -Name C -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=2 ids=$aId,$cId$" -Expected 1 -TimeoutSec 15
Wait-LogCount -Name D -Pattern "S_PARTY_INFO party=\d+ leader=$bId members=2 ids=$bId,$dId$" -Expected 1 -TimeoutSec 15
$party1 = Get-LogNumber -Name C -Pattern 'S_PARTY_INFO party=(\d+)'
$party2 = Get-LogNumber -Name D -Pattern 'S_PARTY_INFO party=(\d+)'
Assert-That ($party1 -ne $party2) "parties in different channels have different ids ($party1, $party2)"

# 채널 2의 파티장이 끊김 -> 그 파티만 해체
Stop-DummyClients -Name B
Wait-LogCount -Name D -Pattern 'S_PARTY_INFO party=0 leader=0 members=0 ' -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] party $party2 disbanded" -Expected 1
Assert-LogCount -Name server -Pattern '\[Party\] party \d+ disbanded' -Expected 1
Assert-LogNotContains -Name A -Pattern 'S_PARTY_INFO party=0 '
Assert-LogNotContains -Name C -Pattern 'S_PARTY_INFO party=0 '
Assert-ServerAlive

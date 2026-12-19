# 방을 옮겨도 파티가 남는지: 채널 1의 A + B가 파티 -> A만 채널 2로 -> 거기서 D를 초대 -> 두 채널에 걸친 3명 파티
#   입장은 사람이 적은 채널부터 (같으면 앞 번호): A -> 1, D -> 2, B -> 1
Start-GameServer -Arguments '--channels 2'

# 한 명 입장 -> 들어간 채널 확인 (서버 로그의 player = 클라의 myId)
function Enter-Channel
{
	param([string]$Name, [string]$Arguments, [int]$Channel)
	Start-DummyClients -Name $Name -Count 1 -Arguments $Arguments
	Wait-LogCount -Name $Name -Pattern 'S_ENTER_GAME success=1' -Expected 1
	$id = Get-LogNumber -Name $Name -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
	Assert-LogCount -Name server -Pattern "loaded character: .* player $id, channel $Channel$" -Expected 1
	return $id
}

$aId = Enter-Channel -Name A -Arguments '--party-invite --change-channel 2 --change-channel-at-party 2' -Channel 1	# S_PING마다 초대하므로 ping 켬
$dId = Enter-Channel -Name D -Arguments '--no-ping --party-reply accept' -Channel 2
$bId = Enter-Channel -Name B -Arguments '--no-ping --party-reply accept' -Channel 1

# A + B 파티가 되자마자 A가 채널 2로
Wait-LogCount -Name B -Pattern "S_PARTY_INFO party=\d+ leader=$aId members=2 ids=$aId,$bId$" -Expected 1 -TimeoutSec 15
$party = Get-LogNumber -Name B -Pattern 'S_PARTY_INFO party=(\d+)'
Wait-LogCount -Name A -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SUCCESS channel=2$' -Expected 1
Wait-LogCount -Name B -Pattern "S_DESPAWN ids:.* $aId\b" -Expected 1

# 채널 2에서 D를 초대 -> 채널 1에 남은 B도 같은 파티의 새 목록을 받음
foreach ($who in 'A', 'B', 'D')
{
	Wait-LogCount -Name $who -Pattern "S_PARTY_INFO party=$party leader=$aId members=3 ids=$aId,$bId,$dId$" -Expected 1 -TimeoutSec 15
}

# 옮기는 동안 파티가 깨진 적이 없고, B와 D는 서로 다른 채널이라 안 보임
Assert-LogNotContains -Name server -Pattern '\[Party\] party \d+ disbanded'
Assert-LogNotContains -Name A -Pattern 'S_PARTY_INFO party=0 '
Assert-LogNotContains -Name B -Pattern 'S_PARTY_INFO party=0 '
Assert-LogNotContains -Name B -Pattern "S_SPAWN ids:.* $dId\b"
Assert-LogNotContains -Name D -Pattern "S_SPAWN ids:.* $bId\b"
Assert-ServerAlive

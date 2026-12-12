# 채널: --channels 2면 같은 필드가 두 벌. 다른 채널끼리는 서로 안 보이고, 요청은 자기 채널에서 처리됨
#   입장은 사람이 적은 채널부터 (같으면 앞 번호): A -> 1, B -> 2, C -> 1, D -> 2
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 같은 채널이면 서로 시야 안
Start-GameServer -Arguments '--channels 2'
Assert-LogCount -Name server -Pattern '\[Server\] field channels: 2' -Expected 1
Assert-LogCount -Name server -Pattern '\[Room\] spawn monster .* \(type 1\)' -Expected 6	# 채널마다 3마리

# 한 명씩 입장 -> 들어간 채널 확인 (서버 로그의 player = 클라의 myId)
function Enter-Channel
{
	param([string]$Name, [string]$Arguments, [int]$Channel)
	Start-DummyClients -Name $Name -Count 1 -Arguments $Arguments
	Wait-LogCount -Name $Name -Pattern 'S_ENTER_GAME success=1' -Expected 1
	$id = Get-LogNumber -Name $Name -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
	Assert-LogCount -Name server -Pattern "loaded character: .* player $id, channel $Channel$" -Expected 1
	return $id
}

$aId = Enter-Channel -Name A -Arguments '--no-ping --chat-reply' -Channel 1
$bId = Enter-Channel -Name B -Arguments '--no-ping --chat-reply' -Channel 2

# C(채널 1)의 주변 채팅 -> A만 받음. A의 전체 채팅 답장도 채널 1에만
$cId = Enter-Channel -Name C -Arguments '--no-ping --chat-test' -Channel 1
Wait-LogCount -Name A -Pattern "S_CHAT channel=0 .*id=$cId text=hello" -Expected 1
Wait-LogCount -Name C -Pattern "S_CHAT channel=1 .*id=$aId text=reply" -Expected 1

# D(채널 2)의 주변 채팅 -> B가 받고 전체 채팅으로 답장 -> D가 받음 (첫 번째가 아닌 방으로 요청이 감)
$dId = Enter-Channel -Name D -Arguments '--no-ping --chat-test' -Channel 2
Wait-LogCount -Name B -Pattern "S_CHAT channel=0 .*id=$dId text=hello" -Expected 1
Wait-LogCount -Name D -Pattern "S_CHAT channel=1 .*id=$bId text=reply" -Expected 1

# 같은 채널은 서로 보이고, 다른 채널은 스폰도 채팅도 안 옴 (위에서 양쪽 채팅이 다 돈 뒤라 새었다면 이미 찍혔음)
Assert-LogContains    -Name A -Pattern "S_SPAWN ids:.* $cId\b"
Assert-LogContains    -Name B -Pattern "S_SPAWN ids:.* $dId\b"
Assert-LogNotContains -Name A -Pattern "S_SPAWN ids:.* ($bId|$dId)\b"
Assert-LogNotContains -Name B -Pattern "S_SPAWN ids:.* ($aId|$cId)\b"
Assert-LogNotContains -Name A -Pattern "S_CHAT .*id=($bId|$dId) "
Assert-LogNotContains -Name B -Pattern "S_CHAT .*id=($aId|$cId) "
Assert-LogNotContains -Name C -Pattern "S_CHAT .*id=($bId|$dId) "
Assert-LogNotContains -Name D -Pattern "S_CHAT .*id=($aId|$cId) "

# B, D가 나가면 채널 2 인원이 빠짐 -> 다음 사람은 채널 2 (안 빠졌으면 2 : 2라 채널 1로 감)
Stop-DummyClients -Name B
Stop-DummyClients -Name D
Wait-LogCount -Name server -Pattern 'saved character on leave' -Expected 2
$null = Enter-Channel -Name E -Arguments '--no-ping' -Channel 2
Assert-ServerAlive

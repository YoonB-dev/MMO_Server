# 채널 바꾸기: 채널 1의 C가 채널 2로 옮김. 양쪽 사람의 화면, 보이는 몬스터, 채널 인원이 같이 바뀌는지
#   입장은 사람이 적은 채널부터 (같으면 앞 번호): A -> 1, B -> 2, C -> 1
#   몬스터 id: 채널 1 = 1 ~ 3, 채널 2 = 4 ~ 6 (채널을 만드는 순서대로 3마리씩)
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

$aId = Enter-Channel -Name A -Arguments '--no-ping' -Channel 1
$bId = Enter-Channel -Name B -Arguments '--no-ping' -Channel 2
$cId = Enter-Channel -Name C -Arguments '--no-ping --change-channel 2' -Channel 1

# C: 없는 채널 -> 채널 2 -> 또 채널 2. 마지막 SAME은 새 방(채널 2)이 C의 요청을 처리했다는 뜻
Wait-LogCount -Name C -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SAME channel=2$' -Expected 1
Assert-LogCount -Name C -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_NOT_FOUND channel=1$' -Expected 1
Assert-LogCount -Name C -Pattern 'S_CHANGE_ROOM result=CHANGE_ROOM_RESULT_SUCCESS channel=2$' -Expected 1
Assert-LogCount -Name C -Pattern 'S_CHANGE_ROOM ' -Expected 3

# C의 화면: 채널 1의 몬스터와 A -> 채널 2의 몬스터와 B
Assert-LogContains -Name C -Pattern 'S_SPAWN ids:.* [1-3]\(monster'
Assert-LogContains -Name C -Pattern "S_SPAWN ids:.* $aId\b"
Assert-LogContains -Name C -Pattern 'S_SPAWN ids:.* [4-6]\(monster'
Assert-LogContains -Name C -Pattern "S_SPAWN ids:.* $bId\b"

# A의 화면에서는 C가 나타났다가 사라지고, B의 화면에는 나타남
Wait-LogCount -Name A -Pattern "S_DESPAWN ids:.* $cId\b" -Expected 1
Assert-LogCount -Name A -Pattern "S_SPAWN ids:.* $cId\b" -Expected 1
Wait-LogCount -Name B -Pattern "S_SPAWN ids:.* $cId\b" -Expected 1
Assert-LogNotContains -Name B -Pattern "S_DESPAWN ids:.* $cId\b"

# 인원이 1 : 2 (A | B, C)로 바뀜 -> 다음 사람은 채널 1 (안 옮겨졌으면 2 : 1이라 채널 2로 감)
$null = Enter-Channel -Name D -Arguments '--no-ping' -Channel 1
Assert-LogNotContains -Name D -Pattern "S_SPAWN ids:.* $cId\b"

# 옮긴 뒤 끊김: 저장되고 채널 2 인원이 빠짐 -> 2 : 1이라 다음 사람은 채널 2
Stop-DummyClients -Name C
Wait-LogCount -Name server -Pattern 'saved character on leave' -Expected 1
Wait-LogCount -Name B -Pattern "S_DESPAWN ids:.* $cId\b" -Expected 1
$null = Enter-Channel -Name E -Arguments '--no-ping' -Channel 2
Assert-ServerAlive

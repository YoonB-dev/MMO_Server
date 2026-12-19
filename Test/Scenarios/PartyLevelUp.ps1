# 파티 중 레벨업: 파티원 전원이 새 레벨이 든 S_PARTY_INFO를 다시 받음 (방 줄 -> 파티 줄 UpdateLevel)
#   A(파티장)는 시작 위치에서 초대만, B 3명은 수락하고 같은 몬스터를 때림 -> 처치자 한 명만 1 -> 3레벨
#   레벨표: 1, 2레벨 필요 경험치를 5로 -> 슬라임(20) 한 마리면 3레벨 (ExpLevel과 같음)
#   몬스터 HP 400: 4명 파티가 다 만들어진 뒤에 죽게, 몬스터 공격 1: 때리는 동안 아무도 안 죽게
Set-GameData @(
	'UPDATE data_level SET exp_to_next = 5 WHERE level IN (1, 2)',
	'UPDATE data_monster SET max_hp = 400 WHERE monster_id = 1',
	'UPDATE data_skill SET damage = 1 WHERE skill_id = 101'
)
Start-GameServer

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name A -Pattern 'S_ENTER_GAME success=1' -Expected 1
Start-DummyClients -Name B -Count 3 -Arguments '--attack-test --party-reply accept'

# 4명 파티가 된 뒤에 처치가 나야 뜻이 있는 테스트 (먼저 죽었으면 여기서 실패)
Wait-LogCount -Name A -Pattern 'S_PARTY_INFO .*members=4 ' -Expected 1 -TimeoutSec 20
Assert-LogCount -Name server -Pattern 'killed by' -Expected 0
Assert-LogNotContains -Name A -Pattern 'PARTY_LEVELS .*:3\b'		# 아직 전원 1레벨

Wait-LogCount -Name server -Pattern 'killed by' -Expected 1 -TimeoutSec 60
$killer = Get-LogNumber -Name server -Pattern 'killed by (\d+)'
Wait-LogCount -Name A -Pattern "PARTY_LEVELS .*\b${killer}:3\b" -Expected 1		# 멀리 있는 파티장도
Wait-LogCount -Name B -Pattern "PARTY_LEVELS .*\b${killer}:3\b" -Expected 3
Assert-LogCount -Name A -Pattern 'S_PARTY_INFO .*members=4 ' -Expected 2			# 결성 때 + 레벨업 때
Assert-ServerAlive

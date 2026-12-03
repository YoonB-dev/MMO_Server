# 파티 탈퇴: 파티장 A가 3명이 되자마자 탈퇴(--party-leave-at 3) -> B가 파티장(남은 2명에게 S_PARTY_INFO), A에게 party=0
#   A가 보내 둔 초대(D, 답 안 함)도 취소 -> D에게 CANCELED (남겨 두면 나중에 수락됐을 때 A를 파티장으로 새 파티가 생김)
#   A는 본 순서대로 1.5초 간격으로 초대: B 수락(2명) -> D 대기 -> C 수락(3명) -> A 탈퇴
#   모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
Start-DummyClients -Name D -Count 1 -Arguments '--no-ping'
Wait-LogCount -Name D -Pattern 'S_ENTER_GAME success=1' -Expected 1
Start-DummyClients -Name C -Count 1 -Arguments '--no-ping --party-reply accept'
Wait-LogCount -Name C -Pattern 'S_ENTER_GAME success=1' -Expected 1

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite --party-leave-at 3'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name A -Pattern 'C_PARTY_LEAVE sent' -Expected 1 -TimeoutSec 15
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

# 나간 사람: 파티 없음
Wait-LogCount -Name A -Pattern 'S_PARTY_INFO party=0 leader=0 members=0 ' -Expected 1
# 남은 사람: B가 파티장, 2명
Wait-LogCount -Name B -Pattern "S_PARTY_INFO party=\d+ leader=$bId members=2 " -Expected 1
Wait-LogCount -Name C -Pattern "S_PARTY_INFO party=\d+ leader=$bId members=2 " -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] party \d+ left by $aId \(leader $bId, members 2\)" -Expected 1
# A가 보내 둔 초대: D의 팝업 닫기
Wait-LogCount -Name D -Pattern "S_PARTY_RESULT result=PARTY_RESULT_CANCELED other=$aId " -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] invite \d+ canceled \(player $aId left\)" -Expected 1
Assert-LogNotContains -Name D -Pattern 'S_PARTY_INFO'
Assert-ServerAlive

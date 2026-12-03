# 초대 중에 끊김: 보낸 사람(A)이 끊기면 받은 사람(B)에게, 받은 사람(B)이 끊기면 보낸 사람(C)에게 CANCELED
#   서버 --party-invite-expire-sec 5 -> 취소 뒤 옛 만료 타이머가 울려도 아무 일 없음 (번호표)
#   B는 답하지 않음. 모두 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
Start-GameServer -Arguments '--party-invite-expire-sec 5'

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1
$bId = Get-LogNumber -Name B -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'

# 1. 보낸 사람이 끊김 -> 받은 사람의 팝업 닫기
Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name B -Pattern 'S_PARTY_INVITE ' -Expected 1
$aId = Get-LogNumber -Name A -Pattern 'S_ENTER_GAME success=1 .*myId=(\d+)'
$inviteId = Get-LogNumber -Name B -Pattern 'S_PARTY_INVITE invite=(\d+)'
Stop-DummyClients -Name A
Wait-LogCount -Name B -Pattern "S_PARTY_RESULT result=PARTY_RESULT_CANCELED other=$aId other_name= invite=$inviteId" -Expected 1
Assert-LogCount -Name server -Pattern "\[Party\] invite $inviteId canceled \(player $aId left\)" -Expected 1

# 2. B는 이제 받은 초대가 없음 -> C의 초대가 들어감 (TARGET_BUSY 아님) -> 받은 사람이 끊김 -> 보낸 사람에게 CANCELED
Start-DummyClients -Name C -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name B -Pattern 'S_PARTY_INVITE ' -Expected 2
Wait-LogCount -Name C -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 1
Stop-DummyClients -Name B
Wait-LogCount -Name C -Pattern "S_PARTY_RESULT result=PARTY_RESULT_CANCELED other=$bId " -Expected 1
Assert-LogCount -Name server -Pattern '\[Party\] invite \d+ canceled' -Expected 2

# 3. 두 초대의 만료 타이머(5초)가 지나도 아무 일 없음
Wait-Seconds 6
Assert-LogCount -Name server -Pattern '\[Party\] invite \d+ expired' -Expected 0
Assert-LogCount -Name C -Pattern 'PARTY_RESULT_EXPIRED' -Expected 0
Assert-ServerAlive

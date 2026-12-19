# 파티원은 초대 못 함: B는 A의 초대를 수락해 파티원이 된 뒤에야 초대를 보냄 (--party-invite-in-party) -> A, C 둘 다 NOT_LEADER
#   C는 답하지 않음 (A가 보낸 초대는 남아 있다가 만료)
Start-GameServer

Start-DummyClients -Name B -Count 1 -Arguments '--party-reply accept --party-invite-in-party'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'
Wait-LogCount -Name B -Pattern 'S_PARTY_INFO .*members=2 ' -Expected 1

Start-DummyClients -Name C -Count 1 -Arguments '--no-ping'
Wait-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_NOT_LEADER' -Expected 2 -TimeoutSec 15
Assert-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT' -Expected 0
Wait-LogCount -Name C -Pattern 'S_PARTY_INVITE ' -Expected 1		# A(파티장)의 초대
Assert-LogCount -Name C -Pattern 'S_PARTY_INVITE ' -Expected 1		# B의 초대는 거절돼서 팝업이 없음
Assert-ServerAlive

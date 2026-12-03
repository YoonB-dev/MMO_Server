# 파티 초대: A가 B를 초대 -> B에게 팝업(S_PARTY_INVITE), A에게 INVITE_SENT -> 답이 없으면 2초 뒤 양쪽에 EXPIRED
#   서버 --party-invite-expire-sec 2 (기본 30초를 기다리지 않게)
#   A, B 둘 다 새 캐릭터라 시작 위치 (0, 0) -> 서로 시야 안
#   수락 / 거절은 PartyForm, PartyDecline
Start-GameServer -Arguments '--party-invite-expire-sec 2'

Start-DummyClients -Name B -Count 1 -Arguments '--no-ping'
Wait-LogCount -Name B -Pattern 'S_ENTER_GAME success=1' -Expected 1

Start-DummyClients -Name A -Count 1 -Arguments '--party-invite'		# S_PING마다 초대하므로 ping 켬
Wait-LogCount -Name B -Pattern 'S_PARTY_INVITE invite=\d+ from=\d+ from_name=Bot[0-9a-f]{16} expire_ms=2000' -Expected 1
Wait-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_INVITE_SENT other=\d+ other_name=Bot[0-9a-f]{16} invite=\d+' -Expected 1

# 2초 뒤 만료: 초대한 사람(결과 알림), 받은 사람(팝업 닫기) 둘 다
Wait-LogCount -Name A -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_EXPIRED' -Expected 1
Wait-LogCount -Name B -Pattern 'S_PARTY_RESULT result=PARTY_RESULT_EXPIRED' -Expected 1
Wait-LogCount -Name server -Pattern '\[Party\] invite \d+ expired' -Expected 1
Assert-LogCount -Name server -Pattern '\[Party\] invite \d+ expired' -Expected 1
Assert-LogCount -Name B -Pattern 'S_PARTY_INVITE ' -Expected 1		# 만료 뒤 다시 초대하지 않음 (A는 한 사람에 한 번만)
Assert-ServerAlive

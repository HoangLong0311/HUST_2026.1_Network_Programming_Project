# Online Auction - G3 đến G8

Đây là chương trình TCP socket bằng C trên Linux, biên dịch bằng GCC. Bản
hiện tại mở rộng Protocol V1 với:

- **G3:** participant, `CONNECT`, session token và `RECONNECT`.
- **G4:** danh sách phòng đấu giá trong bộ nhớ; phòng được tạo bởi server.
- **G5:** JOIN_ROOM, LEAVE_ROOM, membership hai chiều và room state.
- **G6:** PLACE_BID, BID_RESULT, BID_UPDATE và bid history trong RAM.
- **G7:** timer phiên đấu giá, cảnh báo thời gian và kết quả.
- **G8:** kiểm thử framing TCP, timer, luồng đấu giá và xử lý lỗi.

Server dùng `poll()` để phục vụ nhiều client trong một tiến trình; request và
timer được xử lý tuần tự trong event loop. Dữ liệu chưa được lưu lâu dài.

## Cấu trúc mã nguồn

- `include/`: header dùng chung cho protocol, auction state, logger và nghiệp vụ bid.
- `src/shared/`: triển khai protocol TCP, state/auction và logger.
- `src/server/`: entry point, xử lý session, bid/timer, transport và header nội bộ server.
- `src/client/`: entry point, request/session, hiển thị terminal và header nội bộ client.
- `tools/bid_race_demo.c`: tạo nhiều client cùng gửi một mức bid để quan sát tranh chấp.
- `Makefile`: build chương trình và test.
- `tests/`: test protocol, state, timer, logger và server integration.

## Biên dịch và kiểm thử

Yêu cầu Linux hoặc WSL có `gcc` và `make`:

```bash
make
make test
```

Các target riêng:

```bash
make server
make client
make tools/bid_race_demo
make clean
```

`make test` kiểm tra encode/decode, TCP frame bị chia/gộp, ngắt giữa frame,
participant, JOIN/LEAVE, đặt giá, đồng bộ session/auction, reconnect takeover,
timer, kết quả và che token trong log. Test integration khởi chạy server trên
port được hệ điều hành cấp và kết nối nhiều client thật; kết quả G7 gồm trường
hợp có người thắng, phòng chưa có bid không tự kết thúc, bid sau hạn và reconnect
sau khi kết thúc.

### Demo nhiều client gửi bid sát nhau

Chạy server, sau đó mở terminal khác và chạy:

```bash
./tools/bid_race_demo 8080 R001 8
```

Công cụ tạo 8 participant, cho cùng tham gia `R001`, đọc giá tối thiểu hiện tại
rồi đồng bộ gửi cùng một mức bid. Kết quả in cho từng client, độ trễ phản hồi
và số bid được chấp nhận/từ chối. Khi phiên còn mở và bid history chưa đầy,
kỳ vọng đúng một bid được chấp nhận; các bid bằng nhau còn lại bị từ chối với
mức tối thiểu mới. Số client có thể đặt từ 2 đến 32.

Mỗi lần chạy tạo participant mới. Server giữ participant trong RAM kể cả sau
khi demo kết thúc, nên khởi động lại server trước các lượt demo lặp lại để
không chạm giới hạn 64 participant.

## Chạy chương trình

Terminal 1:

```bash
./server
```

Server mặc định lắng nghe TCP port `8080` và là nơi duy nhất tạo phòng mới.
Client không có quyền tạo phòng; request `CREATE_ROOM` bị từ chối bằng
`CREATE_ROOM_NOT_ALLOWED`. Có thể truyền port khác để chạy
integration test độc lập:

```bash
./server 25000
```

Trong terminal server hiển thị menu thao tác:

```text
** QUAN TRI DAU GIA **
1. Them vat pham dau gia
2. Xem danh sach vat pham
3. Dung server
```

Chọn `1`, sau đó nhập tên vật phẩm. Server tạo phiên đấu giá cho vật phẩm;
participant không thể tự tạo vật phẩm qua protocol.

Phòng mới ở trạng thái chờ và chưa đếm ngược. Sau mỗi bid hợp lệ, server đặt
deadline mới từ thời điểm nhận bid cộng 5 phút; bid hợp lệ tiếp theo lại gia hạn
thêm 5 phút. Cảnh báo vẫn được gửi khi còn 30 giây và 10 giây. Để thử timer
nhanh, có thể truyền khoảng thời gian test (1000–3600000 ms) sau port:

```bash
./server 8080 15000
```

Hết giờ, server kết thúc phiên một lần, giữ người dẫn đầu và giá hợp lệ của G6,
rồi thông báo kết quả cho các thành viên đang kết nối. Vì timer chỉ bắt đầu sau
bid hợp lệ, phòng không có bid sẽ không tự kết thúc với `NO_BID`. Phòng đã kết
thúc không nhận thêm bid hoặc thành viên
mới; hiện chưa có lệnh mở lại phiên. Trạng thái chỉ tồn tại trong RAM.

Server chỉ gửi cảnh báo khi còn 30 giây và 10 giây, không gửi cập nhật thời gian
mỗi giây. Client dùng snapshot thời gian từ server để tự hiển thị đếm ngược cục bộ.
Thành viên vừa JOIN hoặc RECONNECT được gửi snapshot thời gian hiện tại; nếu phiên đã kết
thúc, participant reconnect vào membership cũ được gửi lại kết quả. Sau CONNECT
hoặc RECONNECT, client gọi `GET_SESSION_STATE`; nếu đang tham gia phiên, client
gọi `GET_ROOM_STATE` để lấy tên vật phẩm rồi gọi `GET_AUCTION_STATE` để khôi
phục giá, người dẫn đầu, trạng thái và thời gian còn lại. Vì vậy người JOIN muộn
không phải chờ bid tiếp theo mới biết giá.

Terminal 2:

```bash
./client Alice
```

Client kết nối tới `127.0.0.1:8080`, gửi `CONNECT` và hiển thị participant ID
cùng session token để có thể kết nối lại:

```text
CONNECT_RESULT: OK|P001|<session-token>
```

Lưu `participant ID` và `session-token` để reconnect sau khi client đóng
socket:

```bash
./client --reconnect P001 <session-token>
```

Trong phiên đã kết nối, các lệnh được hỗ trợ:

```text
LIST_ROOMS
exit
```

Hoặc dùng menu tương tác:

```text
** PHIEN DAU GIA TRUC TUYEN **
1. Danh sach vat pham          5. Dat gia
2. Tham gia dau gia            6. Xem phien hien tai
3. Roi phien dau gia           7. Ket noi lai
4. Thong tin vat pham          8. Thoat
```

Khi join thành công, server trả `JOIN_RESULT` rồi `ROOM_STATE`. Client chỉ
cập nhật room local sau khi nhận `OK|<room-id>`; server là nguồn dữ liệu
authoritative.
Trong menu `Place bid`, client chỉ yêu cầu nhập số tiền; room ID lấy từ phòng
hiện tại và auction ID lấy từ `AUCTION_STATE`. Nếu chưa tham gia phòng, client
từ chối đặt giá và không gửi request.

Server khởi tạo sẵn vật phẩm `R001|Laptop Gaming` và
`R002|May anh DSLR`. Mỗi phiên đấu giá mới
được cấp ID tăng dần; tên vật phẩm trùng bị từ chối. Participant, token và phòng
chỉ tồn tại trong bộ nhớ và mất khi server khởi động lại.

## Log giao tiếp

Server và client cùng ghi append vào file `auction.log` tại thư mục hiện tại.
Mỗi dòng log gồm:

- timestamp ISO-8601 và process ID;
- `component` (`SERVER` hoặc `CLIENT`);
- `direction` (`SEND` hoặc `RECV`);
- message type và mã hex;
- `request_id`;
- độ dài payload;
- payload dạng text đã escape (`\n`, `\r`, `\xNN`, dấu nháy).

Ví dụ:

```text
time=2026-11-09T15:20:00+0700 pid=1234 component=CLIENT direction=SEND type=LIST_ROOMS(0x05) request_id=2 payload_len=0 payload=""
```

File được mở ở chế độ append và flush sau mỗi dòng để giữ log khi chương
trình đang chạy. Toàn bộ payload của `CONNECT_RESULT`, `RECONNECT` và
`RECONNECT_RESULT` được che thành `<REDACTED>`, kể cả payload sai định dạng.
Lỗi gửi/nhận và
frame không hợp lệ cũng được ghi với `level=ERROR`.

`auction.log` là dữ liệu runtime, không phải source code; có thể xóa trước một
lần chạy mới nếu muốn log riêng:

```bash
rm -f auction.log
```

## Protocol V1

Mỗi message gồm header 16 byte và payload từ 0 đến 4096 byte:

```text
magic (2) | version (1) | type (1) | request_id (4) |
payload_length (4) | reserved (4)
```

- `magic = 0x4155` (`AU`);
- `version = 1`;
- các số nhiều byte dùng big-endian;
- `reserved` luôn bằng `0`;
- payload không có NUL terminator;
- không gửi trực tiếp `struct C` qua socket.

`send_all()` và `recv_exact()` xử lý partial send/receive, `EINTR` và
disconnect. `decode_header()` từ chối magic, version, reserved hoặc
`payload_length` không hợp lệ. Nếu frame hỏng hoặc payload bị ngắt giữa chừng,
server ghi lỗi và đóng kết nối; server không cố trả `ERROR` bằng một header
không đáng tin cậy.

## Message type và payload

| Message | Mã | Request payload | Response |
|---|---:|---|---|
| `CONNECT` | `0x01` | Tên participant hoặc rỗng | `CONNECT_RESULT` |
| `CONNECT_RESULT` | `0x02` | — | `OK|<participant-id>|<token>` |
| `RECONNECT` | `0x03` | `<participant-id>\|<token>` | `RECONNECT_RESULT` |
| `RECONNECT_RESULT` | `0x04` | — | `OK|<participant-id>|<token>` |
| `LIST_ROOMS` | `0x05` | Rỗng | `ROOM_LIST` |
| `ROOM_LIST` | `0x06` | — | Mỗi dòng `<room-id>|<room-name>` |
| `CREATE_ROOM` | `0x07` | Tên phòng | `MSG_ERROR: CREATE_ROOM_NOT_ALLOWED` |
| `CREATE_ROOM_RESULT` | `0x08` | — | Chỉ giữ mã protocol cũ; server không tạo phòng theo request client |
| `JOIN_ROOM` | `0x09` | `<room-id>` | `JOIN_RESULT` |
| `JOIN_RESULT` | `0x0A` | — | `OK|<room-id>` hoặc `FAIL|<reason>` |
| `LEAVE_ROOM` | `0x0B` | `<room-id>` | `LEAVE_RESULT` |
| `LEAVE_RESULT` | `0x0C` | — | `OK|<room-id>` hoặc `FAIL|<reason>` |
| `GET_ROOM_STATE` | `0x0D` | `<room-id>` | `ROOM_STATE` |
| `ROOM_STATE` | `0x0E` | — | `<room-id>\|<name>\|<OPEN/ENDED>\|<participant-list>\|<count>` |
| `PLACE_BID` | `0x15` | `<room-id>\|<auction-id>\|<amount>` | `BID_RESULT` |
| `BID_RESULT` | `0x16` | — | `OK\|<room-id>\|<amount>` hoặc `FAIL\|<reason>[\|<minimum>]` |
| `BID_UPDATE` | `0x17` | — | `<room-id>\|<auction-id>\|<new-price>\|<leader-id>`; push `request_id=0` |
| `GET_SESSION_STATE` | `0x18` | Rỗng | `SESSION_STATE` |
| `SESSION_STATE` | `0x19` | — | `OK\|<room-id>`; `<room-id>` là `-1` nếu chưa JOIN |
| `GET_AUCTION_STATE` | `0x1A` | `<room-id>` | `AUCTION_STATE`; chỉ member của phòng |
| `AUCTION_STATE` | `0x1B` | — | `<room-id>\|<auction-id>\|<status>\|<price>\|<leader>\|<remaining-ms>\|<starting-price>\|<min-increment>\|<bid-count>` |
| `TIME_UPDATE` | `0x10` | — | Snapshot `<room-id>\|<auction-id>\|<remaining-ms>` khi JOIN/RECONNECT và sau bid hợp lệ; push `request_id=0` |
| `TIME_WARNING` | `0x11` | — | Cảnh báo tại mốc 30 giây hoặc 10 giây; push `request_id=0` |
| `AUCTION_RESULT` | `0x13` | — | `<room-id>\|<auction-id>\|SOLD\|<winner-id>\|<price>` hoặc `<room-id>\|<auction-id>\|NO_BID` (phòng hiện chờ bid nên không tự kết thúc với `NO_BID`); push `request_id=0` |
| `ERROR` | `0x14` | — | Mã lỗi dạng text |

Mọi response ứng với request đều echo đúng `request_id`; thông báo server chủ
động gửi dùng `request_id = 0`.

0x07/0x08 được giữ để tương thích protocol; client gửi 0x07 sẽ nhận lỗi
`CREATE_ROOM_NOT_ALLOWED`. Vì vậy G5 dùng 0x0D/0x0E mới cho
`GET_ROOM_STATE/ROOM_STATE`, không dùng lại mã hiện có. JOIN/LEAVE dùng đúng
0x09–0x0C. G6 dùng mã mới
0x15/0x16/0x17 để tránh xung đột 0x0D/0x0E của room-state. Các message đồng bộ
0x18–0x1B là phần mở rộng tương thích ngược; mã cũ không bị đổi.

Các mã lỗi chính gồm:

- `NOT_CONNECTED`
- `ALREADY_CONNECTED`
- `INVALID_PARTICIPANT_NAME`
- `INVALID_RECONNECT`
- `PARTICIPANT_LIMIT_REACHED`
- `ROOM_LIMIT_REACHED`
- `ROOM_NAME_EXISTS`
- `INVALID_ROOM_NAME`
- `UNEXPECTED_PAYLOAD`
- `ROOM_NOT_FOUND`
- `ALREADY_IN_ROOM`
- `ROOM_ENDED`
- `ROOM_FULL`
- `NOT_IN_ROOM`
- `ROOM_MISMATCH`
- `INVALID_ROOM_ID`
- `INVALID_AMOUNT`
- `AUCTION_NOT_FOUND`
- `AUCTION_NOT_ACTIVE`
- `PRICE_TOO_LOW`
- `UNKNOWN_MESSAGE_TYPE`
- `INTERNAL_ERROR`

Tên participant và tên phòng phải là ASCII in được, không chứa `|`, CR hoặc
LF, và phải nằm trong giới hạn buffer được định nghĩa ở
`include/auction_state.h`.

## Giới hạn và lưu ý bảo mật

- Tối đa 64 participant và 32 phòng trong một tiến trình.
- Participant offline không bị xóa để hỗ trợ reconnect; khi đạt giới hạn
  participant mới, server từ chối participant mới cho tới khi restart.
- Token 32 ký tự hex được tạo từ `/dev/urandom`, chỉ giữ trong RAM và không có
  thời hạn.
- Log có thể chứa tên participant, tên phòng và payload ứng dụng; cần bảo vệ
  quyền đọc file log. Token reconnect được redacted nhưng log vẫn có thể chứa
  dữ liệu hoạt động.
- Đây là TCP raw, không có TLS. Token là credential của phiên, chỉ phù hợp
  cho bài thực hành local, không phải cơ chế xác thực production.
- Server dùng `poll()` và buffer riêng cho từng client, nên một client gửi dở
  frame không chặn các client khác. Một lần `recv()` có thể chứa nhiều frame;
  server tách và xử lý lần lượt từng frame hoàn chỉnh.
- Giới hạn hiện tại là 64 client đồng thời; kết nối vượt giới hạn bị từ chối.
- Chưa có multithreading. Mỗi client có hàng đợi gửi giới hạn và `POLLOUT`;
  khi hàng đợi đầy hoặc không tiến triển trong 15 giây, server ngắt client chậm.
- Frame nhận dở quá 15 giây và socket chưa xác thực quá 30 giây bị đóng để tránh
  chiếm slot. Kết nối đã xác thực và đang idle không bị timeout.

## G5 - JOIN_ROOM / LEAVE_ROOM

- Một participant chỉ tham gia tối đa một room; `participant.current_room_id`
  dùng `NO_ROOM` là `-1`.
- `JOIN_ROOM` xác định participant theo socket/session, không tin room hoặc
  participant ID do payload của client khai báo.
- Room lưu `participant_ids[]`, `participant_count` và trạng thái `ended`.
- JOIN thành công cập nhật đồng thời room membership và
  `participant.current_room_id`, rồi gửi `JOIN_RESULT` và `ROOM_STATE`.
- Khi đấu giá của phòng hiện tại đã kết thúc, JOIN một phòng đang mở sẽ tự
  chuyển participant khỏi membership cũ; bid history và kết quả phòng cũ vẫn
  được giữ nguyên. Với phòng còn hoạt động, participant vẫn chỉ được ở một
  phòng tại một thời điểm.
- LEAVE chỉ xóa membership; participant không bị xóa khỏi Participant Manager,
  bid history chưa tồn tại ở G5 và room không tự kết thúc.
- Disconnect không phải leave: membership và `current_room_id` được giữ. Khi
  reconnect, socket mới được gắn vào participant cũ. Token hợp lệ có thể thay
  thế socket cũ còn half-open; server tách socket cũ trước khi kích hoạt socket
  mới để không làm mất trạng thái `connected`.
- Room có tối đa `32` participant (`MAX_PARTICIPANTS_PER_ROOM`).

## G6 - PLACE_BID / BID_UPDATE

- Mỗi room có một auction `A001` mặc định ở trạng thái `WAITING`; bid hợp lệ đầu
  tiên chuyển phiên sang `RUNNING` và khởi động timer.
- Giá khởi điểm là `100000`, bước giá tối thiểu là `10000`.
- Bid phải là số nguyên dương `int64_t`, không nhận ký tự, dấu âm hoặc overflow.
- Giá tối thiểu là starting price khi chưa có bid; sau đó là
  `current_price + min_increment`.
- Bid thành công cập nhật state trước, ghi `bid_history`, gửi `BID_RESULT`
  cho bidder, rồi broadcast `BID_UPDATE` tới tất cả member trong cùng room.
- BID_UPDATE được gửi cho cả bidder và các member khác trong room. Client
  dùng `request_id = 0`; BID_RESULT echo request ID của PLACE_BID.
- Chỉ client đang connected, đang join room và nằm trong danh sách member mới
  nhận update. Client ở phòng khác hoặc client đã disconnect không nhận.
- Mỗi auction lưu tối đa `128` bid record. Khi đầy, server trả `SERVER_ERROR`
  thay vì thay đổi giá nếu chưa ghi được history.
- Disconnect không reset giá hoặc highest bidder; G7 giữ kết quả của bid hợp lệ
  khi timer kết thúc.
- `GET_AUCTION_STATE` chỉ cho member đúng phòng và trả snapshot authoritative,
  dùng cho JOIN muộn và RECONNECT; client phòng khác nhận `ROOM_MISMATCH` hoặc
  `NOT_IN_ROOM`.

## G7 - timer và kết thúc đấu giá

- Mỗi room có deadline monotonic độc lập; hết hạn được kiểm tra trong event loop
  và ngay trước khi xử lý bid, nên bid đến sau deadline luôn bị từ chối.
- Timer bắt đầu sau bid hợp lệ đầu tiên. Mỗi bid hợp lệ đặt lại deadline thành
  thời điểm xử lý bid cộng 5 phút (hoặc duration override khi chạy test).
- Server không push `TIME_UPDATE` theo chu kỳ; gửi snapshot khi JOIN/RECONNECT
  và sau mỗi bid hợp lệ.
- Khi bid hợp lệ làm timer bắt đầu hoặc gia hạn, server push một snapshot
  `TIME_UPDATE` để client cập nhật countdown cục bộ.
- Server gửi tối đa một `TIME_WARNING` tại mốc 30 giây và một tại mốc 10 giây,
  rồi phát `AUCTION_RESULT` với kết quả `SOLD`.
- Room đã `ENDED` giữ nguyên kết quả trong RAM; member reconnect được phát lại
  kết quả và có thể lấy snapshot với thời gian còn lại bằng `0`.

## G8 - kiểm thử và xử lý lỗi

- Sáu nhóm test bao phủ protocol framing, state G3–G6, timer, multi-client TCP,
  reconnect/session snapshot, late JOIN, access control và redaction của logger.
- Server dùng input/output buffer riêng, giới hạn công việc mỗi vòng `poll()`,
  xử lý partial/coalesced frame và cách ly client gửi header sai hoặc bị treo.
- Ngoài build cảnh báo chuẩn, mã đã được kiểm tra bằng GCC `-fanalyzer` và toàn
  bộ test chạy với AddressSanitizer + UndefinedBehaviorSanitizer.

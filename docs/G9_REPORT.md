# Báo cáo G9: phục vụ nhiều client đồng thời bằng poll()

## Phạm vi

G9 được phát triển trên commit G7–G8 `2d8bfad`. Bản nền đã dùng `poll()`;
G9 hoàn thiện điều phối I/O khi có nhiều kết nối, nhiều request đang chờ hoặc
client chậm. Không thay đổi protocol, quy tắc bid, membership hoặc chính sách
giữ bid khi người dẫn đầu mất kết nối. Mã nguồn G9 nằm trên nhánh
`G9-kiem-thu-va-xu-ly-van-de`.

## Tổ chức mã nguồn

- `server.c`: socket listener, lịch phục vụ slot client, timer và business logic.
- `connection_io.h/.c`: buffer input/output, tách frame, nonblocking I/O,
  giới hạn công việc và timeout. Module nhận callback để chuyển frame hoàn chỉnh
  về server; không tự sửa giá hoặc room.
- `tests/test_connection_io.c`: unit test bằng socketpair và thời gian giả lập.
- `tests/test_server_poll.py`: test TCP thật bằng thư viện chuẩn Python.

Vòng lặp:

```text
Kiểm tra timer các phòng
        ↓
Tạo pollfd từ 64 slot cố định, tính thời gian chờ gần nhất
        ↓
poll(): listener + client cần đọc/ghi
        ↓
Phục vụ từng client theo thứ tự xoay vòng, trong ngân sách frame/byte
        ↓
Nhận tối đa 16 kết nối mới, đưa vào slot trống
        ↓
Lặp lại; SIGINT/SIGTERM → đóng socket và logger
```

## Những vấn đề gặp phải và cách xử lý

| Vấn đề | Nguyên nhân/ảnh hưởng | Cách xử lý G9 | Kiểm chứng |
|---|---|---|---|
| Một client chiếm quá nhiều thời gian | Bản cũ giới hạn số lần `recv()`, nhưng mỗi lần có thể chứa hàng trăm frame nhỏ; xử lý hết các frame trong một lượt làm chậm client khác. | Ngân sách chung 16 frame/client/lượt; giới hạn byte đọc và ghi; xoay slot bắt đầu. | Unit test ngân sách; TCP test client gửi dồn trong khi phòng khác vẫn RUNNING và kết thúc đúng kết quả. |
| Burst hợp lệ làm queue đầy | Chỉ xử lý request mới rồi liên tục thêm response có thể làm đầy queue trước khi có lượt ghi ra socket. | High-water mark tạm dừng đọc/xử lý request khi queue cao; ưu tiên gửi bớt rồi tiếp tục. | 4096 request pipeline đều nhận response đúng request ID và đúng thứ tự. |
| Frame trong RAM bị quên khi chia lượt | Sau khi dùng hết ngân sách, kernel có thể không còn byte mới để phát `POLLIN`, dù input buffer còn frame đầy đủ. | Nhận diện công việc trong buffer, dùng thời gian chờ 0 và xử lý ở lượt sau. | Unit test 32 frame xử lý thành hai lượt mà không gửi thêm byte; TCP pipeline + half-close. |
| Frame mới bị timeout sớm | Mốc `input_started_ms` cũ có thể đi theo nhiều frame liên tiếp nếu buffer luôn còn một phần frame tiếp theo. | Đặt lại mốc cho head frame mới sau khi tiêu thụ frame trước. | Frame đầu bắt đầu tại 1000 ms; hoàn thành tại 15999 ms kèm byte của frame sau. Frame sau không bị timeout tại 16000 ms, hết hạn tại 30999 ms. |
| Timeout nhầm frame đã nhận đủ | Frame đầy đủ đang chờ do ngân sách/backpressure không phải client gửi dở. | Chỉ kiểm tra timeout input với frame chưa đủ. | Unit test giữ frame đầy đủ quá 15 giây giả lập, không bị báo input timeout. |
| Timeout input khi server tạm ngừng đọc | Frame dở có thể hết thời hạn dù server chủ động dừng đọc vì hàng đợi gửi cao. | Tạm dừng kiểm tra timeout input trong giai đoạn này và tính lại từ khi tiếp tục đọc. Timeout gửi vẫn có hiệu lực. | Unit test mô phỏng hết hạn input trong lúc tạm ngừng đọc, sau đó tiếp tục nhận frame. |
| Khó theo dõi socket khi churn | Mảng compact cần đổi chỗ connection khi xóa, làm việc đối chiếu pollfd và session khó kiểm soát hơn. | Slot ổn định trong cả vòng poll; tái sử dụng slot trống ở bước accept. | TCP test 64 slot, reconnect thay slot, 32 kết nối dở đóng/mở và takeover. Đây là cải thiện thiết kế, không khẳng định bản cũ luôn ánh xạ sai. |
| Cần củng cố nonblocking ở mức socket | Bản nền dùng `MSG_DONTWAIT` từng thao tác nhưng accepted socket chưa bật `O_NONBLOCK`. | Bật `O_NONBLOCK` và `FD_CLOEXEC`, bảo toàn flag cũ bằng F_GETFL/F_GETFD. | Unit test đọc lại descriptor flags. |
| Partial send và EAGAIN | `send()` có thể chỉ nhận một phần dữ liệu; thử lại sai có thể lặp hoặc mất byte. | Giữ output offset, chỉ tiến offset theo số byte gửi được; EAGAIN trả về event loop. | Thu nhỏ SO_SNDBUF bằng socketpair để tạo EAGAIN thực; so sánh toàn bộ byte trước/sau khi queue compact. |
| Mất response khi client half-close | Client có thể ngừng gửi nhưng vẫn chờ nhận các response đã yêu cầu. | EOF đầu vào được đánh dấu riêng; gửi hết queue rồi đóng. | Unit test 3 response; TCP test 4096 response rồi EOF. |
| Stdout có thể chặn event loop | Log mỗi lần accept vào pipe/terminal không được đọc có thể làm stdout đầy và `printf()` chặn. | Chỉ giữ dòng startup trên stdout; log kết nối qua logger. | Test churn không cần drain stdout liên tục. File logger vẫn là I/O đồng bộ, chưa loại bỏ mọi nguồn blocking. |
| Khó kiểm tra giới hạn và tác động G7 | Cần phân biệt số socket với số participant và bảo đảm timer không bị dừng bởi tải I/O. | Giữ 64 client, test kết nối dư, full room và reconnect thay vì tạo participant mới sau khi đạt quota. | 64 participant trong 2 phòng × 32, kết nối thứ 65 bị từ chối; timer vẫn chốt SOLD/NO_BID khi có slow reader. |

## Thông số hiện tại

- 64 socket client đồng thời; socket listener theo dõi riêng.
- 64 participant tổng cộng, tính cả offline; 32 room; 32 member/room.
- 16 frame và tối đa 16 lần gọi `recv()` mỗi client mỗi lượt.
- Tối đa 16448 byte đọc và 16448 byte gửi/client/lượt.
- Input buffer 8224 byte; output queue 32896 byte; high-water mark 16448 byte.
- Timeout frame dở: 15 giây. Timeout queue không tiến triển: 15 giây.
- Timeout socket chưa xác thực: 30 giây. Client đã xác thực và idle không bị
  ngắt chỉ vì không thao tác.
- `poll()` chờ tối đa 250 ms, rút ngắn theo deadline hoặc công việc có sẵn.

## Kiểm thử

```bash
make all test
make test-g9
```

`make test` chạy sáu nhóm G1–G8 hiện có và hai nhóm mới của G9.

Unit I/O có 8 kịch bản, dùng socketpair và truyền mốc thời gian trực tiếp để
kiểm tra timeout, không cần chờ thật 15/30 giây.

TCP integration có 7 kịch bản:

1. 64 client kết nối, hai phòng đủ 32 member, từ chối kết nối thứ 65, tái sử
   dụng slot qua RECONNECT.
2. 4096 LIST_ROOMS gửi pipeline, client SHUT_WR, nhận đủ response có thứ tự rồi EOF.
3. Client giữ header dở/hỏng không chặn client bình thường; frame phân mảnh hợp lệ.
4. 12 client đặt cùng giá trên hai phòng: đúng một bid được chấp nhận mỗi phòng,
   giá và leader nhất quán trên các snapshot.
5. Client đọc chậm gửi 65536 request: phòng khác vẫn được phục vụ khi RUNNING,
   timer chốt SOLD/NO_BID, bid sau deadline bị từ chối.
6. Hai người dẫn đầu ngắt kết nối trước hạn: một người bị vượt giá; người còn
   lại vẫn thắng khi offline; reconnect khôi phục kết quả.
7. Churn 32 kết nối dở, takeover session đang online, kiểm tra socket mới và
   socket phòng khác vẫn có membership đúng.

Mỗi server test dùng port 0 và thư mục tạm riêng. Việc đồng bộ dùng response,
EOF, barrier, selector và thời hạn chờ, không dựa vào sleep cố định.

Kết quả kiểm thử trước khi đưa lên nhánh G9:

- Các nhóm G1–G8 hiện có: qua.
- 8 kịch bản unit I/O mới: qua, bao gồm EAGAIN thực sự và timeout giả lập.
- 7 kịch bản TCP G9 mới: qua, bao gồm 64 client và pipeline 4096 request.
- Build `-O2 -Werror -fanalyzer`: qua, không có cảnh báo GCC analyzer.
- Toàn bộ test với `-fsanitize=address,undefined -Werror`: qua, không báo lỗi
  sanitizer trong các kịch bản đã chạy.

Lệnh xác minh bộ nhớ:

```bash
make -B all test CFLAGS='-Wall -Wextra -Wpedantic -Werror -std=c11 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer'
```

## Giới hạn còn lại

- Kết quả test là xác nhận chức năng ở các kịch bản trên, không phải benchmark
  chứng minh mức tải tối đa, độ trễ p95/p99 hay bảo đảm thời gian thực cứng.
- `poll()` vẫn duyệt tuyến tính; bảng 64 slot và mảng RAM có giới hạn cố định.
- Logger ghi file đồng bộ; filesystem chậm vẫn có thể làm tăng độ trễ event loop.
- Backpressure chỉ tạm dừng request; notification vẫn có thể làm đầy queue và
  khiến slow client bị ngắt. Client reconnect để lấy snapshot.
- Socket và participant có vòng đời khác nhau: đóng socket không xóa participant
  hoặc giải phóng quota participant; chưa có TTL/database/TLS.
- Không có heartbeat xác nhận client đã xử lý message, cũng chưa có idempotency
  cho request retry. Token hợp lệ có thể thay thế socket cũ half-open.
- Deadline vẫn căn cứ thời điểm server kiểm tra bid; chưa phân xử theo timestamp
  nhận tại kernel hoặc bù độ trễ mạng.

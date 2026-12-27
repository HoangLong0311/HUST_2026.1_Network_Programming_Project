/**
 * @file server_internal.h
 * @brief Trạng thái kết nối và API nội bộ chia sẻ giữa các module server.
 *
 * server.c sở hữu event loop và auction_state; server_transport.c ghép frame và
 * phục vụ socket; server_core.c xử lý request/state serialization; server_auction.c
 * xử lý bid/timer/broadcast. Các buffer nằm trong struct để giới hạn bộ nhớ theo
 * MAX_CLIENTS. Server hiện xử lý state trong một event loop, không đa luồng.
 */
#ifndef SERVER_INTERNAL_H
#define SERVER_INTERNAL_H

/* Dữ liệu participant/room và các giới hạn fixed-capacity. */
#include "auction_state.h"
/* Logger và Protocol V1 được dùng bởi các module server. */
#include "logger.h"
#include "protocol.h"

#include <stddef.h>
#include <stdint.h>

/** Số socket client tối đa được event loop giữ đồng thời. */
#define MAX_CLIENTS 64U
/** Buffer nhận chứa tối đa hai frame, đơn vị byte. */
#define INPUT_BUFFER_SIZE (PROTOCOL_HEADER_SIZE + PROTOCOL_MAX_PAYLOAD) * 2U
/** Queue gửi chứa tối đa tám frame, đơn vị byte. */
#define OUTPUT_BUFFER_SIZE (PROTOCOL_HEADER_SIZE + PROTOCOL_MAX_PAYLOAD) * 8U
/** Thời gian tối đa không tiến triển khi gửi queue, đơn vị mili giây. */
#define OUTPUT_STALL_TIMEOUT_MS UINT64_C(15000)
/** Thời gian tối đa giữ frame nhận chưa hoàn chỉnh, đơn vị mili giây. */
#define INPUT_STALL_TIMEOUT_MS UINT64_C(15000)
/** Thời hạn socket phải xác thực sau khi connect, đơn vị mili giây. */
#define AUTH_TIMEOUT_MS UINT64_C(30000)

/** Socket cùng buffer I/O và participant session đang gắn với nó. */
struct client_connection {
    /** File descriptor TCP; giá trị âm biểu thị slot đã đóng. */
    int socket_fd;
    /** Số byte đầu input hiện đang chứa dữ liệu chưa xử lý. */
    size_t input_length;
    /** Thời điểm monotonic bắt đầu tích lũy frame dở, đơn vị mili giây. */
    uint64_t input_started_ms;
    /** Thời điểm socket được accept, dùng kiểm tra AUTH_TIMEOUT_MS. */
    uint64_t connected_ms;
    /** Byte stream nhận dở hoặc các frame chưa xử lý. */
    uint8_t input[INPUT_BUFFER_SIZE];
    /** Offset cuối của dữ liệu hợp lệ trong output queue. */
    size_t output_length;
    /** Offset byte kế tiếp cần gửi trong output queue. */
    size_t output_offset;
    /** Mốc tiến triển gửi queue, dùng phát hiện client đọc quá chậm. */
    uint64_t output_progress_ms;
    /** Các frame đã xếp chờ gửi; đoạn [output_offset, output_length) còn hiệu lực. */
    uint8_t output[OUTPUT_BUFFER_SIZE];
    /** Cờ queue/protocol không thể phục hồi, event loop cần đóng socket. */
    int output_failed;
    /** Peer đã đóng chiều gửi; server có thể còn xả output queue. */
    int input_closed;
    /** Participant session gắn với socket, NULL trước khi xác thực. */
    struct participant *participant;
};

/** Logger do server.c khởi tạo và đóng. */
extern struct logger server_logger;
/** Mảng kết nối do server.c sở hữu; các module chỉ mượn để tìm/broadcast. */
extern struct client_connection *active_clients;
/** Con trỏ tới số slot đang dùng trong active_clients. */
extern size_t *active_client_count;
/** Thời lượng mỗi lượt sau bid hợp lệ, đơn vị mili giây. */
extern uint64_t auction_duration_ms;

/**
 * @brief Đọc clock monotonic và đổi sang mili giây.
 * @param value Output: nơi nhận timestamp.
 * @return 0 thành công; -1 clock lỗi/tham số sai.
 * @pre value khác NULL.
 * @ownership Không cấp phát.
 * @thread_safety An toàn giữa các caller độc lập.
 */
int monotonic_ms(uint64_t *value);
/**
 * @brief Encode frame và nối vào output queue của client có socket_fd.
 * @param socket_fd Input: socket đích đang nằm trong active_clients.
 * @param type Input: message type.
 * @param request_id Input: correlation ID; 0 cho notification.
 * @param payload Input: payload được mượn trong lời gọi.
 * @param payload_length Input: độ dài payload tính bằng byte.
 * @return PROTOCOL_OK nếu xếp queue; PROTOCOL_ERROR nếu quá giới hạn/lỗi.
 * @pre payload khác NULL khi length > 0; active client globals đã gán.
 * @ownership Không giữ payload; queue nằm trong client_connection.
 * @thread_safety Chỉ event loop server gọi; không đồng bộ nội bộ.
 */
int send_payload(int socket_fd, uint8_t type, uint32_t request_id,
                 const void *payload, size_t payload_length);
/**
 * @brief Chuyển chuỗi NUL-terminated thành payload rồi xếp frame gửi.
 * @param socket_fd Input: socket client đích.
 * @param type Input: message type.
 * @param request_id Input: correlation ID.
 * @param text Input: chuỗi payload.
 * @return Kết quả xếp frame của send_payload.
 * @pre text khác NULL; socket đang được server quản lý.
 * @ownership Không giữ text.
 * @thread_safety Chỉ event loop server gọi.
 */
int send_text(int socket_fd, uint8_t type, uint32_t request_id,
              const char *text);
/**
 * @brief Xếp MSG_ERROR với error code dạng text.
 * @param socket_fd Input: socket client.
 * @param request_id Input: ID request gây lỗi.
 * @param code Input: error code NUL-terminated.
 * @return Kết quả xếp message.
 * @pre code khác NULL; socket được server quản lý.
 * @ownership Không giữ code.
 * @thread_safety Chỉ event loop server gọi.
 */
int send_error(int socket_fd, uint32_t request_id, const char *code);
/**
 * @brief Validate payload printable rồi copy thành chuỗi NUL-terminated.
 * @param message Input: frame cần đọc.
 * @param destination Output: buffer caller nhận text.
 * @param destination_capacity Input: dung lượng buffer gồm NUL.
 * @param allow_empty Input: khác 0 nếu cho phép payload rỗng.
 * @param allow_pipe Input: khác 0 nếu cho phép ký tự '|'.
 * @return 0 hợp lệ; -1 nếu byte, length hoặc capacity sai.
 * @pre message/destination khác NULL; buffer đủ payload_length + 1 byte.
 * @ownership Caller sở hữu destination; hàm không cấp phát.
 * @thread_safety Reentrant với buffer riêng.
 */
int payload_to_text(const struct message *message, char *destination,
                    size_t destination_capacity, int allow_empty,
                    int allow_pipe);
/**
 * @brief Serialize toàn bộ room thành MSG_ROOM_LIST.
 * @param socket_fd Input: client nhận response.
 * @param request_id Input: ID request.
 * @param state Input: state chứa room list.
 * @return PROTOCOL_OK nếu xếp được; PROTOCOL_ERROR nếu buffer/queue lỗi.
 * @pre state khác NULL; socket nằm trong active_clients.
 * @ownership Chỉ đọc state; buffer serialize nằm trên stack trong lời gọi.
 * @thread_safety Chỉ event loop server truy cập state và queue.
 */
int send_room_list(int socket_fd, uint32_t request_id,
                   const struct auction_state *state);
/**
 * @brief Serialize metadata, membership và count của room.
 * @param socket_fd Input: client nhận response.
 * @param request_id Input: ID request.
 * @param room Input: room cần serialize.
 * @return Kết quả xếp MSG_ROOM_STATE.
 * @pre room khác NULL; socket đang được quản lý.
 * @ownership Chỉ đọc room; không cấp phát lâu dài.
 * @thread_safety Chỉ event loop server truy cập room.
 */
int send_room_state(int socket_fd, uint32_t request_id,
                    const struct auction_room *room);
/**
 * @brief Gửi room ID hiện tại của participant session.
 * @param socket_fd Input: client nhận response.
 * @param request_id Input: ID request.
 * @param participant Input: session cần serialize; NULL tạo lỗi NOT_CONNECTED.
 * @return Kết quả xếp response/error.
 * @pre socket đang được server quản lý.
 * @ownership Chỉ đọc participant.
 * @thread_safety Chỉ event loop server truy cập session.
 */
int send_session_state(int socket_fd, uint32_t request_id,
                       const struct participant *participant);
/**
 * @brief Gửi snapshot giá, leader, timer và cấu hình auction.
 * @param socket_fd Input: client nhận response.
 * @param request_id Input: ID request.
 * @param room Input: room cần serialize.
 * @param now Input: timestamp monotonic tính bằng mili giây.
 * @return Kết quả xếp MSG_AUCTION_STATE.
 * @pre room khác NULL; now cùng clock domain với deadline.
 * @ownership Chỉ đọc room.
 * @thread_safety Chỉ event loop server truy cập room.
 */
int send_auction_state(int socket_fd, uint32_t request_id,
                       const struct auction_room *room, uint64_t now);
/**
 * @brief Kiểm tra participant ID có thuộc membership của room.
 * @param room Input: room cần kiểm tra.
 * @param participant_id Input: ID NUL-terminated.
 * @return Khác 0 nếu là thành viên; 0 nếu không hoặc tham số NULL.
 * @pre room/participant_id còn hiệu lực.
 * @ownership Chỉ đọc; không cấp phát.
 * @thread_safety An toàn khi không có writer đồng thời.
 */
int participant_in_room(const struct auction_room *room,
                        const char *participant_id);
/**
 * @brief Xử lý MSG_CONNECT và gắn participant mới vào socket.
 * @param socket_fd Input: client socket.
 * @param message Input: connect frame.
 * @param state Input/Output: state nhận participant.
 * @param current_participant Input/Output: slot session của connection.
 * @return Kết quả xếp response; PROTOCOL_ERROR nếu send lỗi.
 * @pre message/state/current_participant hợp lệ.
 * @ownership Participant thuộc state; không cấp phát heap.
 * @thread_safety Chỉ event loop server gọi.
 */
int handle_connect(int socket_fd, const struct message *message,
                   struct auction_state *state,
                   struct participant **current_participant);
/**
 * @brief Xác thực reconnect và có thể thay socket cũ cùng participant session.
 * @param socket_fd Input: socket mới.
 * @param message Input: frame chứa participant ID/token.
 * @param state Input/Output: state session.
 * @param current_participant Output: session gắn với socket mới khi thành công.
 * @param clients Input/Output: connection list có thể chứa socket cũ.
 * @param client_count Input: số slot hợp lệ trong clients.
 * @return Kết quả xếp response/error.
 * @pre Mảng clients có client_count phần tử; state/message hợp lệ.
 * @ownership Participant thuộc state; clients do server sở hữu.
 * @thread_safety Chỉ event loop server gọi.
 */
int handle_reconnect(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant **current_participant,
                     struct client_connection *clients, size_t client_count);
/**
 * @brief Xử lý yêu cầu tham gia room và trả room snapshot khi thành công.
 * @param socket_fd Input: client socket.
 * @param message Input: frame chứa room ID.
 * @param state Input/Output: state membership.
 * @param participant Input: session đã xác thực hoặc NULL.
 * @return Kết quả xếp response; PROTOCOL_ERROR nếu serialize/send lỗi.
 * @pre state/message hợp lệ; socket đang được quản lý.
 * @ownership Không cấp phát; state sở hữu room và participant.
 * @thread_safety Chỉ event loop server gọi.
 */
int handle_join_room(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant *participant);
/**
 * @brief Xử lý yêu cầu rời room hiện tại.
 * @param socket_fd Input: client socket.
 * @param message Input: frame chứa room ID.
 * @param state Input/Output: state membership.
 * @param participant Input: session đã xác thực hoặc NULL.
 * @return Kết quả xếp response và room snapshot.
 * @pre state/message hợp lệ; socket đang được quản lý.
 * @ownership Không cấp phát; state sở hữu dữ liệu.
 * @thread_safety Chỉ event loop server gọi.
 */
int handle_leave_room(int socket_fd, const struct message *message,
                      struct auction_state *state,
                      struct participant *participant);
/**
 * @brief Kiểm tra bid, cập nhật room và broadcast cho thành viên.
 * @param socket_fd Input: client gửi bid.
 * @param message Input: frame chứa room, auction và amount.
 * @param state Input/Output: state auction.
 * @param participant Input: session đặt bid.
 * @param clients Input: connection list nhận broadcast.
 * @param client_count Input: số slot hợp lệ trong clients.
 * @return Kết quả xếp response; PROTOCOL_ERROR khi xử lý/gửi lỗi.
 * @pre state/message hợp lệ và clients có client_count phần tử.
 * @ownership State/clients do server sở hữu; hàm không cấp phát heap.
 * @thread_safety Chỉ event loop server gọi để serialize bid.
 */
int handle_place_bid(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant *participant,
                     struct client_connection *clients, size_t client_count);
/**
 * @brief Quét timer mọi room và phát cảnh báo/kết quả khi đến mốc.
 * @param state Input/Output: state có timer cần cập nhật.
 * @param now Input: timestamp monotonic tính bằng mili giây.
 * @param clients Input: danh sách socket nhận event.
 * @param client_count Input: số slot hợp lệ trong clients.
 * @return Không có.
 * @pre State/list còn hiệu lực; now cùng clock domain với deadline.
 * @ownership Không cấp phát; state và clients do server sở hữu.
 * @thread_safety Chỉ event loop server gọi.
 */
void process_timers(struct auction_state *state, uint64_t now,
                    struct client_connection *clients, size_t client_count);
/**
 * @brief Gửi timer hoặc kết quả hiện tại cho một connection.
 * @param client Input: client cần snapshot.
 * @param state Input: state room/session.
 * @param now Input: timestamp monotonic tính bằng mili giây.
 * @return Không có; bỏ qua nếu client không phải member hợp lệ.
 * @pre Các con trỏ còn hiệu lực; now cùng clock domain với deadline.
 * @ownership Không cấp phát; client/state do server sở hữu.
 * @thread_safety Chỉ event loop server gọi.
 */
void send_timer_snapshot(struct client_connection *client,
                         struct auction_state *state, uint64_t now);

/**
 * @brief Đọc bytes không chặn, ghép frame và dispatch request của client.
 * @param client Input/Output: connection buffer/socket.
 * @param state Input/Output: state có thể được handler cập nhật.
 * @param clients Input: connection list cho broadcast/reconnect.
 * @param client_count Input: số slot hợp lệ.
 * @return 0 tiếp tục; 1 peer đóng sạch; -1 lỗi socket/frame/handler.
 * @pre State/list còn hiệu lực; client thuộc list.
 * @ownership Không cấp phát; buffer thuộc client_connection.
 * @thread_safety Chỉ event loop server gọi.
 */
int read_client(struct client_connection *client, struct auction_state *state,
                struct client_connection *clients, size_t client_count);
/**
 * @brief Flush output queue qua socket không chặn.
 * @param client Input/Output: connection có queue và offset.
 * @return 0 nếu xong hoặc tạm chờ POLLOUT; -1 lỗi socket/clock.
 * @pre client còn sống và thuộc event loop.
 * @ownership Queue nằm trong client; không cấp phát.
 * @thread_safety Chỉ event loop server gọi.
 */
int write_client(struct client_connection *client);
/**
 * @brief Đóng socket và reset connection slot.
 * @param client Input/Output: slot cần dọn.
 * @return Không có.
 * @pre client khác NULL và còn sống.
 * @ownership Đóng socket; không giải phóng participant thuộc auction_state.
 * @thread_safety Chỉ event loop server gọi.
 */
void close_client(struct client_connection *client);

#endif

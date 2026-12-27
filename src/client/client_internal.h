/**
 * @file client_internal.h
 * @brief Trạng thái và API nội bộ dùng chung giữa các module client.
 *
 * client.c điều phối menu/session; client_session.c xử lý request và push;
 * client_display.c diễn giải payload để hiển thị. Các biến extern là state
 * process-wide của một client đơn luồng, không phải API cho thread song song.
 */
#ifndef CLIENT_INTERNAL_H
#define CLIENT_INTERNAL_H

/* Dùng capacity, room sentinel và auction ID trong state client. */
#include "auction_state.h"
/* Logger và frame protocol dùng chung giữa client modules. */
#include "logger.h"
#include "protocol.h"

#include <stddef.h>
#include <stdint.h>

/** Logger process-wide của client; khởi tạo/đóng tại client.c. */
extern struct logger client_logger;
/** Auction ID đang được client theo dõi; buffer toàn cục cố định. */
extern char current_auction_id[AUCTION_ID_CAPACITY];
/** Participant ID được server cấp cho session hiện tại. */
extern char current_participant_id[PARTICIPANT_ID_CAPACITY];
/** Tên hiển thị vật phẩm của room hiện tại, có thể rỗng nếu chưa đồng bộ. */
extern char current_item_name[ROOM_NAME_CAPACITY];
/** Room ID hiện tại hoặc NO_ROOM. */
extern char current_room_id[ROOM_ID_CAPACITY];
/** Deadline countdown local theo clock monotonic, đơn vị mili giây. */
extern uint64_t countdown_deadline_ms;
/** Giá trị giây cuối đã xử lý để tránh cập nhật UI lặp. */
extern uint64_t countdown_last_displayed;
/** Cờ countdown local đang hoạt động. */
extern int countdown_active;

/**
 * @brief Xác thực chuỗi dùng trong payload/ID.
 * @param text Input: chuỗi NUL-terminated.
 * @param maximum_length Input: capacity tối đa, bao gồm NUL.
 * @param allow_empty Input: khác 0 nếu cho phép chuỗi rỗng.
 * @return Khác 0 nếu hợp lệ, 0 nếu sai.
 * @pre text khác NULL; maximum_length phù hợp trường đích.
 * @ownership Không cấp phát; không giữ text.
 * @thread_safety Reentrant nếu text không bị sửa đồng thời.
 */
int is_safe_text(const char *text, size_t maximum_length, int allow_empty);
/**
 * @brief Cập nhật countdown local từ message server.
 * @param message Input: frame có payload còn hiệu lực.
 * @return Không có; cập nhật biến global của client.
 * @pre message khác NULL và payload_length nằm trong giới hạn protocol.
 * @ownership Không cấp phát; không giữ message.
 * @thread_safety Không thread-safe do cập nhật state global; gọi từ luồng client.
 */
void update_countdown_from_message(const struct message *message);
/**
 * @brief Tính lại thời gian còn lại theo clock monotonic.
 * @return Không có; chỉ xử lý khi số giây hiển thị thay đổi.
 * @pre Client globals đã được khởi tạo.
 * @ownership Không cấp phát.
 * @thread_safety Không thread-safe do đọc/ghi biến global.
 */
void print_countdown_if_changed(void);
/**
 * @brief Diễn giải payload theo message type và cập nhật item name hiện hành.
 * @param message Input: frame server đã nhận.
 * @return Không có.
 * @pre message khác NULL; payload_length không vượt PROTOCOL_MAX_PAYLOAD.
 * @ownership Không cấp phát lâu dài; message do caller sở hữu.
 * @thread_safety Không thread-safe do phụ thuộc/cập nhật client globals.
 */
void client_print_payload(const struct message *message);

/**
 * @brief Gửi request rồi nhận response đúng request ID/type.
 * @param socket_fd Input: socket server.
 * @param type Input: message type gửi.
 * @param request_id Input: ID tương quan.
 * @param payload Input: payload mượn; NULL nếu rỗng.
 * @param payload_length Input: độ dài payload tính bằng byte.
 * @param expected_type Input: message type response mong đợi.
 * @param label Input: nhãn hiển thị, có thể NULL.
 * @return 0 thành công, 1 server từ chối, -1 lỗi I/O/giao thức.
 * @pre socket_fd hợp lệ; payload đủ payload_length byte.
 * @ownership Không giữ payload; caller sở hữu socket.
 * @thread_safety Không đồng bộ; chỉ một luồng nên điều khiển socket client.
 */
int exchange_request(int socket_fd, uint8_t type, uint32_t request_id,
                     const void *payload, size_t payload_length,
                     uint8_t expected_type, const char *label);
/**
 * @brief Nhận response khớp request ID và type, xử lý notification xen giữa.
 * @param socket_fd Input: socket server.
 * @param request_id Input: ID cần khớp.
 * @param expected_type Input: message type mong đợi.
 * @param label Input: nhãn hiển thị, có thể NULL.
 * @return 0 response hợp lệ; 1 server từ chối; -1 lỗi I/O/giao thức.
 * @pre socket_fd hợp lệ; chỉ một reader dùng socket.
 * @ownership Không đóng socket; caller sở hữu socket.
 * @thread_safety Không đồng bộ socket hoặc client globals.
 */
int receive_response(int socket_fd, uint32_t request_id,
                     uint8_t expected_type, const char *label);
/**
 * @brief Gửi request, nhận response đúng loại và copy payload ra buffer caller.
 * @param socket_fd Input: socket server.
 * @param type Input: request type.
 * @param request_id Input: ID tương quan.
 * @param payload Input: request payload, có thể NULL khi length bằng 0.
 * @param payload_length Input: số byte payload.
 * @param expected_type Input: response type cần nhận.
 * @param label Input: nhãn hiển thị, có thể NULL.
 * @param response Output: buffer nhận payload NUL-terminated.
 * @param response_capacity Input: capacity buffer gồm byte NUL.
 * @return 0 thành công, 1 server từ chối, -1 lỗi gửi/nhận/độ dài.
 * @pre response khác NULL nếu cần copy; response_capacity đủ lớn.
 * @ownership Caller cấp phát response và payload; hàm không giữ/giải phóng.
 * @thread_safety Caller serialize thao tác trên socket và state client.
 */
int exchange_request_copy(int socket_fd, uint8_t type, uint32_t request_id,
                          const void *payload, size_t payload_length,
                          uint8_t expected_type, const char *label,
                          char *response, size_t response_capacity);
/**
 * @brief Gửi GET_AUCTION_STATE cho room cụ thể.
 * @param socket_fd Input: socket server.
 * @param request_id Input: ID tương quan.
 * @param room_id Input: room ID NUL-terminated.
 * @return 0 thành công, 1 server từ chối, -1 lỗi I/O/giao thức.
 * @pre room_id hợp lệ và socket đã xác thực/tham gia room theo chính sách server.
 * @ownership Không cấp phát; không đóng socket.
 * @thread_safety Caller serialize request/response trên socket.
 */
int request_auction_state(int socket_fd, uint32_t request_id,
                          const char *room_id);
/**
 * @brief Đồng bộ session, room state và auction snapshot sau connect/reconnect.
 * @param socket_fd Input: socket đã xác thực.
 * @param request_id Input/Output: bộ đếm request ID được tăng trong hàm.
 * @param current_room_id Output: buffer caller nhận room ID/NO_ROOM.
 * @return 0 đồng bộ thành công; 1 server từ chối; -1 I/O hoặc payload sai.
 * @pre request_id/current_room_id khác NULL; buffer room đủ ROOM_ID_CAPACITY.
 * @ownership Không cấp phát; caller sở hữu buffer và socket.
 * @thread_safety Không thread-safe; cần độc quyền socket và client globals.
 */
int synchronize_session(int socket_fd, uint32_t *request_id,
                        char current_room_id[ROOM_ID_CAPACITY]);
/**
 * @brief Poll stdin và socket để tiếp tục nhận notification trong lúc chờ input.
 * @param socket_fd Input: socket server.
 * @param text Output: buffer caller nhận dòng NUL-terminated.
 * @param capacity Input: dung lượng buffer; phải lớn hơn 1.
 * @return 1 có dòng hoặc input quá dài; 0 EOF; -1 lỗi poll/socket.
 * @pre text khác NULL, capacity > 1, socket_fd hợp lệ.
 * @ownership Caller cấp phát text và sở hữu socket.
 * @thread_safety Không thread-safe với reader khác trên cùng socket/stdin.
 */
int read_live_line(int socket_fd, char *text, size_t capacity);

#endif

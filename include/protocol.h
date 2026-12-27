/**
 * @file protocol.h
 * @brief Khai báo cấu trúc frame và API truyền nhận Protocol V1.
 *
 * common.h cung cấp magic, version, type và giới hạn payload. Header này mô tả
 * cách đóng gói các trường đó vào byte stream TCP; protocol.c triển khai encode,
 * decode và vòng lặp gửi/nhận đủ dữ liệu. Caller sở hữu buffer truyền vào/ra.
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

/* Dùng chung kích thước và mã message để hai đầu kết nối thống nhất wire format. */
#include "common.h"

/** Header cố định 16 byte, các số nhiều byte được mã hóa theo network byte order. */
struct message_header {
    /** Magic protocol dùng phát hiện frame không hợp lệ. */
    uint16_t magic;
    /** Phiên bản wire protocol. */
    uint8_t version;
    /** Mã message_type, quyết định ý nghĩa payload. */
    uint8_t type;
    /** ID tương quan request/response; 0 dành cho notification server đẩy. */
    uint32_t request_id;
    /** Số byte payload theo sau header, không vượt PROTOCOL_MAX_PAYLOAD. */
    uint32_t payload_length;
    /** Trường dành riêng, hiện phải bằng 0. */
    uint32_t reserved;
};

/** Frame đã giải mã; payload là buffer nhúng, không cần cấp phát riêng. */
struct message {
    /** Metadata của frame hiện tại. */
    struct message_header header;
    /** Payload nhận được; chỉ payload_length byte đầu có ý nghĩa. */
    uint8_t payload[PROTOCOL_MAX_PAYLOAD];
};

/** Kết quả các thao tác protocol; giá trị này không phải errno. */
enum protocol_result {
    /** Lỗi I/O, tham số hoặc frame không hợp lệ. */
    PROTOCOL_ERROR = -1,
    /** Peer đóng socket trước khi bắt đầu frame tiếp theo. */
    PROTOCOL_DISCONNECT = 0,
    /** Thao tác hoàn tất thành công. */
    PROTOCOL_OK = 1
};

/**
 * @brief Gửi đủ dữ liệu qua socket, xử lý các lần gửi một phần.
 * @param socket_fd Input: socket đã kết nối và có quyền ghi.
 * @param buffer Input: vùng dữ liệu do caller sở hữu, giữ hiệu lực trong lời gọi.
 * @param length Input: số byte cần gửi.
 * @return PROTOCOL_OK nếu gửi đủ; PROTOCOL_ERROR nếu socket không thể hoàn tất.
 * @pre buffer khác NULL khi length > 0; socket_fd hợp lệ.
 * @ownership Không cấp phát/giải phóng buffer.
 * @thread_safety Không giữ state dùng chung; an toàn nếu caller đồng bộ thứ tự ghi frame.
 */
int send_all(int socket_fd, const void *buffer, size_t length);
/**
 * @brief Đọc đủ dữ liệu từ socket, phân biệt EOF sạch và frame bị cắt.
 * @param socket_fd Input: socket đã kết nối và có quyền đọc.
 * @param buffer Output: vùng caller cấp phát để nhận byte.
 * @param length Input: số byte cần đọc.
 * @return PROTOCOL_OK khi đủ byte; PROTOCOL_DISCONNECT nếu EOF trước byte đầu;
 *         PROTOCOL_ERROR nếu lỗi I/O hoặc EOF giữa dữ liệu.
 * @pre buffer khác NULL khi length > 0; socket_fd hợp lệ.
 * @ownership Không cấp phát/giải phóng buffer.
 * @thread_safety Không giữ state dùng chung; việc đọc đồng thời cùng socket cần caller đồng bộ.
 */
int recv_exact(int socket_fd, void *buffer, size_t length);
/**
 * @brief Xác thực header rồi mã hóa thành wire format Protocol V1.
 * @param header Input: header cần encode.
 * @param encoded Output: buffer caller cấp phát đủ PROTOCOL_HEADER_SIZE byte.
 * @return PROTOCOL_OK nếu header hợp lệ; PROTOCOL_ERROR nếu tham số/trường sai.
 * @pre Cả hai con trỏ khác NULL.
 * @ownership Không cấp phát/giải phóng buffer.
 * @thread_safety An toàn khi caller dùng các buffer riêng.
 */
int encode_header(const struct message_header *header,
                  uint8_t encoded[PROTOCOL_HEADER_SIZE]);
/**
 * @brief Giải mã header network byte order và kiểm tra các giới hạn giao thức.
 * @param encoded Input: đúng PROTOCOL_HEADER_SIZE byte đã nhận.
 * @param header Output: cấu trúc caller cấp phát nhận các trường đã giải mã.
 * @return PROTOCOL_OK nếu hợp lệ; PROTOCOL_ERROR nếu magic/version/length/reserved sai.
 * @pre Cả hai con trỏ khác NULL.
 * @ownership Không cấp phát/giải phóng bộ nhớ.
 * @thread_safety An toàn khi caller dùng các buffer riêng.
 */
int decode_header(const uint8_t encoded[PROTOCOL_HEADER_SIZE],
                  struct message_header *header);
/**
 * @brief Gửi một frame gồm header và payload tùy chọn.
 * @param socket_fd Input: socket đích.
 * @param header Input: header hợp lệ; payload_length mô tả payload.
 * @param payload Input: vùng dữ liệu mượn trong lời gọi; NULL chỉ hợp lệ khi rỗng.
 * @return PROTOCOL_OK nếu frame gửi đủ; PROTOCOL_ERROR nếu validate hoặc I/O lỗi.
 * @pre socket_fd hợp lệ; payload đủ payload_length byte.
 * @ownership Không giữ hoặc giải phóng payload.
 * @thread_safety Caller cần serialize nhiều frame cùng socket.
 */
int send_message(int socket_fd, const struct message_header *header,
                 const void *payload);
/**
 * @brief Đọc một frame hoàn chỉnh và xác thực header trước payload.
 * @param socket_fd Input: socket nguồn.
 * @param message Output: cấu trúc caller cấp phát nhận header và payload.
 * @return PROTOCOL_OK nếu frame đầy đủ; PROTOCOL_DISCONNECT nếu peer đóng trước
 *         frame mới; PROTOCOL_ERROR nếu frame sai hoặc bị cắt giữa chừng.
 * @pre socket_fd hợp lệ và message khác NULL.
 * @ownership Caller sở hữu message; hàm không cấp phát hay giải phóng.
 * @thread_safety Caller cần serialize các lần đọc cùng socket.
 */
int recv_message(int socket_fd, struct message *message);

#endif

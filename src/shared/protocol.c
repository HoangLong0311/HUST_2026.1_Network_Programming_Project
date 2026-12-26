#include "protocol.h"

#include <errno.h>
#include <sys/socket.h>

/**
 * @function put_u32_be: Ghi số nguyên 32 bit theo thứ tự byte mạng.
 * @param destination: Vùng đệm nhận đúng 4 byte kết quả.
 * @param value: Giá trị cần mã hóa.
 * @return: Không có.
 */
static void put_u32_be(uint8_t *destination, uint32_t value)
{
    destination[0] = (uint8_t)(value >> 24);
    destination[1] = (uint8_t)(value >> 16);
    destination[2] = (uint8_t)(value >> 8);
    destination[3] = (uint8_t)value;
}

/**
 * @function get_u32_be: Đọc số nguyên 32 bit theo thứ tự byte mạng.
 * @param source: Vùng đệm chứa đúng 4 byte đã mã hóa.
 * @return: Giá trị 32 bit được giải mã.
 */
static uint32_t get_u32_be(const uint8_t *source)
{
    return ((uint32_t)source[0] << 24) |
           ((uint32_t)source[1] << 16) |
           ((uint32_t)source[2] << 8) |
           (uint32_t)source[3];
}

/**
 * @function send_all: Gửi đủ số byte yêu cầu qua socket.
 * @param socket_fd: Socket đích.
 * @param buffer: Dữ liệu cần gửi.
 * @param length: Số byte cần gửi.
 * @return: PROTOCOL_OK khi gửi đủ, mã lỗi giao thức nếu socket lỗi.
 */
int send_all(int socket_fd, const void *buffer, size_t length)
{
    const uint8_t *bytes = buffer;
    size_t sent = 0;

    /* TCP có thể chỉ nhận một phần dữ liệu, nên tiếp tục đến khi đủ frame. */
    while (sent < length) {
        ssize_t result = send(socket_fd, bytes + sent, length - sent, 0);

        if (result < 0) {
            /* EINTR là gián đoạn tạm thời; lỗi khác khiến frame không thể hoàn tất. */
            if (errno == EINTR) {
                /* System call bị ngắt chưa gửi thêm byte nên tiếp tục từ vị trí cũ. */
                continue;
            }
            return PROTOCOL_ERROR;
        }
        if (result == 0) {
            /* Socket không tiến triển khi gửi nên báo lỗi thay vì lặp vô hạn. */
            return PROTOCOL_ERROR;
        }
        sent += (size_t)result;
    }

    return PROTOCOL_OK;
}

/**
 * @function recv_exact: Đọc đủ số byte yêu cầu từ socket.
 * @param socket_fd: Socket nguồn.
 * @param buffer: Vùng đệm nhận dữ liệu.
 * @param length: Số byte cần đọc.
 * @return: PROTOCOL_OK khi đọc đủ, PROTOCOL_DISCONNECT nếu đóng kết nối sạch,
 *          PROTOCOL_ERROR nếu dữ liệu bị ngắt giữa chừng hoặc socket lỗi.
 */
int recv_exact(int socket_fd, void *buffer, size_t length)
{
    uint8_t *bytes = buffer;
    size_t received = 0;

    /* recv cũng có thể trả dữ liệu từng phần; giữ offset để ghép đủ trường cần đọc. */
    while (received < length) {
        ssize_t result = recv(socket_fd, bytes + received,
                              length - received, 0);

        if (result == 0) {
            /* EOF trước byte đầu là disconnect sạch; EOF giữa trường làm frame cụt. */
            return received == 0 ? PROTOCOL_DISCONNECT : PROTOCOL_ERROR;
        }
        if (result < 0) {
            /* Chỉ retry với signal; lỗi còn lại làm việc đọc chính xác thất bại. */
            if (errno == EINTR) {
                /* Thử đọc lại mà vẫn giữ nguyên phần dữ liệu đã nhận. */
                continue;
            }
            return PROTOCOL_ERROR;
        }
        received += (size_t)result;
    }

    return PROTOCOL_OK;
}

/**
 * @function encode_header: Kiểm tra và mã hóa header thành dãy byte giao thức.
 * @param header: Các trường header ở dạng cấu trúc.
 * @param encoded: Vùng đệm nhận header đã mã hóa.
 * @return: PROTOCOL_OK nếu header hợp lệ, PROTOCOL_ERROR nếu không hợp lệ.
 */
int encode_header(const struct message_header *header,
                  uint8_t encoded[PROTOCOL_HEADER_SIZE])
{
    /* Từ chối header sai trước khi ghi byte nào để không tạo frame không hợp lệ. */
    if (header == NULL || encoded == NULL ||
        header->magic != PROTOCOL_MAGIC ||
        header->version != PROTOCOL_VERSION ||
        header->payload_length > PROTOCOL_MAX_PAYLOAD ||
        header->reserved != 0) {
        return PROTOCOL_ERROR;
    }

    /* Mã hóa từng trường theo thứ tự byte mạng để hai kiến trúc đọc giống nhau. */
    encoded[0] = (uint8_t)(header->magic >> 8);
    encoded[1] = (uint8_t)header->magic;
    encoded[2] = header->version;
    encoded[3] = header->type;
    put_u32_be(encoded + 4, header->request_id);
    put_u32_be(encoded + 8, header->payload_length);
    put_u32_be(encoded + 12, header->reserved);
    return PROTOCOL_OK;
}

/**
 * @function decode_header: Giải mã header và kiểm tra giới hạn giao thức.
 * @param encoded: Dãy byte header nhận từ socket.
 * @param header: Nơi lưu các trường sau khi giải mã.
 * @return: PROTOCOL_OK nếu header hợp lệ, PROTOCOL_ERROR nếu sai định dạng.
 */
int decode_header(const uint8_t encoded[PROTOCOL_HEADER_SIZE],
                  struct message_header *header)
{
    /* Kiểm tra con trỏ trước khi giải mã để tránh ghi vào vùng đích không tồn tại. */
    if (encoded == NULL || header == NULL) {
        return PROTOCOL_ERROR;
    }

    /* Giải mã toàn bộ header trước, sau đó xác thực các trường điều khiển frame. */
    header->magic = (uint16_t)(((uint16_t)encoded[0] << 8) | encoded[1]);
    header->version = encoded[2];
    header->type = encoded[3];
    header->request_id = get_u32_be(encoded + 4);
    header->payload_length = get_u32_be(encoded + 8);
    header->reserved = get_u32_be(encoded + 12);

    if (header->magic != PROTOCOL_MAGIC ||
        header->version != PROTOCOL_VERSION ||
        header->payload_length > PROTOCOL_MAX_PAYLOAD ||
        header->reserved != 0) {
        return PROTOCOL_ERROR;
    }
    return PROTOCOL_OK;
}

/**
 * @function send_message: Gửi một frame gồm header và payload tùy chọn.
 * @param socket_fd: Socket đích.
 * @param header: Header mô tả loại và độ dài payload.
 * @param payload: Nội dung frame; có thể NULL khi payload rỗng.
 * @return: PROTOCOL_OK khi gửi trọn frame, PROTOCOL_ERROR nếu dữ liệu hoặc socket lỗi.
 */
int send_message(int socket_fd, const struct message_header *header,
                 const void *payload)
{
    uint8_t encoded[PROTOCOL_HEADER_SIZE];

    /* Header được xác thực cùng điều kiện payload để không gửi frame dở dang. */
    if (encode_header(header, encoded) != PROTOCOL_OK ||
        (header->payload_length > 0 && payload == NULL)) {
        return PROTOCOL_ERROR;
    }
    /* Gửi header trước để bên nhận biết độ dài payload theo giao thức. */
    if (send_all(socket_fd, encoded, sizeof(encoded)) != PROTOCOL_OK) {
        return PROTOCOL_ERROR;
    }
    if (header->payload_length > 0 &&
        send_all(socket_fd, payload, header->payload_length) != PROTOCOL_OK) {
        return PROTOCOL_ERROR;
    }
    return PROTOCOL_OK;
}

/**
 * @function recv_message: Đọc và xác thực một frame hoàn chỉnh từ socket.
 * @param socket_fd: Socket nguồn.
 * @param message: Nơi lưu header và payload nhận được.
 * @return: PROTOCOL_OK khi nhận đủ frame, PROTOCOL_DISCONNECT khi peer đóng
 *          trước frame mới, PROTOCOL_ERROR nếu frame bị lỗi hoặc thiếu dữ liệu.
 */
int recv_message(int socket_fd, struct message *message)
{
    uint8_t encoded[PROTOCOL_HEADER_SIZE];
    int result;

    /* Đọc header trước vì payload length quyết định số byte cần nhận tiếp. */
    if (message == NULL) {
        return PROTOCOL_ERROR;
    }
    result = recv_exact(socket_fd, encoded, sizeof(encoded));
    if (result != PROTOCOL_OK) {
        return result;
    }
    if (decode_header(encoded, &message->header) != PROTOCOL_OK) {
        return PROTOCOL_ERROR;
    }
    /* Payload rỗng không cần recv; payload có độ dài phải được nhận trọn vẹn. */
    if (message->header.payload_length > 0 &&
        recv_exact(socket_fd, message->payload,
                   message->header.payload_length) != PROTOCOL_OK) {
        return PROTOCOL_ERROR;
    }
    return PROTOCOL_OK;
}

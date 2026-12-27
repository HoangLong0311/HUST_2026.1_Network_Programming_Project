#include "client_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/**
 * @function send_request: Tạo header và gửi request theo Protocol V1.
 * @param socket_fd: Socket server.
 * @param type: Loại request.
 * @param request_id: Mã dùng ghép request với response.
 * @param payload: Nội dung request, có thể NULL nếu rỗng.
 * @param payload_length: Độ dài payload.
 * @return: PROTOCOL_OK nếu gửi được, PROTOCOL_ERROR nếu vượt giới hạn/socket lỗi.
 */
static int send_request(int socket_fd, uint8_t type, uint32_t request_id,
                        const void *payload, size_t payload_length)
{
    struct message_header header;

    /* Không tạo header có length vượt buffer mà giao thức cho phép. */
    if (payload_length > PROTOCOL_MAX_PAYLOAD) {
        return PROTOCOL_ERROR;
    }
    header.magic = PROTOCOL_MAGIC;
    header.version = PROTOCOL_VERSION;
    header.type = type;
    header.request_id = request_id;
    header.payload_length = (uint32_t)payload_length;
    header.reserved = 0;
    if (send_message(socket_fd, &header, payload) != PROTOCOL_OK) {
        logger_event(&client_logger, "ERROR", "send_message failed");
        return PROTOCOL_ERROR;
    }
    logger_message(&client_logger, "SEND", &header, payload);
    return PROTOCOL_OK;
}

/**
 * @function print_notification: Nhận diện và xử lý thông điệp server đẩy chủ động.
 * @param message: Frame vừa nhận.
 * @return: 1 nếu là notification đã xử lý, 0 nếu là response hoặc loại không hỗ trợ.
 */
static int print_notification(const struct message *message)
{
    /* request_id bằng 0 dành riêng cho thông điệp server đẩy không đồng bộ. */
    if (message->header.request_id != 0U) return 0;
    update_countdown_from_message(message);
    switch (message->header.type) {
    case MSG_BID_UPDATE:
    case MSG_TIME_UPDATE:
    case MSG_TIME_WARNING:
    case MSG_AUCTION_RESULT:
        break;
    default: return 0;
    }
    client_print_payload(message);
    fflush(stdout);
    return 1;
}

/**
 * @function receive_response_copy: Bỏ qua notification rồi xác thực response theo ID/type.
 * @param socket_fd: Socket server.
 * @param request_id: ID cần khớp trong response.
 * @param expected_type: Loại response được chấp nhận.
 * @param label: Nhãn hiển thị trước payload, có thể NULL.
 * @param payload: Nơi sao chép payload tùy chọn.
 * @param payload_capacity: Dung lượng vùng đích; cần dư chỗ cho NUL.
 * @return: 0 khi response hợp lệ, 1 khi server từ chối, -1 khi I/O/định dạng lỗi.
 */
static int receive_response_copy(int socket_fd, uint32_t request_id,
                                 uint8_t expected_type, const char *label,
                                 char *payload, size_t payload_capacity)
{
    struct message response;

    /* Push có thể xen giữa response; xử lý push rồi tiếp tục chờ đúng response. */
    do {
        if (recv_message(socket_fd, &response) != PROTOCOL_OK) {
            logger_event(&client_logger, "ERROR", "receive frame failed");
            fprintf(stderr, "Khong the nhan phan hoi tu server.\n");
            return -1;
        }
        logger_message(&client_logger, "RECV", &response.header, response.payload);
    } while (print_notification(&response));
    /* ID và type cùng phải khớp để không nhận nhầm phản hồi của thao tác khác. */
    if (response.header.request_id != request_id) {
        fprintf(stderr, "request_id phan hoi khong khop.\n");
        return -1;
    }
    if (response.header.type == MSG_ERROR) {
        printf("Loi tu server: ");
        client_print_payload(&response);
        return 1;
    }
    if (response.header.type != expected_type) {
        fprintf(stderr, "Loai phan hoi khong hop le: 0x%02x\n",
                response.header.type);
        return -1;
    }
    update_countdown_from_message(&response);

    /* Chỉ copy khi caller yêu cầu và vùng đích chừa byte kết thúc chuỗi. */
    if (payload != NULL) {
        if (payload_capacity == 0U ||
            response.header.payload_length >= payload_capacity) {
            fprintf(stderr, "Payload phan hoi qua dai.\n");
            return -1;
        }
        memcpy(payload, response.payload, response.header.payload_length);
        payload[response.header.payload_length] = '\0';
    }

    if (label != NULL && label[0] != '\0') {
        printf("%s: ", label);
    }
    client_print_payload(&response);
    if ((expected_type == MSG_JOIN_RESULT ||
         expected_type == MSG_LEAVE_RESULT ||
         expected_type == MSG_BID_RESULT) &&
        response.header.payload_length >= 4U &&
        strncmp((const char *)response.payload, "FAIL", 4U) == 0) {
        return 1;
    }
    return 0;
}

/**
 * @function receive_response: Nhận response đúng ID/type mà không sao chép payload.
 * @param socket_fd: Socket server.
 * @param request_id: ID request cần khớp.
 * @param expected_type: Loại response mong đợi.
 * @param label: Nhãn hiển thị, có thể NULL.
 * @return: 0 nếu thành công, 1 nếu server báo thất bại, -1 nếu lỗi giao tiếp.
 */
int receive_response(int socket_fd, uint32_t request_id,
                            uint8_t expected_type, const char *label)
{
    return receive_response_copy(socket_fd, request_id, expected_type, label,
                                 NULL, 0U);
}

/**
 * @function exchange_request: Gửi một request rồi đợi response tương ứng.
 * @param socket_fd: Socket server.
 * @param type: Loại request cần gửi.
 * @param request_id: ID tương quan.
 * @param payload: Payload request, có thể NULL khi rỗng.
 * @param payload_length: Số byte payload.
 * @param expected_type: Loại response cần nhận.
 * @param label: Nhãn hiển thị kết quả.
 * @return: 0 nếu thành công, 1 nếu server từ chối, -1 nếu gửi/nhận lỗi.
 */
int exchange_request(int socket_fd, uint8_t type, uint32_t request_id,
                            const void *payload, size_t payload_length,
                            uint8_t expected_type, const char *label)
{
    /* Helper giữ cùng quy tắc: khi gửi lỗi không chờ response không thể đến. */
    if (send_request(socket_fd, type, request_id, payload, payload_length) !=
        PROTOCOL_OK) {
        fprintf(stderr, "Khong the gui yeu cau den server.\n");
        return -1;
    }
    return receive_response(socket_fd, request_id, expected_type, label);
}

/**
 * @function exchange_request_copy: Trao đổi request/response và lưu payload phản hồi.
 * @param socket_fd: Socket server.
 * @param type: Loại request.
 * @param request_id: ID tương quan.
 * @param payload: Payload request, có thể NULL khi rỗng.
 * @param payload_length: Số byte payload request.
 * @param expected_type: Loại response mong đợi.
 * @param label: Nhãn hiển thị kết quả.
 * @param response: Vùng đệm nhận payload response.
 * @param response_capacity: Dung lượng vùng đệm bao gồm byte NUL.
 * @return: 0 nếu thành công, 1 nếu server từ chối, -1 nếu lỗi giao tiếp/định dạng.
 */
int exchange_request_copy(int socket_fd, uint8_t type,
                                 uint32_t request_id,
                                 const void *payload, size_t payload_length,
                                 uint8_t expected_type, const char *label,
                                 char *response, size_t response_capacity)
{
    if (send_request(socket_fd, type, request_id, payload, payload_length) !=
        PROTOCOL_OK) {
        fprintf(stderr, "Khong the gui yeu cau den server.\n");
        return -1;
    }
    return receive_response_copy(socket_fd, request_id, expected_type, label,
                                 response, response_capacity);
}

/**
 * @function request_auction_state: Yêu cầu server gửi trạng thái đấu giá của phòng.
 * @param socket_fd: Socket server.
 * @param request_id: ID tương quan.
 * @param room_id: Mã phòng cần truy vấn.
 * @return: Kết quả của exchange_request.
 */
int request_auction_state(int socket_fd, uint32_t request_id,
                                 const char *room_id)
{
    return exchange_request(socket_fd, MSG_GET_AUCTION_STATE, request_id,
                            room_id, strlen(room_id), MSG_AUCTION_STATE,
                            "TRANG THAI PHIEN");
}

/**
 * @function synchronize_session: Khôi phục phòng và trạng thái đấu giá sau kết nối.
 * @param socket_fd: Socket server đã xác thực.
 * @param request_id: Bộ đếm ID request, được tăng trước mỗi truy vấn.
 * @param current_room_id: Nơi lưu phòng hiện tại do server xác nhận.
 * @return: 0 nếu đồng bộ xong, 1 nếu server từ chối, -1 nếu phản hồi sai/lỗi I/O.
 */
int synchronize_session(int socket_fd, uint32_t *request_id,
                               char current_room_id[ROOM_ID_CAPACITY])
{
    char response[ROOM_ID_CAPACITY + 3U];
    const char *room_id;
    int result;

    (*request_id)++;
    result = exchange_request_copy(socket_fd, MSG_GET_SESSION_STATE,
                                   *request_id, NULL, 0U,
                                   MSG_SESSION_STATE, "TRANG THAI PHIEN",
                                   response, sizeof(response));
    if (result != 0) {
        return result;
    }
    /* Server là nguồn xác thực membership; client chỉ lưu room ID sau prefix OK. */
    if (strncmp(response, "OK|", 3U) != 0) {
        fprintf(stderr, "SESSION_STATE khong hop le.\n");
        return -1;
    }
    room_id = response + 3U;
    if (!is_safe_text(room_id, ROOM_ID_CAPACITY, 0)) {
        fprintf(stderr, "Room ID trong SESSION_STATE khong hop le.\n");
        return -1;
    }
    (void)snprintf(current_room_id, ROOM_ID_CAPACITY, "%s", room_id);
    /* Phiên không thuộc phòng thì không cần tải room/auction state tiếp. */
    if (strcmp(current_room_id, NO_ROOM) == 0) {
        return 0;
    }

    (*request_id)++;
    result = exchange_request(socket_fd, MSG_GET_ROOM_STATE, *request_id,
                              current_room_id, strlen(current_room_id),
                              MSG_ROOM_STATE, "THONG TIN VAT PHAM");
    if (result != 0) {
        return result;
    }
    (*request_id)++;
    return request_auction_state(socket_fd, *request_id, current_room_id);
}

/**
 * @function trim_line_ending: Bỏ ký tự xuống dòng khỏi cuối input.
 * @param text: Dòng ký tự cần cắt tại CR/LF đầu tiên.
 * @return: Không có.
 */
static void trim_line_ending(char *text)
{
    text[strcspn(text, "\r\n")] = '\0';
}

/**
 * @function read_live_line: Chờ input terminal đồng thời nhận notification từ server.
 * @param socket_fd: Socket server cần poll song song với stdin.
 * @param text: Vùng đệm nhận một dòng nhập.
 * @param capacity: Dung lượng vùng đệm.
 * @return: 1 khi có dòng (hoặc dòng quá dài), 0 khi EOF, -1 khi socket/poll lỗi.
 */
int read_live_line(int socket_fd, char *text, size_t capacity)
{
    struct pollfd descriptors[2];
    descriptors[0].fd = STDIN_FILENO;
    descriptors[0].events = POLLIN;
    descriptors[1].fd = socket_fd;
    descriptors[1].events = POLLIN;

    /* Poll đồng thời stdin và socket để push timer không bị chặn lúc chờ nhập. */
    for (;;) {
        int ready = poll(descriptors, 2, 1000);
        size_t length;

        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (ready == 0) {
            print_countdown_if_changed();
            continue;
        }
        /* Ưu tiên đọc push để cập nhật UI ngay cả khi người dùng chưa nhập xong. */
        if (descriptors[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            struct message push;
            if (recv_message(socket_fd, &push) != PROTOCOL_OK) {
                return -1;
            }
            logger_message(&client_logger, "RECV",
                           &push.header, push.payload);
            if (!print_notification(&push)) {
                fprintf(stderr, "Nhan duoc message khong mong doi.\n");
                return -1;
            }
            descriptors[1].revents = 0;
        }
        /* Chỉ trả dòng khi stdin sẵn sàng; input quá dài bị xả để đồng bộ dòng sau. */
        if (descriptors[0].revents & (POLLIN | POLLHUP)) {
            if (fgets(text, (int)capacity, stdin) == NULL) {
                return 0;
            }
            length = strlen(text);
            if (length == capacity - 1U &&
                (length == 0U || text[length - 1U] != '\n')) {
                int character;
                while ((character = getchar()) != '\n' &&
                       character != EOF) {
                }
                printf("Input qua dai.\n");
                text[0] = '\0';
                return 1;
            }
            trim_line_ending(text);
            return 1;
        }
    }
}


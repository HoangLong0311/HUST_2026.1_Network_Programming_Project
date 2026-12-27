#include "server_internal.h"
#include "auction.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/**
 * @function monotonic_ms: Lấy thời gian đơn điệu và đổi sang mili giây.
 * @param value: Nơi nhận số mili giây kể từ mốc đơn điệu.
 * @return: 0 nếu đọc được thời gian, -1 nếu tham số hoặc clock lỗi/tràn số.
 */
int monotonic_ms(uint64_t *value)
{
    struct timespec current;

    /* Đồng hồ đơn điệu không lùi khi giờ hệ thống đổi, phù hợp tính deadline. */
    if (value == NULL || clock_gettime(CLOCK_MONOTONIC, &current) != 0 ||
        current.tv_sec < 0 ||
        (uint64_t)current.tv_sec > (UINT64_MAX - 999U) / 1000U) {
        return -1;
    }
    *value = (uint64_t)current.tv_sec * 1000U +
             (uint64_t)current.tv_nsec / 1000000U;
    return 0;
}

/**
 * @function send_payload: Xếp một frame vào hàng đợi ghi của client.
 * @param socket_fd: Socket client đích.
 * @param type: Loại thông điệp giao thức.
 * @param request_id: Mã tương quan yêu cầu, 0 cho sự kiện đẩy.
 * @param payload: Nội dung thông điệp.
 * @param payload_length: Độ dài payload tính bằng byte.
 * @return: PROTOCOL_OK nếu đã xếp hàng, PROTOCOL_ERROR nếu vượt giới hạn hoặc lỗi.
 */
int send_payload(int socket_fd, uint8_t type, uint32_t request_id,
                        const void *payload, size_t payload_length)
{
    struct message_header header;
    struct client_connection *client = NULL;
    uint8_t encoded[PROTOCOL_HEADER_SIZE];
    size_t index;
    size_t pending;

    /* Giới hạn trước khi ép kiểu và tính kích thước frame/hàng đợi. */
    if (payload_length > PROTOCOL_MAX_PAYLOAD) {
        return PROTOCOL_ERROR;
    }
    header.magic = PROTOCOL_MAGIC;
    header.version = PROTOCOL_VERSION;
    header.type = type;
    header.request_id = request_id;
    header.payload_length = (uint32_t)payload_length;
    header.reserved = 0;
    if (encode_header(&header, encoded) != PROTOCOL_OK ||
        (payload_length != 0U && payload == NULL)) {
        return PROTOCOL_ERROR;
    }
    /* Tìm đúng hàng đợi theo socket để không gửi trực tiếp trong vòng poll. */
    for (index = 0; index < *active_client_count; index++) {
        if (active_clients[index].socket_fd == socket_fd) {
            client = &active_clients[index];
            break;
        }
    }
    if (client == NULL || client->output_failed) {
        return PROTOCOL_ERROR;
    }
    pending = client->output_length - client->output_offset;
    /* Không ghi đè dữ liệu đang chờ; queue đầy sẽ đánh dấu kết nối cần đóng. */
    if (PROTOCOL_HEADER_SIZE + payload_length > sizeof(client->output) - pending) {
        client->output_failed = 1;
        logger_event(&server_logger, "WARN", "client output queue full");
        return PROTOCOL_ERROR;
    }
    /* Ghi mốc bắt đầu chờ socket ghi khi hàng đợi chuyển từ rỗng sang có dữ liệu. */
    if (pending == 0U && monotonic_ms(&client->output_progress_ms) != 0) {
        client->output_failed = 1;
        return PROTOCOL_ERROR;
    }
    if (client->output_offset != 0U) {
        /* Bỏ phần byte đã gửi trước khi nối thêm frame mới còn nguyên vẹn. */
        memmove(client->output, client->output + client->output_offset, pending);
        client->output_offset = 0;
        client->output_length = pending;
    }
    memcpy(client->output + client->output_length, encoded, sizeof(encoded));
    client->output_length += sizeof(encoded);
    if (payload_length != 0U) {
        memcpy(client->output + client->output_length, payload, payload_length);
        client->output_length += payload_length;
    }
    logger_message(&server_logger, "SEND", &header, payload);
    return PROTOCOL_OK;
}

/**
 * @function send_text: Gửi chuỗi văn bản qua hàng đợi payload của client.
 * @param socket_fd: Socket client đích.
 * @param type: Loại thông điệp.
 * @param request_id: Mã tương quan yêu cầu.
 * @param text: Chuỗi payload kết thúc bằng NUL.
 * @return: Kết quả xếp frame do send_payload trả về.
 */
int send_text(int socket_fd, uint8_t type, uint32_t request_id,
                     const char *text)
{
    return send_payload(socket_fd, type, request_id, text, strlen(text));
}

/**
 * @function send_error: Gửi mã lỗi chuẩn của giao thức cho client.
 * @param socket_fd: Socket client đích.
 * @param request_id: Mã tương quan yêu cầu bị lỗi.
 * @param code: Mã lỗi dạng văn bản.
 * @return: Kết quả xếp thông điệp lỗi vào hàng đợi.
 */
int send_error(int socket_fd, uint32_t request_id, const char *code)
{
    return send_text(socket_fd, MSG_ERROR, request_id, code);
}

/**
 * @function send_join_failure: Ghi nhận và trả về lý do yêu cầu tham gia thất bại.
 * @param socket_fd: Socket client yêu cầu tham gia.
 * @param request_id: Mã tương quan yêu cầu.
 * @param participant: Người tham gia liên quan, có thể NULL.
 * @param room_id: Mã phòng được yêu cầu, có thể NULL.
 * @param reason: Mã nguyên nhân thất bại.
 * @return: Kết quả gửi thông điệp MSG_JOIN_RESULT.
 */
static int send_join_failure(int socket_fd, uint32_t request_id,
                             const struct participant *participant,
                             const char *room_id, const char *reason)
{
    char payload[128];
    char event[160];
    int written;

    written = snprintf(payload, sizeof(payload), "FAIL|%s", reason);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    if (participant == NULL) {
        (void)snprintf(event, sizeof(event),
                       "[JOIN FAILED] UNKNOWN %s %s",
                       reason, room_id == NULL ? "-" : room_id);
    } else {
        (void)snprintf(event, sizeof(event),
                        "[JOIN FAILED] %s %s %s",
                        participant->id, reason,
                        room_id == NULL ? "-" : room_id);
    }
    logger_event(&server_logger, "INFO", event);
    return send_text(socket_fd, MSG_JOIN_RESULT, request_id, payload);
}

/**
 * @function payload_to_text: Xác thực payload văn bản rồi chép vào chuỗi NUL.
 * @param message: Frame chứa payload cần đọc.
 * @param destination: Vùng đệm đích.
 * @param destination_capacity: Dung lượng vùng đệm đích.
 * @param allow_empty: Cho phép payload rỗng nếu khác 0.
 * @param allow_pipe: Cho phép dấu phân cách '|' nếu khác 0.
 * @return: 0 nếu payload hợp lệ và đã chép, -1 nếu dữ liệu không hợp lệ.
 */
int payload_to_text(const struct message *message, char *destination,
                           size_t destination_capacity, int allow_empty,
                           int allow_pipe)
{
    uint32_t index;

    /* Xác thực độ dài và policy ký tự trước khi thêm NUL vào buffer đích. */
    if (message == NULL || destination == NULL || destination_capacity == 0 ||
        message->header.payload_length >= destination_capacity ||
        (!allow_empty && message->header.payload_length == 0)) {
        return -1;
    }

    /* Chuỗi protocol chỉ nhận ký tự in được; dấu '|' tùy caller có thể bị cấm. */
    for (index = 0; index < message->header.payload_length; index++) {
        uint8_t byte = message->payload[index];

        if (byte < 0x20U || byte > 0x7eU ||
            (!allow_pipe && byte == (uint8_t)'|')) {
            return -1;
        }
    }

    memcpy(destination, message->payload, message->header.payload_length);
    destination[message->header.payload_length] = '\0';
    return 0;
}

/**
 * @function parse_reconnect: Tách mã người tham gia và token từ payload reconnect.
 * @param message: Frame yêu cầu reconnect.
 * @param participant_id: Nơi nhận mã phiên.
 * @param token: Nơi nhận token xác thực.
 * @return: 0 nếu payload có đúng hai trường hợp lệ, -1 nếu sai cấu trúc.
 */
static int parse_reconnect(const struct message *message,
                           char participant_id[PARTICIPANT_ID_CAPACITY],
                           char token[SESSION_TOKEN_CAPACITY])
{
    char value[PARTICIPANT_ID_CAPACITY + SESSION_TOKEN_CAPACITY];
    char *separator;
    size_t participant_id_length;
    size_t token_length;

    /* Reconnect cần đúng cặp ID/token; payload được phép chứa một dấu phân cách. */
    if (payload_to_text(message, value, sizeof(value), 0, 1) != 0) {
        return -1;
    }
    separator = strchr(value, '|');
    /* Từ chối thiếu trường, trường rỗng hoặc dấu phân cách thừa trước khi copy. */
    if (separator == NULL || separator == value || separator[1] == '\0' ||
        strchr(separator + 1, '|') != NULL) {
        return -1;
    }

    /* Chỉ một dấu phân cách giúp tách rõ mã thành viên và token phiên. */
    *separator = '\0';
    participant_id_length = strlen(value);
    token_length = strlen(separator + 1);
    if (participant_id_length >= PARTICIPANT_ID_CAPACITY ||
        token_length >= SESSION_TOKEN_CAPACITY) {
        return -1;
    }
    memcpy(participant_id, value, participant_id_length + 1U);
    memcpy(token, separator + 1, token_length + 1U);
    return 0;
}

/**
 * @function send_participant_result: Trả mã phiên và token sau khi xác thực.
 * @param socket_fd: Socket client đích.
 * @param type: Loại kết quả connect hoặc reconnect.
 * @param request_id: Mã tương quan yêu cầu.
 * @param participant: Phiên người tham gia đã được cấp/xác thực.
 * @return: Kết quả xếp thông điệp phản hồi.
 */
static int send_participant_result(int socket_fd, uint8_t type,
                                   uint32_t request_id,
                                   const struct participant *participant)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    int written = snprintf(payload, sizeof(payload), "OK|%s|%s",
                           participant->id, participant->token);

    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_text(socket_fd, type, request_id, payload);
}

/**
 * @function send_room_list: Tuần tự hóa danh sách vật phẩm và gửi cho client.
 * @param socket_fd: Socket client đích.
 * @param request_id: Mã tương quan yêu cầu.
 * @param state: Trạng thái chứa danh sách phòng.
 * @return: PROTOCOL_OK khi payload được xếp hàng, PROTOCOL_ERROR nếu quá dài/lỗi.
 */
int send_room_list(int socket_fd, uint32_t request_id,
                          const struct auction_state *state)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    size_t used = 0;
    size_t index;

    /* Gói danh sách tuần tự theo thứ tự state, dừng nếu payload không vừa. */
    for (index = 0; index < state->room_count; index++) {
        const struct auction_room *room = auction_room_at(state, index);
        int written;

        if (room == NULL) {
            return PROTOCOL_ERROR;
        }
        written = snprintf(payload + used, sizeof(payload) - used, "%s|%s\n",
                           room->id, room->name);
        if (written < 0 || (size_t)written >= sizeof(payload) - used) {
            return PROTOCOL_ERROR;
        }
        used += (size_t)written;
    }

    return send_payload(socket_fd, MSG_ROOM_LIST, request_id, payload, used);
}

/**
 * @function send_room_state: Mã hóa trạng thái phòng, thành viên và số lượng.
 * @param socket_fd: Socket client đích.
 * @param request_id: Mã tương quan yêu cầu.
 * @param room: Phòng cần gửi trạng thái.
 * @return: Kết quả xếp payload trạng thái vào hàng đợi.
 */
int send_room_state(int socket_fd, uint32_t request_id,
                           const struct auction_room *room)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    size_t used;
    size_t index;
    int written;

    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    written = snprintf(payload, sizeof(payload), "%s|%s|%s|",
                       room->id, room->name,
                       room->ended ? "ENDED" : "OPEN");
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    used = (size_t)written;
    /* Thành viên được nối thành một trường danh sách có dấu phẩy nội bộ. */
    for (index = 0; index < room->participant_count; index++) {
        written = snprintf(payload + used, sizeof(payload) - used,
                           "%s%s", index == 0U ? "" : ",",
                           room->participant_ids[index]);
        if (written < 0 || (size_t)written >= sizeof(payload) - used) {
            return PROTOCOL_ERROR;
        }
        used += (size_t)written;
    }
    written = snprintf(payload + used, sizeof(payload) - used,
                       "|%zu", room->participant_count);
    if (written < 0 || (size_t)written >= sizeof(payload) - used) {
        return PROTOCOL_ERROR;
    }
    used += (size_t)written;
    return send_payload(socket_fd, MSG_ROOM_STATE, request_id, payload, used);
}

/**
 * @function send_session_state: Gửi mã phòng hiện tại của phiên đã kết nối.
 * @param socket_fd: Socket client đích.
 * @param request_id: Mã tương quan yêu cầu.
 * @param participant: Phiên cần truy vấn, NULL nếu chưa xác thực.
 * @return: Kết quả gửi trạng thái phiên hoặc lỗi NOT_CONNECTED.
 */
int send_session_state(int socket_fd, uint32_t request_id,
                              const struct participant *participant)
{
    char payload[ROOM_ID_CAPACITY + 3U];
    int written;

    if (participant == NULL) {
        return send_error(socket_fd, request_id, "NOT_CONNECTED");
    }
    written = snprintf(payload, sizeof(payload), "OK|%s",
                       participant->current_room_id);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_payload(socket_fd, MSG_SESSION_STATE, request_id,
                        payload, (size_t)written);
}

/**
 * @function auction_status_text: Ánh xạ trạng thái nội bộ sang trường giao thức.
 * @param room: Phòng cần đọc trạng thái.
 * @return: Chuỗi ENDED, RUNNING hoặc WAITING tĩnh.
 */
static const char *auction_status_text(const struct auction_room *room)
{
    if (room->auction_status == AUCTION_ENDED || room->ended) {
        return "ENDED";
    }
    if (room->auction_status == AUCTION_RUNNING && room->timer_active) {
        return "RUNNING";
    }
    return "WAITING";
}

/**
 * @function send_auction_state: Gửi giá, người dẫn đầu và timer hiện hành.
 * @param socket_fd: Socket client đích.
 * @param request_id: Mã tương quan yêu cầu.
 * @param room: Phòng đấu giá cần gửi.
 * @param now: Thời điểm đơn điệu hiện tại dùng tính thời gian còn lại.
 * @return: Kết quả xếp trạng thái đấu giá vào hàng đợi.
 */
int send_auction_state(int socket_fd, uint32_t request_id,
                              const struct auction_room *room,
                              uint64_t now)
{
    char payload[256];
    const char *leader;
    uint64_t remaining;
    int written;

    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    /* Trạng thái gửi là snapshot nhất quán gồm giá, leader, timer và cấu hình. */
    leader = room->has_bid ? room->highest_bidder_id : NO_ROOM;
    remaining = room->timer_active
                    ? auction_room_remaining_ms(room, now)
                    : 0U;
    written = snprintf(payload, sizeof(payload),
                       "%s|%s|%s|%" PRId64 "|%s|%" PRIu64
                       "|%" PRId64 "|%" PRId64 "|%zu",
                       room->id, room->auction_id,
                       auction_status_text(room), room->current_price,
                       leader, remaining, room->starting_price,
                       room->min_increment, room->bid_count);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_payload(socket_fd, MSG_AUCTION_STATE, request_id,
                        payload, (size_t)written);
}

/**
 * @function handle_connect: Xác thực payload tên và tạo phiên mới cho socket.
 * @param socket_fd: Socket client đang yêu cầu kết nối.
 * @param message: Frame yêu cầu chứa tên hiển thị.
 * @param state: Trạng thái quản lý các phiên.
 * @param current_participant: Con trỏ phiên gắn với socket, được cập nhật khi thành công.
 * @return: Kết quả gửi phản hồi thành công hoặc mã lỗi cho client.
 */
int handle_connect(int socket_fd, const struct message *message,
                          struct auction_state *state,
                          struct participant **current_participant)
{
    char name[PARTICIPANT_NAME_CAPACITY];
    struct participant *participant;
    enum state_result result;

    /* Một socket chỉ được gắn một participant; không cấp phiên thứ hai. */
    if (*current_participant != NULL) {
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    }
    if (payload_to_text(message, name, sizeof(name), 1, 0) != 0) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_PARTICIPANT_NAME");
    }

    result = participant_connect(state, name, &participant);
    if (result == STATE_CAPACITY_REACHED) {
        return send_error(socket_fd, message->header.request_id,
                          "PARTICIPANT_LIMIT_REACHED");
    }
    if (result == STATE_INTERNAL_ERROR) {
        return send_error(socket_fd, message->header.request_id,
                          "INTERNAL_ERROR");
    }
    if (result != STATE_OK) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_PARTICIPANT_NAME");
    }

    *current_participant = participant;
    return send_participant_result(socket_fd, MSG_CONNECT_RESULT,
                                   message->header.request_id, participant);
}

/**
 * @function handle_reconnect: Xác thực token và gắn lại phiên vào socket mới.
 * @param socket_fd: Socket mới yêu cầu khôi phục.
 * @param message: Frame chứa mã phiên và token.
 * @param state: Trạng thái quản lý các phiên.
 * @param current_participant: Con trỏ phiên của socket, cập nhật khi thành công.
 * @param clients: Danh sách kết nối để ngắt socket cũ khi token hợp lệ.
 * @param client_count: Số kết nối đang được quản lý.
 * @return: Kết quả gửi phản hồi reconnect hoặc mã lỗi.
 */
int handle_reconnect(int socket_fd, const struct message *message,
                            struct auction_state *state,
                            struct participant **current_participant,
                            struct client_connection *clients,
                            size_t client_count)
{
    char participant_id[PARTICIPANT_ID_CAPACITY];
    char token[SESSION_TOKEN_CAPACITY];
    struct participant *participant;
    enum state_result result;

    /* Chỉ socket chưa xác thực mới được thử khôi phục bằng token. */
    if (*current_participant != NULL) {
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    }
    if (parse_reconnect(message, participant_id, token) != 0) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    }

    /* State kiểm tra ID/token; nếu socket cũ còn treo thì takeover dọn liên kết cũ. */
    result = participant_reconnect(state, participant_id, token, &participant);
    if (result == STATE_ALREADY_CONNECTED && participant != NULL) {
        size_t index;
        char event[160];

        /* Token hợp lệ được phép thay socket cũ còn treo; gỡ liên kết trước để
           lần đóng socket cũ sau đó không đánh dấu phiên mới là mất kết nối. */
        for (index = 0; index < client_count; index++) {
            if (clients[index].socket_fd != socket_fd &&
                clients[index].participant == participant) {
                clients[index].participant = NULL;
                clients[index].output_failed = 1;
            }
        }
        participant_disconnect(participant);
        result = participant_reconnect(state, participant_id, token,
                                       &participant);
        (void)snprintf(event, sizeof(event),
                       "[RECONNECT TAKEOVER] %s replaced previous socket",
                       participant_id);
        logger_event(&server_logger, "INFO", event);
    }
    /* Chỉ khi token hợp lệ mới gắn participant vào socket mới và gửi credential lại. */
    switch (result) {
    case STATE_OK:
        *current_participant = participant;
        return send_participant_result(socket_fd, MSG_RECONNECT_RESULT,
                                       message->header.request_id, participant);
    case STATE_NOT_FOUND:
    case STATE_TOKEN_MISMATCH:
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    case STATE_ALREADY_CONNECTED:
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    case STATE_INTERNAL_ERROR:
        return send_error(socket_fd, message->header.request_id,
                          "INTERNAL_ERROR");
    default:
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    }
}

/**
 * @function handle_join_room: Kiểm tra thành viên và xử lý tham gia phòng.
 * @param socket_fd: Socket client gửi yêu cầu.
 * @param message: Frame chứa mã phòng.
 * @param state: Trạng thái các phòng đấu giá.
 * @param current_participant: Phiên gắn với socket.
 * @return: Kết quả gửi trạng thái tham gia/phòng hoặc mã lỗi giao thức.
 */
int handle_join_room(int socket_fd, const struct message *message,
                            struct auction_state *state,
                            struct participant *current_participant)
{
    char room_id[ROOM_ID_CAPACITY];
    struct auction_room *room;
    enum state_result result;

    if (current_participant == NULL) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }
    if (payload_to_text(message, room_id, sizeof(room_id), 0, 0) != 0 ||
        strlen(room_id) < 4U) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }

    /* State layer giữ invariant membership; handler chỉ ánh xạ lỗi sang protocol. */
    result = auction_room_join(state, current_participant, room_id);
    switch (result) {
    case STATE_NOT_FOUND:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_NOT_FOUND");
    case STATE_ALREADY_CONNECTED:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ALREADY_IN_ROOM");
    case STATE_ROOM_ENDED:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_ENDED");
    case STATE_ROOM_FULL:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_FULL");
    case STATE_INVALID_ARGUMENT:
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    case STATE_INTERNAL_ERROR:
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    default:
        break;
    }

    /* Không phát trạng thái phòng nếu thao tác join chưa commit thành công. */
    if (result != STATE_OK) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }
    room = auction_room_find(state, room_id);
    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    {
        char joined_payload[ROOM_ID_CAPACITY + 3U];
        int written = snprintf(joined_payload, sizeof(joined_payload),
                               "OK|%s", room_id);
        if (written < 0 || (size_t)written >= sizeof(joined_payload)) {
            return PROTOCOL_ERROR;
        }
        if (send_text(socket_fd, MSG_JOIN_RESULT, message->header.request_id,
                      joined_payload) != PROTOCOL_OK) {
            return PROTOCOL_ERROR;
        }
    }
    {
        char event[128];
        (void)snprintf(event, sizeof(event), "[JOIN] %s joined %s",
                       current_participant->id, room_id);
        logger_event(&server_logger, "INFO", event);
    }
    return send_room_state(socket_fd, message->header.request_id, room);
}

/**
 * @function handle_leave_room: Kiểm tra tư cách và xử lý rời phòng hiện tại.
 * @param socket_fd: Socket client gửi yêu cầu.
 * @param message: Frame chứa mã phòng cần rời.
 * @param state: Trạng thái các phòng đấu giá.
 * @param current_participant: Phiên gắn với socket.
 * @return: Kết quả gửi xác nhận và trạng thái phòng hoặc mã lỗi giao thức.
 */
int handle_leave_room(int socket_fd, const struct message *message,
                             struct auction_state *state,
                             struct participant *current_participant)
{
    char room_id[ROOM_ID_CAPACITY];
    enum state_result result;

    if (current_participant == NULL) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }
    if (payload_to_text(message, room_id, sizeof(room_id), 0, 0) != 0 ||
        strlen(room_id) < 4U) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }

    /* State layer xác nhận phòng hiện tại và gỡ membership một cách nhất quán. */
    result = auction_room_leave(state, current_participant, room_id);
    switch (result) {
    case STATE_NOT_IN_ROOM:
        {
            char event[128];
            (void)snprintf(event, sizeof(event),
                           "[LEAVE FAILED] %s NOT_IN_ROOM",
                           current_participant->id);
            logger_event(&server_logger, "INFO", event);
            return send_text(socket_fd, MSG_LEAVE_RESULT,
                             message->header.request_id,
                             "FAIL|NOT_IN_ROOM");
        }
    case STATE_ROOM_MISMATCH:
        {
            char event[128];
            (void)snprintf(event, sizeof(event),
                           "[LEAVE FAILED] %s ROOM_MISMATCH %s",
                           current_participant->id, room_id);
            logger_event(&server_logger, "INFO", event);
            return send_text(socket_fd, MSG_LEAVE_RESULT,
                             message->header.request_id,
                             "FAIL|ROOM_MISMATCH");
        }
    case STATE_INVALID_ARGUMENT:
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    case STATE_INTERNAL_ERROR:
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    default:
        break;
    }
    /* Chỉ xác nhận rời phòng sau khi state layer đã cập nhật xong. */
    if (result != STATE_OK) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }

    {
        char left_payload[ROOM_ID_CAPACITY + 3U];
        const struct auction_room *room;
        int written = snprintf(left_payload, sizeof(left_payload),
                               "OK|%s", room_id);
        if (written < 0 || (size_t)written >= sizeof(left_payload)) {
            return PROTOCOL_ERROR;
        }
        if (send_text(socket_fd, MSG_LEAVE_RESULT, message->header.request_id,
                      left_payload) != PROTOCOL_OK) {
            return PROTOCOL_ERROR;
        }
        {
            char event[128];
            (void)snprintf(event, sizeof(event), "[LEAVE] %s left %s",
                           current_participant->id, room_id);
            logger_event(&server_logger, "INFO", event);
        }
        room = auction_room_find_const(state, room_id);
        if (room != NULL) {
            return send_room_state(socket_fd, message->header.request_id, room);
        }
    }
    return PROTOCOL_OK;
}


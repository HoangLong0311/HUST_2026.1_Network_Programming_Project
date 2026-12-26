#include "server_internal.h"
#include "auction.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/**
 * @function participant_in_room: Kiểm tra mã phiên có trong danh sách thành viên.
 * @param room: Phòng cần tra cứu.
 * @param participant_id: Mã người tham gia.
 * @return: 1 nếu là thành viên của phòng, ngược lại 0.
 */
int participant_in_room(const struct auction_room *room,
                               const char *participant_id)
{
    size_t index;

    if (room == NULL || participant_id == NULL) {
        return 0;
    }
    /* Danh sách membership là nguồn xác thực cuối cùng cho quyền trong phòng. */
    for (index = 0; index < room->participant_count; index++) {
        if (strcmp(room->participant_ids[index], participant_id) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * @function broadcast_room_event: Gửi sự kiện đến client đang thuộc phòng.
 * @param room: Phòng nhận sự kiện.
 * @param type: Loại thông điệp đẩy.
 * @param payload: Payload sự kiện.
 * @param clients: Danh sách kết nối cần lọc.
 * @param client_count: Số kết nối trong danh sách.
 * @return: Không có.
 */
static void broadcast_room_event(const struct auction_room *room, uint8_t type,
                                 const char *payload,
                                 struct client_connection *clients,
                                 size_t client_count)
{
    size_t index;

    /* Chỉ đẩy event đến socket có participant đang kết nối và membership khớp. */
    for (index = 0; index < client_count; index++) {
        struct client_connection *client = &clients[index];
        if (client->participant != NULL && client->participant->connected &&
            !client->input_closed &&
            strcmp(client->participant->current_room_id, room->id) == 0 &&
            participant_in_room(room, client->participant->id)) {
            (void)send_text(client->socket_fd, type, 0, payload);
        }
    }
}

/**
 * @function process_room_timer: Xử lý hết hạn và phát các mốc cảnh báo của phòng.
 * @param room: Phòng có timer cần kiểm tra.
 * @param now: Thời điểm đơn điệu hiện tại.
 * @param clients: Danh sách client nhận sự kiện.
 * @param client_count: Số kết nối trong danh sách.
 * @return: Không có.
 */
static void process_room_timer(struct auction_room *room, uint64_t now,
                               struct client_connection *clients,
                               size_t client_count)
{
    char payload[128];
    uint64_t remaining;

    /* Phòng chưa chạy timer không phát cảnh báo hay kết quả kết thúc. */
    if (!room->timer_active) {
        return;
    }
    /* Hết hạn được xử lý trước cảnh báo để không phát warning sau kết quả cuối. */
    if (auction_room_expire(room, now)) {
        if (room->has_bid) {
            (void)snprintf(payload, sizeof(payload), "%s|%s|SOLD|%s|%" PRId64,
                           room->id, room->auction_id,
                           room->highest_bidder_id, room->current_price);
        } else {
            (void)snprintf(payload, sizeof(payload), "%s|%s|NO_BID",
                           room->id, room->auction_id);
        }
        broadcast_room_event(room, MSG_AUCTION_RESULT, payload,
                             clients, client_count);
        return;
    }
    remaining = auction_room_remaining_ms(room, now);
    /* Mỗi ngưỡng chỉ phát một lần trong một vòng timer; bid mới reset các cờ này. */
    if (!room->warning_30_sent && remaining <= 30000U) {
        (void)snprintf(payload, sizeof(payload), "%s|%s|%" PRIu64,
                       room->id, room->auction_id,
                       (remaining + 999U) / 1000U);
        broadcast_room_event(room, MSG_TIME_WARNING, payload, clients, client_count);
        room->warning_30_sent = true;
    }
    if (!room->warning_10_sent && remaining <= 10000U) {
        (void)snprintf(payload, sizeof(payload), "%s|%s|%" PRIu64,
                       room->id, room->auction_id, (remaining + 999U) / 1000U);
        broadcast_room_event(room, MSG_TIME_WARNING, payload, clients, client_count);
        room->warning_10_sent = true;
    }
}

/**
 * @function process_timers: Kiểm tra timer của toàn bộ phòng đấu giá.
 * @param state: Trạng thái chứa các phòng.
 * @param now: Thời điểm đơn điệu hiện tại.
 * @param clients: Danh sách client nhận sự kiện timer.
 * @param client_count: Số kết nối trong danh sách.
 * @return: Không có.
 */
void process_timers(struct auction_state *state, uint64_t now,
                           struct client_connection *clients,
                           size_t client_count)
{
    size_t index;
    /* Timer mỗi phòng độc lập nên quét toàn bộ phòng ở mỗi nhịp server. */
    for (index = 0; index < state->room_count; index++) {
        process_room_timer(&state->rooms[index], now, clients, client_count);
    }
}

/**
 * @function send_timer_snapshot: Gửi trạng thái timer/kết quả hiện tại cho client.
 * @param client: Client vừa vào hoặc khôi phục phiên.
 * @param state: Trạng thái chứa phòng đang tham gia.
 * @param now: Thời điểm đơn điệu hiện tại.
 * @return: Không có; bỏ qua nếu client không có tư cách trong phòng.
 */
void send_timer_snapshot(struct client_connection *client,
                                struct auction_state *state, uint64_t now)
{
    struct auction_room *room;
    char payload[128];
    uint64_t remaining;

    /* Snapshot chỉ gửi cho participant còn thuộc đúng phòng hiện tại. */
    if (client->participant == NULL ||
        (room = auction_room_find(state, client->participant->current_room_id)) == NULL ||
        !participant_in_room(room, client->participant->id)) {
        return;
    }
    if (room->ended) {
        if (room->has_bid) {
            (void)snprintf(payload, sizeof(payload), "%s|%s|SOLD|%s|%" PRId64,
                           room->id, room->auction_id, room->highest_bidder_id,
                           room->current_price);
        } else {
            (void)snprintf(payload, sizeof(payload), "%s|%s|NO_BID",
                           room->id, room->auction_id);
        }
        (void)send_text(client->socket_fd, MSG_AUCTION_RESULT, 0, payload);
    } else if (room->timer_active) {
        remaining = auction_room_remaining_ms(room, now);
        (void)snprintf(payload, sizeof(payload), "%s|%s|%" PRIu64,
                       room->id, room->auction_id, remaining);
        (void)send_text(client->socket_fd, MSG_TIME_UPDATE, 0, payload);
        if (remaining <= 30000U) {
            (void)snprintf(payload, sizeof(payload), "%s|%s|%" PRIu64,
                           room->id, room->auction_id, (remaining + 999U) / 1000U);
            (void)send_text(client->socket_fd, MSG_TIME_WARNING, 0, payload);
        }
    }
}

/**
 * @function broadcast_bid_update: Phát giá dẫn đầu mới cho thành viên của phòng.
 * @param room: Phòng vừa nhận giá mới.
 * @param state: Trạng thái server hiện tại.
 * @param clients: Danh sách kết nối cần lọc.
 * @param client_count: Số kết nối trong danh sách.
 * @return: Không có.
 */
static void broadcast_bid_update(struct auction_room *room,
                                 const struct auction_state *state,
                                 struct client_connection *clients,
                                 size_t client_count)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    int written;
    size_t index;

    /* Một payload chung giúp mọi thành viên thấy cùng giá và người dẫn đầu. */
    written = snprintf(payload, sizeof(payload), "%s|%s|%" PRId64 "|%s",
                       room->id, room->auction_id, room->current_price,
                       room->highest_bidder_id);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        logger_event(&server_logger, "ERROR",
                     "[BID UPDATE] failed to format broadcast");
        return;
    }
    /* Lọc socket cũ, ngắt kết nối và membership sai trước khi broadcast. */
    for (index = 0; index < client_count; index++) {
        struct client_connection *client = &clients[index];

        if (client->socket_fd < 0 || client->participant == NULL ||
            !client->participant->connected ||
            strcmp(client->participant->current_room_id, room->id) != 0 ||
            !participant_in_room(room, client->participant->id)) {
            continue;
        }
        if (send_payload(client->socket_fd, MSG_BID_UPDATE, 0,
                         payload, (size_t)written) != PROTOCOL_OK) {
            logger_event(&server_logger, "ERROR",
                         "[BID UPDATE] send failed");
        }
    }

    (void)state;
}

/**
 * @function handle_place_bid: Xác thực quyền, định dạng và mức giá rồi cập nhật phiên.
 * @param socket_fd: Socket client gửi giá.
 * @param message: Frame chứa mã phòng, phiên đấu và số tiền.
 * @param state: Trạng thái đấu giá.
 * @param participant: Người tham gia đặt giá.
 * @param clients: Danh sách client nhận cập nhật.
 * @param client_count: Số kết nối trong danh sách.
 * @return: PROTOCOL_OK khi xử lý và phản hồi thành công, mã lỗi nếu thất bại.
 */
int handle_place_bid(int socket_fd, const struct message *message,
                            struct auction_state *state,
                            struct participant *participant,
                            struct client_connection *clients,
                            size_t client_count)
{
    char room_id[ROOM_ID_CAPACITY];
    char auction_id[AUCTION_ID_CAPACITY];
    char amount_text[64];
    char *parts[3];
    char *separator;
    char text[PROTOCOL_MAX_PAYLOAD];
    struct auction_room *room;
    int64_t amount;
    int64_t minimum;
    enum auction_bid_result bid_result;
    char *end;
    char *digit;
    uint64_t now;

    /* Socket đã mất phiên không được phép thay mặt participant đặt giá. */
    if (participant == NULL || !participant->connected) {
        logger_event(&server_logger, "INFO",
                     "[BID REJECTED] INVALID_PARTICIPANT");
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }
    /* Đọc payload thành chuỗi an toàn rồi tách room, auction và amount. */
    if (payload_to_text(message, text, sizeof(text), 0, 1) != 0) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }

    /* Payload bid có ba trường cố định; tách tại chỗ để tránh cấp phát bộ nhớ. */
    parts[0] = text;
    separator = strchr(parts[0], '|');
    if (separator == NULL) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }
    *separator = '\0';
    parts[1] = separator + 1;
    separator = strchr(parts[1], '|');
    if (separator == NULL) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }
    *separator = '\0';
    parts[2] = separator + 1;
    if (strchr(parts[2], '|') != NULL || parts[0][0] == '\0' ||
        parts[1][0] == '\0' || parts[2][0] == '\0' ||
        strlen(parts[0]) >= sizeof(room_id) ||
        strlen(parts[1]) >= sizeof(auction_id) ||
        strlen(parts[2]) >= sizeof(amount_text)) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }
    for (digit = parts[2]; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9') {
            return send_text(socket_fd, MSG_BID_RESULT,
                             message->header.request_id,
                             "FAIL|INVALID_AMOUNT");
        }
    }
    memcpy(room_id, parts[0], strlen(parts[0]) + 1U);
    memcpy(auction_id, parts[1], strlen(parts[1]) + 1U);
    memcpy(amount_text, parts[2], strlen(parts[2]) + 1U);

    room = auction_room_find(state, room_id);
    /* Kiểm tra cả room hiện tại và danh sách thành viên để ngăn giả mạo ID. */
    if (room == NULL) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|ROOM_NOT_FOUND");
    }
    /* Kiểm tra cả room hiện tại lẫn membership để không tin riêng payload client. */
    if (strcmp(participant->current_room_id, NO_ROOM) == 0 ||
        participant->current_room_id[0] == '\0') {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|NOT_IN_ROOM");
    }
    if (strcmp(participant->current_room_id, room_id) != 0) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|ROOM_MISMATCH");
    }
    if (!participant_in_room(room, participant->id)) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|NOT_IN_ROOM");
    }
    if (strcmp(room->auction_id, auction_id) != 0) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|AUCTION_NOT_FOUND");
    }

    /* Chuyển số sau khi chỉ chấp nhận chữ số; kiểm tra ERANGE và dấu thừa. */
    errno = 0;
    amount = strtoll(amount_text, &end, 10);
    if (errno == ERANGE || end == amount_text || *end != '\0' ||
        amount_text[0] == '-' || amount_text[0] == '+' ||
        amount <= 0) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }

    /* Dùng cùng đồng hồ monotonic với deadline để quyết định bid đến đúng hạn. */
    if (monotonic_ms(&now) != 0) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }
    if (now > UINT64_MAX - auction_duration_ms) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }
    /* Đóng phiên nếu deadline đã qua trước khi xét bid đến trong cùng vòng poll. */
    process_room_timer(room, now, clients, client_count);
    /* Server xử lý tuần tự: mỗi bid so với giá đã commit bởi bid trước đó. */
    bid_result = auction_place_bid(room, participant->id, amount, &minimum);
    /* Giá thấp được trả kèm ngưỡng mới để client hiểu kết quả khi tranh bid. */
    if (bid_result == AUCTION_BID_PRICE_TOO_LOW) {
        char payload[128];
        char event[160];
        (void)snprintf(payload, sizeof(payload),
                       "FAIL|PRICE_TOO_LOW|%" PRId64, minimum);
        (void)snprintf(event, sizeof(event),
                       "[BID REJECTED] %s PRICE_TOO_LOW minimum=%" PRId64,
                       participant->id, minimum);
        logger_event(&server_logger, "INFO", event);
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id, payload);
    }
    if (bid_result == AUCTION_BID_INVALID_AMOUNT) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_AMOUNT");
    }
    if (bid_result == AUCTION_BID_NOT_ACTIVE) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|AUCTION_NOT_ACTIVE");
    }
    if (bid_result == AUCTION_BID_HISTORY_FULL) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|SERVER_ERROR");
    }
    if (bid_result != AUCTION_BID_OK) {
        return send_text(socket_fd, MSG_BID_RESULT,
                         message->header.request_id,
                         "FAIL|SERVER_ERROR");
    }

    {
        char payload[128];
        char event[160];
        int response_result;
        (void)snprintf(payload, sizeof(payload), "OK|%s|%" PRId64,
                       room_id, amount);
        /* Chỉ bid được chấp nhận mới gia hạn deadline và phát giá mới cho phòng. */
        if (!auction_room_timer_reset(room, now, auction_duration_ms)) {
            logger_event(&server_logger, "ERROR",
                         "[BID] failed to reset auction timer");
            return PROTOCOL_ERROR;
        }
        response_result = send_text(socket_fd, MSG_BID_RESULT,
                                    message->header.request_id, payload);
        (void)snprintf(event, sizeof(event),
                       "[BID] %s bid %" PRId64 " in %s accepted",
                       participant->id, amount, room_id);
        logger_event(&server_logger, "INFO", event);
        broadcast_bid_update(room, state, clients, client_count);
        (void)snprintf(payload, sizeof(payload), "%s|%s|%" PRIu64,
                       room->id, room->auction_id,
                       auction_room_remaining_ms(room, now));
        broadcast_room_event(room, MSG_TIME_UPDATE, payload,
                             clients, client_count);
        (void)snprintf(event, sizeof(event),
                       "[BID UPDATE] %s new_price=%" PRId64 " leader=%s",
                       room_id, amount, participant->id);
        logger_event(&server_logger, "INFO", event);
        if (response_result != PROTOCOL_OK) {
            return PROTOCOL_ERROR;
        }
    }
    return PROTOCOL_OK;
}




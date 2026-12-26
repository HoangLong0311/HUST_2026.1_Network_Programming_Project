#include "auction_state.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEMO_MAX_CLIENTS MAX_PARTICIPANTS_PER_ROOM
#define DEMO_RESPONSE_TIMEOUT_SECONDS 10
#define DEMO_PAYLOAD_CAPACITY (PROTOCOL_MAX_PAYLOAD + 1U)

struct start_gate {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int open;
    int abort;
};

struct demo_client {
    int socket_fd;
    unsigned int number;
    uint32_t request_id;
    char room_id[ROOM_ID_CAPACITY];
    char auction_id[AUCTION_ID_CAPACITY];
    char participant_id[PARTICIPANT_ID_CAPACITY];
    int64_t bid_amount;
    int send_result;
    int receive_result;
    int joined;
    int64_t elapsed_us;
    char bid_result[128];
    struct start_gate *gate;
};

/**
 * @function monotonic_us: Lấy thời gian đơn điệu với độ phân giải micro giây.
 * @return: Thời điểm micro giây, hoặc -1 nếu clock_gettime thất bại.
 */
static int64_t monotonic_us(void)
{
    struct timespec now;

    /* Thời gian gửi/nhận đo bằng clock không bị ảnh hưởng khi giờ máy đổi. */
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return -1;
    }
    return (int64_t)now.tv_sec * INT64_C(1000000) +
           (int64_t)now.tv_nsec / INT64_C(1000);
}

/**
 * @function parse_unsigned: Kiểm tra và chuyển chuỗi chữ số vào miền cho phép.
 * @param text: Chuỗi đầu vào chỉ gồm chữ số.
 * @param maximum: Giá trị lớn nhất được chấp nhận.
 * @param minimum: Giá trị nhỏ nhất được chấp nhận.
 * @param value: Nơi nhận số đã chuyển đổi.
 * @return: 1 nếu hợp lệ, 0 nếu sai định dạng hoặc ngoài miền.
 */
static int parse_unsigned(const char *text, unsigned long maximum,
                          unsigned long minimum, unsigned long *value)
{
    char *end;
    unsigned long parsed;
    const char *cursor;

    /* Chỉ nhận chữ số để đối số demo không bị diễn giải khác do dấu/khoảng trắng. */
    if (text == NULL || text[0] == '\0') {
        return 0;
    }
    for (cursor = text; *cursor != '\0'; cursor++) {
        if (*cursor < '0' || *cursor > '9') {
            return 0;
        }
    }
    errno = 0;
    parsed = strtoul(text, &end, 10);
    if (errno == ERANGE || *end != '\0' || parsed < minimum ||
        parsed > maximum) {
        return 0;
    }
    *value = parsed;
    return 1;
}

/**
 * @function valid_room_id: Kiểm tra mã phòng theo mẫu R và các chữ số.
 * @param room_id: Mã phòng cần kiểm tra.
 * @return: 1 nếu đúng định dạng và vừa vùng chứa, ngược lại 0.
 */
static int valid_room_id(const char *room_id)
{
    size_t length;
    size_t index;

    /* Xác thực room ID trước khi dùng nó trong request hoặc buffer cố định. */
    if (room_id == NULL) {
        return 0;
    }
    length = strlen(room_id);
    if (length < 4U || length >= ROOM_ID_CAPACITY || room_id[0] != 'R') {
        return 0;
    }
    for (index = 1U; index < length; index++) {
        if (room_id[index] < '0' || room_id[index] > '9') {
            return 0;
        }
    }
    return 1;
}

/**
 * @function send_request: Gửi request demo với header Protocol V1.
 * @param socket_fd: Socket client.
 * @param type: Loại request.
 * @param request_id: ID tương quan.
 * @param payload: Chuỗi payload hoặc NULL nếu không có.
 * @return: 1 nếu gửi thành công, 0 nếu giao thức/socket báo lỗi.
 */
static int send_request(int socket_fd, uint8_t type, uint32_t request_id,
                        const char *payload)
{
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, type, request_id,
        payload == NULL ? 0U : (uint32_t)strlen(payload), 0U
    };

    return send_message(socket_fd, &header, payload) == PROTOCOL_OK;
}

/**
 * @function receive_response: Bỏ notification và chờ response đúng ID/type.
 * @param socket_fd: Socket client.
 * @param expected_type: Loại response cần nhận.
 * @param request_id: ID tương quan cần khớp.
 * @param payload: Vùng đệm nhận payload dạng chuỗi.
 * @param payload_capacity: Dung lượng vùng đệm bao gồm NUL.
 * @return: 1 nếu nhận được response hợp lệ, 0 nếu sai loại/ID, lỗi hoặc quá dài.
 */
static int receive_response(int socket_fd, uint8_t expected_type,
                            uint32_t request_id, char *payload,
                            size_t payload_capacity)
{
    struct message message;

    /* Các push timer không phải response của request nên được bỏ qua khi chờ. */
    for (;;) {
        int result = recv_message(socket_fd, &message);
        if (result != PROTOCOL_OK) {
            return 0;
        }
        if (message.header.request_id == 0U) {
            continue;
        }
        if (message.header.request_id != request_id ||
            message.header.type != expected_type ||
            message.header.payload_length >= payload_capacity) {
            return 0;
        }
        memcpy(payload, message.payload, message.header.payload_length);
        payload[message.header.payload_length] = '\0';
        return 1;
    }
}

/**
 * @function connect_server: Mở kết nối loopback và đặt timeout gửi/nhận.
 * @param port: Cổng server local.
 * @return: File descriptor socket, hoặc -1 nếu không thể kết nối.
 */
static int connect_server(uint16_t port)
{
    int socket_fd;
    struct sockaddr_in address;
    struct timeval timeout = {DEMO_RESPONSE_TIMEOUT_SECONDS, 0};

    socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) {
        return -1;
    }
    /* Timeout ngăn demo treo vô hạn nếu server không trả lời một client. */
    if (setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                   &timeout, sizeof(timeout)) < 0 ||
        setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                   &timeout, sizeof(timeout)) < 0) {
        close(socket_fd);
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    if (connect(socket_fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        close(socket_fd);
        return -1;
    }
    return socket_fd;
}

/**
 * @function prepare_client: Kết nối client demo, tạo phiên và tham gia phòng.
 * @param client: Bản ghi client cần điền socket và mã thành viên.
 * @param port: Cổng server local.
 * @param room_id: Phòng cần tham gia.
 * @param item_name: Nơi nhận tên vật phẩm từ ROOM_STATE.
 * @return: 1 nếu toàn bộ handshake/join thành công, 0 nếu có bước lỗi.
 */
static int prepare_client(struct demo_client *client, uint16_t port,
                          const char *room_id,
                          char item_name[ROOM_NAME_CAPACITY])
{
    char name[PARTICIPANT_NAME_CAPACITY];
    char response[DEMO_PAYLOAD_CAPACITY];
    char *first_separator;
    int written;

    written = snprintf(name, sizeof(name), "Race%02u", client->number);
    if (written < 0 || (size_t)written >= sizeof(name)) {
        return 0;
    }
    client->socket_fd = connect_server(port);
    if (client->socket_fd < 0) {
        perror("connect");
        return 0;
    }
    /* Mỗi client có session/token riêng trước khi cùng tham gia một phòng. */
    if (!send_request(client->socket_fd, MSG_CONNECT, 1U, name) ||
        !receive_response(client->socket_fd, MSG_CONNECT_RESULT, 1U,
                          response, sizeof(response)) ||
        strncmp(response, "OK|", 3U) != 0) {
        fprintf(stderr, "Client %u: CONNECT failed.\n", client->number);
        return 0;
    }
    /* Bỏ prefix OK và giữ participant ID; token không cần cho lượt demo này. */
    first_separator = strchr(response + 3U, '|');
    if (first_separator == NULL ||
        (size_t)(first_separator - (response + 3U)) >=
            sizeof(client->participant_id)) {
        fprintf(stderr, "Client %u: invalid CONNECT_RESULT.\n", client->number);
        return 0;
    }
    memcpy(client->participant_id, response + 3U,
           (size_t)(first_separator - (response + 3U)));
    client->participant_id[first_separator - (response + 3U)] = '\0';

    /* Chờ cả JOIN_RESULT và ROOM_STATE để bảo đảm client đã vào phòng thật. */
    if (!send_request(client->socket_fd, MSG_JOIN_ROOM, 2U, room_id) ||
        !receive_response(client->socket_fd, MSG_JOIN_RESULT, 2U,
                          response, sizeof(response)) ||
        strncmp(response, "OK|", 3U) != 0) {
        fprintf(stderr, "Client %u: JOIN_ROOM failed (%s).\n",
                client->number, response);
        return 0;
    }
    client->joined = 1;
    if (!receive_response(client->socket_fd, MSG_ROOM_STATE, 2U,
                          response, sizeof(response))) {
        fprintf(stderr, "Client %u: missing ROOM_STATE.\n", client->number);
        return 0;
    }
    first_separator = strchr(response, '|');
    if (first_separator == NULL) {
        return 0;
    }
    {
        char *name_start = first_separator + 1;
        char *name_end = strchr(name_start, '|');
        size_t name_length;
        if (name_end == NULL) {
            return 0;
        }
        name_length = (size_t)(name_end - name_start);
        if (name_length >= ROOM_NAME_CAPACITY) {
            return 0;
        }
        memcpy(item_name, name_start, name_length);
        item_name[name_length] = '\0';
    }
    return 1;
}

/**
 * @function query_minimum_bid: Đọc trạng thái server và tính mức bid tối thiểu.
 * @param client: Client đã tham gia phòng.
 * @param room_id: Mã phòng cần truy vấn.
 * @param minimum_bid: Nơi nhận giá tối thiểu theo trạng thái vừa đọc.
 * @param status: Nơi nhận trạng thái phiên.
 * @param status_capacity: Dung lượng vùng trạng thái.
 * @param auction_id: Nơi nhận mã phiên đấu giá.
 * @return: 1 nếu dữ liệu hợp lệ và phiên chưa kết thúc, 0 nếu có lỗi.
 */
static int query_minimum_bid(struct demo_client *client, const char *room_id,
                             int64_t *minimum_bid, char *status,
                             size_t status_capacity,
                             char auction_id[AUCTION_ID_CAPACITY])
{
    char response[DEMO_PAYLOAD_CAPACITY];
    char *fields[9];
    char *cursor;
    size_t index;
    char *end;
    int64_t current_price;
    int64_t starting_price;
    int64_t increment;
    unsigned long long bid_count;

    if (!send_request(client->socket_fd, MSG_GET_AUCTION_STATE, 3U, room_id) ||
        !receive_response(client->socket_fd, MSG_AUCTION_STATE, 3U,
                          response, sizeof(response))) {
        return 0;
    }
    cursor = response;
    /* Giao thức trả chín trường cố định; cắt tại chỗ để kiểm tra từng giá trị. */
    for (index = 0; index < 9U; index++) {
        fields[index] = cursor;
        if (index != 8U) {
            cursor = strchr(cursor, '|');
            if (cursor == NULL) {
                return 0;
            }
            *cursor++ = '\0';
        }
    }
    if (strlen(fields[2]) >= status_capacity) {
        return 0;
    }
    (void)snprintf(status, status_capacity, "%s", fields[2]);
    if (strlen(fields[1]) >= AUCTION_ID_CAPACITY) {
        return 0;
    }
    (void)snprintf(auction_id, AUCTION_ID_CAPACITY, "%s", fields[1]);
    if (strcmp(status, "ENDED") == 0) {
        fprintf(stderr, "Vat pham da ket thuc; hay chon vat pham dang mo.\n");
        return 0;
    }

    errno = 0;
    current_price = strtoll(fields[3], &end, 10);
    if (errno == ERANGE || end == fields[3] || *end != '\0') {
        return 0;
    }
    errno = 0;
    starting_price = strtoll(fields[6], &end, 10);
    if (errno == ERANGE || end == fields[6] || *end != '\0') {
        return 0;
    }
    errno = 0;
    increment = strtoll(fields[7], &end, 10);
    if (errno == ERANGE || end == fields[7] || *end != '\0' || increment <= 0) {
        return 0;
    }
    errno = 0;
    bid_count = strtoull(fields[8], &end, 10);
    if (errno == ERANGE || end == fields[8] || *end != '\0' ||
        bid_count >= MAX_BID_HISTORY) {
        fprintf(stderr, "Lich su bid da day hoac du lieu khong hop le.\n");
        return 0;
    }
    /* Chưa có leader thì mức tối thiểu là giá khởi điểm, còn lại cộng increment. */
    if (strcmp(fields[4], NO_ROOM) == 0) {
        *minimum_bid = starting_price;
    } else {
        if (current_price > INT64_MAX - increment) {
            return 0;
        }
        *minimum_bid = current_price + increment;
    }
    return 1;
}

/**
 * @function place_bid_thread: Chờ cổng đồng bộ rồi gửi bid từ một client demo.
 * @param argument: Con trỏ đến struct demo_client của luồng.
 * @return: NULL; lưu kết quả gửi, phản hồi và độ trễ trực tiếp trong client.
 */
static void *place_bid_thread(void *argument)
{
    struct demo_client *client = argument;
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_PLACE_BID,
        client->request_id, 0U, 0U
    };
    char payload[ROOM_ID_CAPACITY + AUCTION_ID_CAPACITY + 64U];
    struct message message;
    int64_t started;
    int written;

    pthread_mutex_lock(&client->gate->mutex);
    /* Barrier khiến toàn bộ luồng sẵn sàng trước khi cùng gửi bid. */
    while (!client->gate->open) {
        pthread_cond_wait(&client->gate->condition, &client->gate->mutex);
    }
    /* Khi tạo luồng thất bại, luồng đã chờ được đánh thức nhưng không gửi request. */
    if (client->gate->abort) {
        pthread_mutex_unlock(&client->gate->mutex);
        return NULL;
    }
    pthread_mutex_unlock(&client->gate->mutex);

    written = snprintf(payload, sizeof(payload), "%s|%s|%" PRId64,
                       client->room_id, client->auction_id,
                       client->bid_amount);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        client->send_result = 0;
        return NULL;
    }
    header.payload_length = (uint32_t)written;
    started = monotonic_us();
    /* Đo khoảng từ lúc gửi đến response để so độ trễ từng client. */
    client->send_result = send_message(client->socket_fd, &header, payload) ==
                          PROTOCOL_OK;
    if (!client->send_result || recv_message(client->socket_fd, &message) !=
                                PROTOCOL_OK) {
        client->receive_result = 0;
        return NULL;
    }
    /* Bỏ push không đồng bộ trước khi xác thực BID_RESULT theo request ID. */
    while (message.header.request_id == 0U) {
        if (recv_message(client->socket_fd, &message) != PROTOCOL_OK) {
            client->receive_result = 0;
            return NULL;
        }
    }
    if (message.header.request_id != client->request_id ||
        message.header.type != MSG_BID_RESULT ||
        message.header.payload_length >= sizeof(client->bid_result)) {
        client->receive_result = 0;
        return NULL;
    }
    memcpy(client->bid_result, message.payload, message.header.payload_length);
    client->bid_result[message.header.payload_length] = '\0';
    client->elapsed_us = monotonic_us() - started;
    client->receive_result = 1;
    return NULL;
}

/**
 * @function wait_for_gate: Khởi tạo mutex và condition variable của cổng bắt đầu.
 * @param gate: Cổng chia sẻ cho các luồng bid.
 * @return: Mã pthread, bằng 0 nếu khởi tạo thành công.
 */
static int wait_for_gate(struct start_gate *gate)
{
    int result = pthread_mutex_init(&gate->mutex, NULL);
    if (result != 0) {
        return result;
    }
    /* Nếu condition init lỗi, hủy mutex đã tạo để caller không rò tài nguyên. */
    result = pthread_cond_init(&gate->condition, NULL);
    if (result != 0) {
        pthread_mutex_destroy(&gate->mutex);
    }
    gate->open = 0;
    gate->abort = 0;
    return result;
}

/**
 * @function release_gate: Mở cổng và đánh thức toàn bộ luồng đang chờ.
 * @param gate: Cổng đồng bộ của demo.
 * @param abort: Khác 0 để yêu cầu luồng dừng mà không gửi bid.
 * @return: Không có.
 */
static void release_gate(struct start_gate *gate, int abort)
{
    /* Mở cổng dưới mutex rồi broadcast để mọi worker bắt đầu cùng một nhịp. */
    pthread_mutex_lock(&gate->mutex);
    gate->abort = abort;
    gate->open = 1;
    pthread_cond_broadcast(&gate->condition);
    pthread_mutex_unlock(&gate->mutex);
}

/**
 * @function leave_room: Rời phòng và tiêu thụ response cùng trạng thái cập nhật.
 * @param client: Client cần rời phòng.
 * @param room_id: Mã phòng đang tham gia.
 * @return: 1 nếu nhận đủ kết quả rời phòng và ROOM_STATE, ngược lại 0.
 */
static int leave_room(struct demo_client *client, const char *room_id)
{
    char response[DEMO_PAYLOAD_CAPACITY];

    /* Cleanup đọc cả ROOM_STATE sau LEAVE_RESULT để không bỏ frame trên socket. */
    if (!send_request(client->socket_fd, MSG_LEAVE_ROOM, 5U, room_id)) {
        return 0;
    }
    if (!receive_response(client->socket_fd, MSG_LEAVE_RESULT, 5U,
                          response, sizeof(response)) ||
        strncmp(response, "OK|", 3U) != 0) {
        return 0;
    }
    return receive_response(client->socket_fd, MSG_ROOM_STATE, 5U,
                            response, sizeof(response));
}

/**
 * @function main: Tạo nhiều client, đồng bộ thời điểm gửi bid và tổng hợp kết quả.
 * @param argc: Số lượng đối số dòng lệnh.
 * @param argv: Cổng tùy chọn, mã phòng, số client và giá bid chung.
 * @return: EXIT_SUCCESS nếu đúng một bid thắng và các bid còn lại bị từ chối do giá;
 *          EXIT_FAILURE nếu thiết lập hoặc kết quả cạnh tranh không như kỳ vọng.
 */
int main(int argc, char **argv)
{
    uint16_t port = SERVER_PORT;
    char room_id[ROOM_ID_CAPACITY] = "R001";
    char item_name[ROOM_NAME_CAPACITY] = "";
    char auction_id[AUCTION_ID_CAPACITY] = "A001";
    char status[16];
    struct demo_client clients[DEMO_MAX_CLIENTS] = {0};
    pthread_t threads[DEMO_MAX_CLIENTS];
    struct start_gate gate;
    unsigned int client_count = 8U;
    unsigned int created = 0U;
    unsigned int index;
    unsigned int accepted = 0U;
    unsigned int too_low = 0U;
    unsigned int failed = 0U;
    int64_t bid_amount = 0;
    int exit_status = EXIT_FAILURE;

    signal(SIGPIPE, SIG_IGN);

    /* Giới hạn cú pháp trước khi đọc argv theo từng vị trí tùy chọn. */
    if (argc > 4) {
        fprintf(stderr, "Cach dung: %s [port [ma-vat-pham [so-client]]]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (argc >= 2) {
        unsigned long parsed;
        if (!parse_unsigned(argv[1], UINT16_MAX, 1U, &parsed)) {
            fprintf(stderr, "Port khong hop le.\n");
            return EXIT_FAILURE;
        }
        port = (uint16_t)parsed;
    }
    if (argc >= 3) {
        if (!valid_room_id(argv[2])) {
            fprintf(stderr, "Ma vat pham khong hop le.\n");
            return EXIT_FAILURE;
        }
        (void)snprintf(room_id, sizeof(room_id), "%s", argv[2]);
    }
    if (argc >= 4) {
        unsigned long parsed;
        if (!parse_unsigned(argv[3], DEMO_MAX_CLIENTS, 2U, &parsed)) {
            fprintf(stderr, "So client phai nam trong khoang 2..%u.\n",
                    DEMO_MAX_CLIENTS);
            return EXIT_FAILURE;
        }
        client_count = (unsigned int)parsed;
    }
    (void)snprintf(status, sizeof(status), "WAITING");

    /* Chuẩn bị mọi socket và membership trước khi khởi chạy phần tranh bid. */
    for (index = 0; index < client_count; index++) {
        clients[index].number = index + 1U;
        clients[index].request_id = 4U;
        clients[index].socket_fd = -1;
        created++;
        if (!prepare_client(&clients[index], port, room_id, item_name)) {
            fprintf(stderr, "Khong the chuan bi du client cho demo.\n");
            goto cleanup;
        }
    }
    /* Dùng giá tối thiểu authoritative từ server làm cùng một bid cho tất cả. */
    if (!query_minimum_bid(&clients[0], room_id, &bid_amount,
                           status, sizeof(status), auction_id)) {
        goto cleanup;
    }
    /* Sao chép context chung vào từng worker trước khi mở cổng đồng bộ. */
    for (index = 0; index < client_count; index++) {
        clients[index].bid_amount = bid_amount;
        (void)snprintf(clients[index].room_id,
                       sizeof(clients[index].room_id), "%s", room_id);
        (void)snprintf(clients[index].auction_id,
                       sizeof(clients[index].auction_id), "%s", auction_id);
        clients[index].gate = &gate;
    }
    if (wait_for_gate(&gate) != 0) {
        fprintf(stderr, "Khong the khoi tao cong dong bo.\n");
        goto cleanup;
    }
    /* Tạo hết worker trước khi release gate để thời điểm gửi gần nhau nhất. */
    for (index = 0; index < client_count; index++) {
        if (pthread_create(&threads[index], NULL, place_bid_thread,
                           &clients[index]) != 0) {
            fprintf(stderr, "Khong the tao du luong bid.\n");
            release_gate(&gate, 1);
            while (created > 0U) {
                created--;
                if (created < index) {
                    (void)pthread_join(threads[created], NULL);
                }
            }
            pthread_cond_destroy(&gate.condition);
            pthread_mutex_destroy(&gate.mutex);
            goto cleanup;
        }
    }

    printf("\n** DEMO TRANH BID DONG THOI **\n");
    printf("Vat pham: %s (%s)\n", item_name, room_id);
    printf("Trang thai luc bat dau: %s\n", status);
    printf("So client dong thoi: %u\n", client_count);
    printf("Tat ca cung gui muc gia: %" PRId64 " VND\n", bid_amount);
    printf("Mo cong gui bid...\n\n");
    /* Mở gate sau khi tất cả worker đã chờ để cùng bắt đầu gửi. */
    release_gate(&gate, 0);
    /* Phân loại response để thấy một bid thắng và các bid còn lại gặp ngưỡng mới. */
    for (index = 0; index < client_count; index++) {
        (void)pthread_join(threads[index], NULL);
    }
    pthread_cond_destroy(&gate.condition);
    pthread_mutex_destroy(&gate.mutex);

    for (index = 0; index < client_count; index++) {
        struct demo_client *client = &clients[index];
        printf("Client %02u (%s): ", client->number, client->participant_id);
        if (!client->send_result || !client->receive_result) {
            printf("KHONG CO PHAN HOI\n");
            failed++;
        } else if (strncmp(client->bid_result, "OK|", 3U) == 0) {
            printf("CHAP NHAN, %" PRId64 " VND, do tre %.3f ms\n",
                   bid_amount, (double)client->elapsed_us / 1000.0);
            accepted++;
        } else if (strncmp(client->bid_result, "FAIL|PRICE_TOO_LOW|", 19U) == 0) {
            printf("TU CHOI, gia toi thieu moi %s VND, do tre %.3f ms\n",
                   client->bid_result + 19,
                   (double)client->elapsed_us / 1000.0);
            too_low++;
        } else {
            printf("TU CHOI, %s\n", client->bid_result);
            failed++;
        }
    }
    printf("\n** TONG KET **\nBid duoc chap nhan: %u\nBid bi tu choi theo gia moi: %u\nLoi khac: %u\n",
           accepted, too_low, failed);
    printf("Ket qua: %s\n",
           accepted == 1U && too_low == client_count - 1U
               ? "PASS - chi mot bid cung muc gia duoc chap nhan"
               : "CAN KIEM TRA - xem ket qua tung client o tren");
    /* PASS chỉ khi server serialize cùng mức giá thành đúng một bid được nhận. */
    exit_status = accepted == 1U && too_low == client_count - 1U
                      ? EXIT_SUCCESS : EXIT_FAILURE;

cleanup:
    /* Dọn mọi client đã mở kể cả khi lỗi xảy ra giữa lúc chuẩn bị demo. */
    for (index = 0; index < created; index++) {
        if (clients[index].socket_fd >= 0) {
            if (clients[index].joined) {
                (void)leave_room(&clients[index], room_id);
            }
            close(clients[index].socket_fd);
        }
    }
    return exit_status;
}

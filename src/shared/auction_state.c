#include "auction_state.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/**
 * @function is_safe_text: Kiểm tra chuỗi hiển thị dùng trong payload phân tách.
 * @param text: Chuỗi cần xác thực.
 * @param maximum_length: Dung lượng đích bao gồm byte kết thúc chuỗi.
 * @return: 1 nếu chuỗi in được, không rỗng và không chứa dấu phân cách; nếu không thì 0.
 */
static int is_safe_text(const char *text, size_t maximum_length)
{
    const unsigned char *character = (const unsigned char *)text;
    size_t length;

    /* NULL không thể đo độ dài hoặc kiểm tra từng ký tự. */
    if (text == NULL) {
        return 0;
    }

    length = strlen(text);
    /* Chuỗi phải có nội dung và chừa một byte cho NUL trong vùng đích. */
    if (length == 0 || length >= maximum_length) {
        return 0;
    }

    /* Dấu phân cách và byte điều khiển bị cấm vì trường được ghép bằng '|'. */
    while (*character != '\0') {
        if (*character < 0x20U || *character > 0x7eU ||
            *character == (unsigned char)'|') {
            return 0;
        }
        character++;
    }
    return 1;
}

/**
 * @function read_random_bytes: Đọc đủ byte ngẫu nhiên từ /dev/urandom.
 * @param destination: Vùng đệm nhận dữ liệu.
 * @param length: Số byte cần đọc.
 * @return: 0 khi đọc đủ, -1 nếu không thể mở hoặc đọc nguồn ngẫu nhiên.
 */
static int read_random_bytes(uint8_t *destination, size_t length)
{
    int random_fd;
    size_t received = 0;

    /* Token phiên cần entropy của hệ điều hành, không dùng bộ sinh giả định kỳ. */
    random_fd = open("/dev/urandom", O_RDONLY);
    if (random_fd < 0) {
        return -1;
    }
    /* Đọc lặp vì read có thể trả ít byte hơn yêu cầu hoặc bị EINTR. */
    while (received < length) {
        ssize_t result = read(random_fd, destination + received, length - received);

        if (result < 0) {
            if (errno == EINTR) {
                /* Signal ngắt read không làm mất tiến độ, nên thử đọc tiếp. */
                continue;
            }
            (void)close(random_fd);
            return -1;
        }
        /* EOF sớm nghĩa là không thể tạo token đủ độ dài an toàn. */
        if (result == 0) {
            (void)close(random_fd);
            return -1;
        }
        received += (size_t)result;
    }
    (void)close(random_fd);
    return 0;
}

/**
 * @function make_token: Tạo token phiên ngẫu nhiên và mã hóa thành hex.
 * @param token: Vùng đệm nhận token kết thúc bằng NUL.
 * @return: 0 khi tạo thành công, -1 nếu kích thước hoặc nguồn ngẫu nhiên lỗi.
 */
static int make_token(char token[SESSION_TOKEN_CAPACITY])
{
    static const char hex_digits[] = "0123456789abcdef";
    uint8_t bytes[16];
    size_t index;

    /* Mỗi byte ngẫu nhiên thành hai ký tự hex, cộng một byte kết thúc chuỗi. */
    if (SESSION_TOKEN_CAPACITY != (sizeof(bytes) * 2U) + 1U ||
        read_random_bytes(bytes, sizeof(bytes)) != 0) {
        return -1;
    }
    /* Chuyển từng nibble thành hex để token có dạng văn bản cố định độ dài. */
    for (index = 0; index < sizeof(bytes); index++) {
        token[index * 2U] = hex_digits[bytes[index] >> 4];
        token[(index * 2U) + 1U] = hex_digits[bytes[index] & 0x0fU];
    }
    token[sizeof(bytes) * 2U] = '\0';
    return 0;
}

/**
 * @function find_participant: Tìm người tham gia theo mã định danh.
 * @param state: Trạng thái hệ thống cần tìm.
 * @param participant_id: Mã người tham gia.
 * @return: Con trỏ đến bản ghi tìm thấy hoặc NULL.
 */
static struct participant *find_participant(struct auction_state *state,
                                            const char *participant_id)
{
    size_t index;

    /* Danh sách được lưu liên tục trong mảng nên tìm kiếm tuyến tính theo count. */
    for (index = 0; index < state->participant_count; index++) {
        if (strcmp(state->participants[index].id, participant_id) == 0) {
            return &state->participants[index];
        }
    }
    return NULL;
}

/**
 * @function room_name_exists: Kiểm tra tên vật phẩm đã được dùng chưa.
 * @param state: Trạng thái chứa danh sách phòng.
 * @param name: Tên vật phẩm cần kiểm tra.
 * @return: 1 nếu trùng tên, ngược lại 0.
 */
static int room_name_exists(const struct auction_state *state, const char *name)
{
    size_t index;

    /* Tên vật phẩm phải duy nhất để client không nhầm phòng khi chọn. */
    for (index = 0; index < state->room_count; index++) {
        if (strcmp(state->rooms[index].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * @function is_connected_participant: Xác nhận con trỏ thuộc state và còn kết nối.
 * @param state: Trạng thái quản lý người tham gia.
 * @param participant: Bản ghi cần kiểm tra.
 * @return: 1 nếu đúng bản ghi đang kết nối trong state, ngược lại 0.
 */
static int is_connected_participant(const struct auction_state *state,
                                    const struct participant *participant)
{
    size_t index;

    /* So sánh địa chỉ để chỉ chấp nhận bản ghi thuộc chính state này. */
    for (index = 0; index < state->participant_count; index++) {
        if (&state->participants[index] == participant) {
            return participant->connected;
        }
    }
    return 0;
}

/**
 * @function add_default_room: Thêm một vật phẩm mặc định với thông số khởi tạo.
 * @param state: Trạng thái nhận phòng mới.
 * @param name: Tên vật phẩm mặc định.
 * @return: Không có.
 */
static void add_default_room(struct auction_state *state, const char *name)
{
    /* Cấp slot tiếp theo rồi khởi tạo đầy đủ trạng thái phòng mặc định. */
    struct auction_room *room = &state->rooms[state->room_count++];

    (void)snprintf(room->id, sizeof(room->id), "R%03" PRIu32,
                   state->next_room_number++);
    (void)snprintf(room->name, sizeof(room->name), "%s", name);
    room->participant_count = 0;
    room->ended = false;
    (void)snprintf(room->auction_id, sizeof(room->auction_id), "A001");
    room->auction_status = AUCTION_WAITING;
    room->starting_price = 100000;
    room->current_price = 0;
    room->min_increment = 10000;
    room->has_bid = false;
    room->bid_count = 0;
    room->highest_bidder_id[0] = '\0';
}

/**
 * @function auction_state_init: Xóa trạng thái cũ và nạp các phòng mặc định.
 * @param state: Trạng thái cần khởi tạo.
 * @return: Không có.
 */
void auction_state_init(struct auction_state *state)
{
    /* State rỗng được dựng lại từ đầu để không giữ dữ liệu của lần chạy trước. */
    if (state == NULL) {
        return;
    }

    memset(state, 0, sizeof(*state));
    state->next_participant_number = 1;
    state->next_room_number = 1;

    add_default_room(state, "Laptop Gaming");
    add_default_room(state, "May anh DSLR");
}

/**
 * @function participant_connect: Tạo phiên người tham gia mới và token xác thực.
 * @param state: Trạng thái nhận người tham gia.
 * @param name: Tên hiển thị; NULL hoặc rỗng sẽ dùng tên tự sinh.
 * @param participant: Nơi nhận con trỏ đến bản ghi mới.
 * @return: STATE_OK hoặc mã lỗi tham số, giới hạn dung lượng hay tạo token.
 */
enum state_result participant_connect(struct auction_state *state,
                                      const char *name,
                                      struct participant **participant)
{
    struct participant *new_participant;

    /* Chỉ nhận tên an toàn và còn slot; tên trống được thay bằng tên tự sinh. */
    if (state == NULL || participant == NULL ||
        (name != NULL && name[0] != '\0' &&
         !is_safe_text(name, PARTICIPANT_NAME_CAPACITY))) {
        return STATE_INVALID_ARGUMENT;
    }
    if (state->participant_count == MAX_PARTICIPANTS) {
        return STATE_CAPACITY_REACHED;
    }

    /* Chưa tăng count cho tới khi token được tạo, tránh lộ slot dở dang. */
    new_participant = &state->participants[state->participant_count];
    (void)snprintf(new_participant->id, sizeof(new_participant->id),
                   "P%03" PRIu32, state->next_participant_number);
    if (name == NULL || name[0] == '\0') {
        (void)snprintf(new_participant->name, sizeof(new_participant->name),
                       "Participant %" PRIu32,
                       state->next_participant_number);
    } else {
        (void)snprintf(new_participant->name, sizeof(new_participant->name),
                       "%s", name);
    }
    /* Nếu thiếu entropy, xóa slot để lần kết nối sau không thấy bản ghi nửa tạo. */
    if (make_token(new_participant->token) != 0) {
        memset(new_participant, 0, sizeof(*new_participant));
        return STATE_INTERNAL_ERROR;
    }
    new_participant->connected = true;
    (void)snprintf(new_participant->current_room_id,
                   sizeof(new_participant->current_room_id), "%s", NO_ROOM);
    state->participant_count++;
    state->next_participant_number++;
    *participant = new_participant;
    return STATE_OK;
}

/**
 * @function participant_reconnect: Khôi phục phiên khi mã và token khớp.
 * @param state: Trạng thái quản lý phiên.
 * @param participant_id: Mã phiên cần khôi phục.
 * @param token: Token bí mật do server cấp trước đó.
 * @param participant: Nơi nhận bản ghi phiên đã tìm thấy.
 * @return: STATE_OK, STATE_ALREADY_CONNECTED hoặc mã lỗi xác thực/tra cứu.
 */
enum state_result participant_reconnect(struct auction_state *state,
                                        const char *participant_id,
                                        const char *token,
                                        struct participant **participant)
{
    struct participant *existing;

    /* Xác thực cấu trúc đầu vào trước khi tra cứu và so sánh token bí mật. */
    if (state == NULL || participant_id == NULL || token == NULL ||
        participant == NULL || !is_safe_text(participant_id,
                                             PARTICIPANT_ID_CAPACITY) ||
        !is_safe_text(token, SESSION_TOKEN_CAPACITY)) {
        return STATE_INVALID_ARGUMENT;
    }

    /* Mã định danh chọn đúng phiên; token xác nhận quyền sở hữu phiên đó. */
    existing = find_participant(state, participant_id);
    if (existing == NULL) {
        return STATE_NOT_FOUND;
    }
    if (strcmp(existing->token, token) != 0) {
        return STATE_TOKEN_MISMATCH;
    }
    *participant = existing;
    if (existing->connected) {
        return STATE_ALREADY_CONNECTED;
    }
    existing->connected = true;
    return STATE_OK;
}

/**
 * @function participant_disconnect: Đánh dấu phiên người tham gia đã ngắt kết nối.
 * @param participant: Bản ghi cần cập nhật.
 * @return: Không có.
 */
void participant_disconnect(struct participant *participant)
{
    /* Ngắt socket không xóa membership để reconnect có thể khôi phục phiên. */
    if (participant != NULL) {
        participant->connected = false;
    }
}

/**
 * @function auction_room_create_by_server: Tạo phòng đấu giá do server quản lý.
 * @param state: Trạng thái nhận phòng mới.
 * @param name: Tên vật phẩm cần đấu giá.
 * @param room: Nơi nhận con trỏ đến phòng vừa tạo.
 * @return: STATE_OK hoặc mã lỗi dữ liệu, trùng tên hay hết sức chứa.
 */
enum state_result auction_room_create_by_server(struct auction_state *state,
                                                const char *name,
                                                struct auction_room **room)
{
    struct auction_room *new_room;

    /* Chỉ server gọi API này; từ chối dữ liệu sai, tên trùng và vượt sức chứa. */
    if (state == NULL || room == NULL || name == NULL ||
        !is_safe_text(name, ROOM_NAME_CAPACITY)) {
        return STATE_INVALID_ARGUMENT;
    }
    if (state->room_count == MAX_AUCTION_ROOMS) {
        return STATE_CAPACITY_REACHED;
    }
    if (room_name_exists(state, name)) {
        return STATE_DUPLICATE_NAME;
    }

    /* Chỉ chiếm slot sau khi mọi điều kiện tạo phòng đã đạt. */
    new_room = &state->rooms[state->room_count++];
    (void)snprintf(new_room->id, sizeof(new_room->id), "R%03" PRIu32,
                   state->next_room_number++);
    (void)snprintf(new_room->name, sizeof(new_room->name), "%s", name);
    new_room->participant_count = 0;
    new_room->ended = false;
    (void)snprintf(new_room->auction_id, sizeof(new_room->auction_id), "A001");
    new_room->auction_status = AUCTION_WAITING;
    new_room->starting_price = 100000;
    new_room->current_price = 0;
    new_room->min_increment = 10000;
    new_room->has_bid = false;
    new_room->bid_count = 0;
    new_room->highest_bidder_id[0] = '\0';
    *room = new_room;
    return STATE_OK;
}

/**
 * @function auction_room_at: Lấy phòng theo vị trí trong danh sách.
 * @param state: Trạng thái chứa các phòng.
 * @param index: Vị trí cần truy cập.
 * @return: Con trỏ chỉ đọc đến phòng hoặc NULL nếu vị trí ngoài phạm vi.
 */
const struct auction_room *auction_room_at(const struct auction_state *state,
                                           size_t index)
{
    /* Không trả con trỏ ra ngoài phần mảng đã được khởi tạo. */
    if (state == NULL || index >= state->room_count) {
        return NULL;
    }
    return &state->rooms[index];
}

/**
 * @function is_room_id: Kiểm tra cấu trúc mã phòng dạng R theo sau bởi chữ số.
 * @param room_id: Mã phòng cần xác thực.
 * @return: 1 nếu mã đúng định dạng và vừa bộ đệm, ngược lại 0.
 */
static int is_room_id(const char *room_id)
{
    size_t length;
    size_t index;

    /* Mã phòng phải có tiền tố R và ít nhất ba chữ số theo quy ước hiện tại. */
    if (room_id == NULL) {
        return 0;
    }
    length = strlen(room_id);
    if (length < 4U || length >= ROOM_ID_CAPACITY ||
        room_id[0] != 'R') {
        return 0;
    }
    /* Chỉ cho phép chữ số sau tiền tố để chặn chuỗi không thể là room ID. */
    for (index = 1U; index < length; index++) {
        if (room_id[index] < '0' || room_id[index] > '9') {
            return 0;
        }
    }
    return 1;
}

/**
 * @function auction_room_find: Tìm phòng có thể cập nhật theo mã phòng.
 * @param state: Trạng thái chứa các phòng.
 * @param room_id: Mã phòng cần tìm.
 * @return: Con trỏ mutable đến phòng hoặc NULL nếu mã sai/không tồn tại.
 */
struct auction_room *auction_room_find(struct auction_state *state,
                                       const char *room_id)
{
    size_t index;

    /* Xác thực định dạng trước khi so khớp với danh sách nội bộ. */
    if (state == NULL || !is_room_id(room_id)) {
        return NULL;
    }
    for (index = 0; index < state->room_count; index++) {
        if (strcmp(state->rooms[index].id, room_id) == 0) {
            return &state->rooms[index];
        }
    }
    return NULL;
}

/**
 * @function auction_room_find_const: Tìm phòng chỉ đọc theo mã phòng.
 * @param state: Trạng thái chứa các phòng.
 * @param room_id: Mã phòng cần tìm.
 * @return: Con trỏ const đến phòng hoặc NULL nếu mã sai/không tồn tại.
 */
const struct auction_room *auction_room_find_const(
    const struct auction_state *state, const char *room_id)
{
    size_t index;

    /* Phiên bản const giữ nguyên state khi caller chỉ đọc dữ liệu phòng. */
    if (state == NULL) {
        return NULL;
    }
    if (!is_room_id(room_id)) {
        return NULL;
    }
    for (index = 0; index < state->room_count; index++) {
        if (strcmp(state->rooms[index].id, room_id) == 0) {
            return &state->rooms[index];
        }
    }
    return NULL;
}

/**
 * @function auction_room_join: Thêm người tham gia vào phòng hợp lệ.
 * @param state: Trạng thái quản lý phòng và phiên.
 * @param participant: Người tham gia đang kết nối.
 * @param room_id: Mã phòng muốn tham gia.
 * @return: STATE_OK hoặc mã lỗi thành viên, trạng thái phòng hay sức chứa.
 */
enum state_result auction_room_join(struct auction_state *state,
                                    struct participant *participant,
                                    const char *room_id)
{
    struct auction_room *room;
    struct auction_room *previous_room = NULL;
    size_t index;

    /* Thành viên phải là phiên đang kết nối và phòng đích phải tồn tại/mở. */
    if (state == NULL || participant == NULL ||
        !is_connected_participant(state, participant) ||
        !is_room_id(room_id)) {
        return STATE_INVALID_ARGUMENT;
    }
    room = auction_room_find(state, room_id);
    if (room == NULL) {
        return STATE_NOT_FOUND;
    }
    /* Chỉ cho chuyển khỏi phòng cũ sau khi phòng đó đã kết thúc. */
    if (participant->current_room_id[0] != '-' &&
        strcmp(participant->current_room_id, NO_ROOM) != 0) {
        previous_room = auction_room_find(state, participant->current_room_id);
        if (previous_room == NULL) {
            return STATE_INTERNAL_ERROR;
        }
        if (!previous_room->ended) {
            return STATE_ALREADY_CONNECTED;
        }
    }
    if (room->ended) {
        return STATE_ROOM_ENDED;
    }
    /* Chặn thêm trùng thành viên trước khi kiểm tra giới hạn và ghi membership. */
    for (index = 0; index < room->participant_count; index++) {
        if (strcmp(room->participant_ids[index], participant->id) == 0) {
            return STATE_ALREADY_CONNECTED;
        }
    }
    if (room->participant_count >= MAX_PARTICIPANTS_PER_ROOM) {
        return STATE_ROOM_FULL;
    }

    /* Chỉ rời phòng cũ sau khi phòng đích đã vượt qua mọi kiểm tra tham gia. */
    /* Rời phòng cũ sau khi phòng đích hợp lệ để lỗi join không làm mất membership. */
    if (previous_room != NULL &&
        auction_room_leave(state, participant, previous_room->id) != STATE_OK) {
        return STATE_INTERNAL_ERROR;
    }

    (void)snprintf(room->participant_ids[room->participant_count],
                   PARTICIPANT_ID_CAPACITY, "%s", participant->id);
    room->participant_count++;
    (void)snprintf(participant->current_room_id,
                   sizeof(participant->current_room_id), "%s", room_id);
    return STATE_OK;
}

/**
 * @function auction_room_leave: Gỡ thành viên khỏi đúng phòng đang tham gia.
 * @param state: Trạng thái quản lý phòng và phiên.
 * @param participant: Người tham gia rời phòng.
 * @param room_id: Mã phòng cần rời.
 * @return: STATE_OK hoặc mã lỗi nếu phiên/phòng không khớp.
 */
enum state_result auction_room_leave(struct auction_state *state,
                                     struct participant *participant,
                                     const char *room_id)
{
    struct auction_room *room;
    size_t index;
    size_t found_index = room_id == NULL ? 0U : MAX_PARTICIPANTS_PER_ROOM;

    /* Kiểm tra phiên và mã phòng trước khi sửa đồng thời hai chiều membership. */
    if (state == NULL || participant == NULL || room_id == NULL ||
        !is_connected_participant(state, participant) ||
        !is_room_id(room_id)) {
        return STATE_INVALID_ARGUMENT;
    }
    if (strcmp(participant->current_room_id, NO_ROOM) == 0 ||
        participant->current_room_id[0] == '\0') {
        return STATE_NOT_IN_ROOM;
    }
    if (strcmp(participant->current_room_id, room_id) != 0) {
        return STATE_ROOM_MISMATCH;
    }
    room = auction_room_find(state, room_id);
    if (room == NULL) {
        return STATE_NOT_FOUND;
    }
    /* Tìm vị trí cần gỡ để dồn các thành viên còn lại, giữ mảng liên tục. */
    for (index = 0; index < room->participant_count; index++) {
        if (strcmp(room->participant_ids[index], participant->id) == 0) {
            found_index = index;
            break;
        }
    }
    if (found_index == MAX_PARTICIPANTS_PER_ROOM) {
        return STATE_NOT_IN_ROOM;
    }

    /* Dồn phần đuôi lên một ô; slot cuối được xóa để không giữ ID cũ. */
    if (found_index + 1U < room->participant_count) {
        memmove(&room->participant_ids[found_index],
                &room->participant_ids[found_index + 1U],
                (room->participant_count - found_index - 1U) *
                    sizeof(room->participant_ids[0]));
    }
    room->participant_count--;
    memset(room->participant_ids[room->participant_count], 0,
           PARTICIPANT_ID_CAPACITY);
    (void)snprintf(participant->current_room_id,
                   sizeof(participant->current_room_id), "%s", NO_ROOM);
    return STATE_OK;
}

/**
 * @function auction_room_timer_start: Khởi chạy đồng hồ nếu phòng chưa chạy timer.
 * @param room: Phòng đấu giá cần bắt đầu đếm giờ.
 * @param now_ms: Thời điểm hiện tại theo đồng hồ đơn điệu.
 * @param duration_ms: Thời lượng đấu giá tính bằng mili giây.
 * @return: true nếu timer bắt đầu, false nếu trạng thái hoặc thời lượng không hợp lệ.
 */
bool auction_room_timer_start(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms)
{
    /* Không khởi động đè timer đang chạy; reset là thao tác riêng cho bid mới. */
    if (room == NULL || room->timer_active) {
        return false;
    }
    return auction_room_timer_reset(room, now_ms, duration_ms);
}

/**
 * @function auction_room_timer_reset: Đặt lại hạn đấu giá và cờ cảnh báo.
 * @param room: Phòng đang đấu giá.
 * @param now_ms: Thời điểm hiện tại theo đồng hồ đơn điệu.
 * @param duration_ms: Thời lượng mới tính bằng mili giây.
 * @return: true nếu deadline được cập nhật, false nếu trạng thái/thời lượng sai.
 */
bool auction_room_timer_reset(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms)
{
    /* Kiểm tra miền và tràn trước khi tính deadline để tránh wrap-around. */
    if (room == NULL || room->ended ||
        room->auction_status != AUCTION_RUNNING ||
        duration_ms < AUCTION_MIN_DURATION_MS ||
        duration_ms > AUCTION_MAX_DURATION_MS ||
        now_ms > UINT64_MAX - duration_ms) {
        return false;
    }
    /* Deadline mới xóa cờ cảnh báo cũ để các mốc được phát lại cho lượt mới. */
    room->deadline_ms = now_ms + duration_ms;
    room->warning_30_sent = false;
    room->warning_10_sent = false;
    room->timer_active = true;
    return true;
}

/**
 * @function auction_room_remaining_ms: Tính thời gian còn lại đến deadline.
 * @param room: Phòng cần truy vấn.
 * @param now_ms: Thời điểm hiện tại theo cùng đồng hồ đơn điệu.
 * @return: Số mili giây còn lại, hoặc 0 khi timer không chạy/đã hết hạn.
 */
uint64_t auction_room_remaining_ms(const struct auction_room *room,
                                   uint64_t now_ms)
{
    /* Timer tắt hoặc đã chạm deadline đều được biểu diễn bằng 0 còn lại. */
    if (room == NULL || !room->timer_active || now_ms >= room->deadline_ms) {
        return 0;
    }
    return room->deadline_ms - now_ms;
}

/**
 * @function auction_room_expire: Chuyển phòng sang kết thúc khi qua deadline.
 * @param room: Phòng cần kiểm tra và cập nhật.
 * @param now_ms: Thời điểm hiện tại theo đồng hồ đơn điệu.
 * @return: true nếu vừa hết hạn và được đóng, false nếu chưa đến hạn.
 */
bool auction_room_expire(struct auction_room *room, uint64_t now_ms)
{
    /* Chỉ chuyển trạng thái đúng một lần khi timer đang chạy và deadline đã qua. */
    if (room == NULL || !room->timer_active || now_ms < room->deadline_ms) {
        return false;
    }
    room->timer_active = false;
    room->ended = true;
    room->auction_status = AUCTION_ENDED;
    return true;
}

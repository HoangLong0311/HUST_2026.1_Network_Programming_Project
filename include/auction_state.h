/**
 * @file auction_state.h
 * @brief Mô hình dữ liệu và thao tác quản lý participant, room, membership, timer.
 *
 * common.h cung cấp hằng số protocol; auction.h xử lý nghiệp vụ bid trên room.
 * File này giữ state trong các mảng cố định, không dùng cấp phát động. Caller
 * sở hữu struct auction_state và phải serialize mọi thao tác ghi; server hiện
 * thực hiện việc đó trong một event loop.
 */
#ifndef AUCTION_STATE_H
#define AUCTION_STATE_H

/* Chia sẻ giới hạn và kiểu protocol với các lớp gọi state. */
#include "common.h"

/* Kiểu boolean, kích thước mảng, kiểu số wire và timestamp lịch sử bid. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/** Số participant tối đa lưu trong state. */
#define MAX_PARTICIPANTS 64U
/** Số room tối đa lưu trong state. */
#define MAX_AUCTION_ROOMS 32U
/** Số participant tối đa trong một room. */
#define MAX_PARTICIPANTS_PER_ROOM 32U
/** Giá trị room ID biểu thị participant hiện không thuộc room nào. */
#define NO_ROOM "-1"
/** Dung lượng auction ID tính cả byte NUL. */
#define AUCTION_ID_CAPACITY 8U
/** Số record bid tối đa được giữ cho mỗi room. */
#define MAX_BID_HISTORY 128U
/** Thời lượng timer nhỏ nhất, tính bằng mili giây. */
#define AUCTION_MIN_DURATION_MS UINT64_C(1000)
/** Thời lượng timer lớn nhất, tính bằng mili giây. */
#define AUCTION_MAX_DURATION_MS UINT64_C(3600000)
/** Thời lượng mặc định cho mỗi lượt sau bid hợp lệ, tính bằng mili giây. */
#define AUCTION_DEFAULT_DURATION_MS UINT64_C(120000) // 45s

/** Dung lượng participant ID tính cả byte NUL. */
#define PARTICIPANT_ID_CAPACITY 8U
/** Dung lượng session token hex tính cả byte NUL. */
#define SESSION_TOKEN_CAPACITY 33U
/** Dung lượng tên participant tính cả byte NUL. */
#define PARTICIPANT_NAME_CAPACITY 49U
/** Dung lượng room ID tính cả byte NUL. */
#define ROOM_ID_CAPACITY 8U
/** Dung lượng tên vật phẩm/room tính cả byte NUL. */
#define ROOM_NAME_CAPACITY 65U

/** Một phiên participant; token xác thực reconnect và room ID ghi membership hiện tại. */
struct participant {
    /** ID ổn định do state cấp, ví dụ P001. */
    char id[PARTICIPANT_ID_CAPACITY];
    /** Token bí mật do hệ điều hành sinh, dùng để khôi phục session. */
    char token[SESSION_TOKEN_CAPACITY];
    /** Tên hiển thị do client cung cấp hoặc server tự sinh. */
    char name[PARTICIPANT_NAME_CAPACITY];
    /** Trạng thái kết nối logic; disconnect không xóa room membership. */
    bool connected;
    /** Room hiện tại hoặc NO_ROOM; được đồng bộ với participant_ids của room. */
    char current_room_id[ROOM_ID_CAPACITY];
};

/** Một phòng/phiên đấu giá cùng membership, timer và lịch sử bid cố định. */
struct auction_room {
    /** ID room duy nhất trong auction_state. */
    char id[ROOM_ID_CAPACITY];
    /** Tên vật phẩm hiển thị trong giao diện. */
    char name[ROOM_NAME_CAPACITY];
    /** ID các participant đang thuộc room; phần tử đầu participant_count có hiệu lực. */
    char participant_ids[MAX_PARTICIPANTS_PER_ROOM][PARTICIPANT_ID_CAPACITY];
    /** Số slot participant_ids đang dùng. */
    size_t participant_count;
    /** Cờ kết thúc nghiệp vụ của room/auction. */
    bool ended;
    /** Cho biết deadline_ms đang hoạt động. */
    bool timer_active;
    /** Đã gửi cảnh báo ngưỡng 30 giây trong lượt timer hiện tại. */
    bool warning_30_sent;
    /** Đã gửi cảnh báo ngưỡng 10 giây trong lượt timer hiện tại. */
    bool warning_10_sent;
    /** Deadline theo clock monotonic, đơn vị mili giây. */
    uint64_t deadline_ms;
    /** ID phiên đấu giá bên trong room. */
    char auction_id[AUCTION_ID_CAPACITY];
    /** Trạng thái vòng đời đấu giá: chờ bid, đang chạy hoặc kết thúc. */
    enum auction_status {
        /** Chưa có bid hợp lệ bắt đầu timer. */
        AUCTION_WAITING = 0,
        /** Đã có bid và phiên đang nhận bid. */
        AUCTION_RUNNING,
        /** Phiên đã hết hạn/kết thúc. */
        AUCTION_ENDED
    } auction_status;
    /** Giá khởi điểm; cùng đơn vị tiền tệ với amount. */
    int64_t starting_price;
    /** Mức giá được chấp nhận gần nhất; cùng đơn vị tiền tệ với amount. */
    int64_t current_price;
    /** Bước tăng tối thiểu giữa hai mức bid, cùng đơn vị tiền tệ. */
    int64_t min_increment;
    /** Participant đang dẫn đầu; rỗng nếu chưa có bid. */
    char highest_bidder_id[PARTICIPANT_ID_CAPACITY];
    /** Phân biệt current_price ban đầu với giá đã được đặt hợp lệ. */
    bool has_bid;
    /** Các lần bid được chấp nhận, tối đa MAX_BID_HISTORY phần tử đầu. */
    struct bid_record {
        /** Participant đã đặt mức giá này. */
        char participant_id[PARTICIPANT_ID_CAPACITY];
        /** Giá bid được chấp nhận, cùng đơn vị với current_price. */
        int64_t amount;
        /** Thời điểm lịch của lần bid, theo time_t (không dùng cho deadline). */
        time_t timestamp;
    } bid_history[MAX_BID_HISTORY];
    /** Số record hợp lệ đang có trong bid_history. */
    size_t bid_count;
};

/** State tổng; các mảng participant và room thuộc sở hữu của struct này. */
struct auction_state {
    /** Kho participant cố định, dùng participant_count phần tử đầu. */
    struct participant participants[MAX_PARTICIPANTS];
    /** Kho room cố định, dùng room_count phần tử đầu. */
    struct auction_room rooms[MAX_AUCTION_ROOMS];
    /** Số participant đã được cấp, kể cả phiên đang disconnected. */
    size_t participant_count;
    /** Số room đã được tạo. */
    size_t room_count;
    /** Bộ đếm tạo participant ID tiếp theo. */
    uint32_t next_participant_number;
    /** Bộ đếm tạo room ID tiếp theo. */
    uint32_t next_room_number;
};

/** Kết quả các thao tác state; giá trị phân biệt lỗi nghiệp vụ và tham số. */
enum state_result {
    /** Thao tác thành công. */
    STATE_OK = 0,
    /** Con trỏ, chuỗi hoặc trạng thái đầu vào không hợp lệ. */
    STATE_INVALID_ARGUMENT,
    /** Kho participant/room/member đã đầy. */
    STATE_CAPACITY_REACHED,
    /** Participant hoặc room được yêu cầu không tồn tại. */
    STATE_NOT_FOUND,
    /** Session token không khớp participant ID. */
    STATE_TOKEN_MISMATCH,
    /** Participant đã kết nối hoặc đã có membership tương ứng. */
    STATE_ALREADY_CONNECTED,
    /** Tên room đã được dùng. */
    STATE_DUPLICATE_NAME,
    /** Participant hiện không thuộc room được yêu cầu. */
    STATE_NOT_IN_ROOM,
    /** Room ID yêu cầu không khớp room hiện tại của participant. */
    STATE_ROOM_MISMATCH,
    /** Room đã kết thúc và không nhận participant mới. */
    STATE_ROOM_ENDED,
    /** Room đã đạt giới hạn participant. */
    STATE_ROOM_FULL,
    /** Lỗi invariant hoặc tài nguyên nội bộ. */
    STATE_INTERNAL_ERROR
};

/**
 * @brief Xóa state cũ, đặt bộ đếm ID và nạp các room mặc định.
 * @param state Output: struct do caller cấp phát để khởi tạo.
 * @return Không có.
 * @pre state khác NULL và trỏ đến vùng đủ kích thước struct auction_state.
 * @ownership Caller sở hữu vùng state; hàm không cấp phát/giải phóng heap.
 * @thread_safety Không đồng bộ; chỉ gọi khi không có thao tác state đồng thời.
 */
void auction_state_init(struct auction_state *state);

/**
 * @brief Tạo participant, gán ID/token và đánh dấu session đang kết nối.
 * @param state Input/Output: state nhận participant mới.
 * @param name Input: tên hiển thị; NULL/rỗng yêu cầu tên tự sinh.
 * @param participant Output: nhận con trỏ vào mảng participant bên trong state.
 * @return STATE_OK hoặc mã lỗi state_result.
 * @pre state và participant khác NULL; name nếu có phải là chuỗi NUL hợp lệ.
 * @ownership Không cấp phát heap; con trỏ output chỉ sống cùng state.
 * @thread_safety Không đồng bộ; caller phải serialize thao tác ghi state.
 */
enum state_result participant_connect(struct auction_state *state,
                                      const char *name,
                                      struct participant **participant);
/**
 * @brief Xác thực ID/token và bật lại participant đã disconnect.
 * @param state Input/Output: state chứa session.
 * @param participant_id Input: ID session cần khôi phục.
 * @param token Input: token được cấp lúc connect.
 * @param participant Output: nhận con trỏ vào participant trong state nếu tìm thấy.
 * @return STATE_OK, STATE_ALREADY_CONNECTED hoặc mã lỗi xác thực/tra cứu.
 * @pre Các con trỏ bắt buộc khác NULL; chuỗi input NUL-terminated và hợp lệ.
 * @ownership Không cấp phát heap; participant output thuộc state.
 * @thread_safety Không đồng bộ; caller phải serialize thao tác ghi state.
 */
enum state_result participant_reconnect(struct auction_state *state,
                                        const char *participant_id,
                                        const char *token,
                                        struct participant **participant);
/**
 * @brief Đánh dấu session disconnected nhưng giữ participant và membership.
 * @param participant Input/Output: participant cần đổi cờ connected.
 * @return Không có.
 * @pre participant NULL được bỏ qua; nếu khác NULL phải còn sống.
 * @ownership Không cấp phát/giải phóng participant.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật participant.
 */
void participant_disconnect(struct participant *participant);

/**
 * @brief Tạo room đấu giá mới do server quản lý với cấu hình mặc định.
 * @param state Input/Output: state nhận room.
 * @param name Input: tên vật phẩm duy nhất và an toàn trong payload.
 * @param room Output: nhận con trỏ vào room vừa thêm trong state.
 * @return STATE_OK hoặc mã lỗi dữ liệu/trùng tên/hết sức chứa.
 * @pre Các con trỏ bắt buộc khác NULL; tên NUL-terminated.
 * @ownership Không cấp phát heap; room output thuộc state.
 * @thread_safety Không đồng bộ; chỉ server/caller đã serialize được gọi.
 */
enum state_result auction_room_create_by_server(struct auction_state *state,
                                                const char *name,
                                                struct auction_room **room);

/**
 * @brief Truy cập room theo chỉ số mảng, chỉ đọc.
 * @param state Input: state chứa room.
 * @param index Input: vị trí từ 0 đến room_count - 1.
 * @return Con trỏ const vào room hoặc NULL nếu state/index không hợp lệ.
 * @pre state còn sống.
 * @ownership Con trỏ trả về thuộc state, caller không giải phóng.
 * @thread_safety An toàn khi chỉ đọc và không có writer đồng thời.
 */
const struct auction_room *auction_room_at(const struct auction_state *state,
                                           size_t index);

/**
 * @brief Tìm room có thể cập nhật theo ID.
 * @param state Input: state cần tìm.
 * @param room_id Input: ID room dạng R theo sau bởi chữ số.
 * @return Con trỏ room mutable hoặc NULL nếu ID sai/không tồn tại.
 * @pre state và room_id còn sống; room_id NUL-terminated.
 * @ownership Con trỏ trả về thuộc state, caller không giải phóng.
 * @thread_safety Không đồng bộ; caller cần khóa/serialize khi đọc song song writer.
 */
struct auction_room *auction_room_find(struct auction_state *state,
                                       const char *room_id);
/**
 * @brief Tìm room theo ID qua giao diện chỉ đọc.
 * @param state Input: state cần tìm.
 * @param room_id Input: ID room NUL-terminated.
 * @return Con trỏ const thuộc state hoặc NULL nếu không tìm thấy.
 * @pre state còn sống.
 * @ownership Không cấp phát; caller không giải phóng con trỏ trả về.
 * @thread_safety An toàn khi chỉ đọc và không có writer đồng thời.
 */
const struct auction_room *auction_room_find_const(
    const struct auction_state *state, const char *room_id);
/**
 * @brief Thêm participant đang kết nối vào room và cập nhật hai chiều membership.
 * @param state Input/Output: state chứa participant và room.
 * @param participant Input/Output: participant được thêm, phải thuộc state.
 * @param room_id Input: room đích đang mở.
 * @return STATE_OK hoặc mã lỗi membership, trạng thái room hay sức chứa.
 * @pre Các con trỏ bắt buộc khác NULL; participant phải đang connected.
 * @ownership Không cấp phát; các bản ghi do state sở hữu.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật state.
 */
enum state_result auction_room_join(struct auction_state *state,
                                    struct participant *participant,
                                    const char *room_id);
/**
 * @brief Gỡ participant khỏi room hiện tại và đồng bộ current_room_id.
 * @param state Input/Output: state chứa participant và room.
 * @param participant Input/Output: participant rời room.
 * @param room_id Input: ID phải khớp room hiện tại của participant.
 * @return STATE_OK hoặc mã lỗi nếu session/membership/room không khớp.
 * @pre Các con trỏ bắt buộc khác NULL; participant phải thuộc state và đang kết nối.
 * @ownership Không cấp phát/giải phóng; các bản ghi do state sở hữu.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật state.
 */
enum state_result auction_room_leave(struct auction_state *state,
                                     struct participant *participant,
                                     const char *room_id);

/**
 * @brief Bắt đầu timer nếu room chưa có timer hoạt động.
 * @param room Input/Output: room nhận timer.
 * @param now_ms Input: thời điểm hiện tại theo clock monotonic, đơn vị ms.
 * @param duration_ms Input: thời lượng timer, đơn vị ms.
 * @return true nếu timer bắt đầu; false nếu room/timer/thời lượng không hợp lệ.
 * @pre room còn sống; now_ms và deadline phải cùng miền clock monotonic.
 * @ownership Không cấp phát; caller sở hữu room.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật room.
 */
bool auction_room_timer_start(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms);
/**
 * @brief Đặt lại deadline timer đang chạy và cho phép phát lại cảnh báo.
 * @param room Input/Output: room cần gia hạn.
 * @param now_ms Input: thời điểm clock monotonic hiện tại, đơn vị ms.
 * @param duration_ms Input: thời lượng mới, đơn vị ms.
 * @return true nếu deadline được đặt; false nếu room/khoảng thời gian sai hoặc tràn.
 * @pre room còn sống và đấu giá đang chạy.
 * @ownership Không cấp phát; caller sở hữu room.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật room.
 */
bool auction_room_timer_reset(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms);
/**
 * @brief Tính số mili giây còn lại tới deadline.
 * @param room Input: room cần đọc.
 * @param now_ms Input: thời điểm hiện tại cùng clock monotonic với deadline.
 * @return Số mili giây còn lại; 0 nếu timer tắt hoặc deadline đã tới.
 * @pre room còn sống.
 * @ownership Không cấp phát; không chuyển quyền sở hữu.
 * @thread_safety An toàn khi chỉ đọc và không có writer đồng thời.
 */
uint64_t auction_room_remaining_ms(const struct auction_room *room,
                                   uint64_t now_ms);
/**
 * @brief Đóng timer và đánh dấu auction kết thúc khi deadline đã qua.
 * @param room Input/Output: room được kiểm tra/cập nhật.
 * @param now_ms Input: thời điểm clock monotonic hiện tại, đơn vị ms.
 * @return true nếu vừa expire room; false nếu timer tắt hoặc chưa đến hạn.
 * @pre room còn sống và now_ms cùng clock với deadline.
 * @ownership Không cấp phát; caller sở hữu room.
 * @thread_safety Không đồng bộ; caller phải serialize cập nhật room.
 */
bool auction_room_expire(struct auction_room *room, uint64_t now_ms);

#endif

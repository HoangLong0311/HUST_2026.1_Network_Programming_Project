#include "auction.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/**
 * @function auction_get_minimum_bid: Tính mức giá thấp nhất được chấp nhận.
 * @param room: Phòng đấu giá cần truy vấn.
 * @return: Giá khởi điểm nếu chưa có lượt đặt; giá hiện tại cộng bước giá
 *          nếu đã có lượt đặt; -1 nếu tham số hoặc phép cộng không hợp lệ.
 */
int64_t auction_get_minimum_bid(const struct auction_room *room)
{
    int64_t minimum;

    if (room == NULL) {
        return -1;
    }
    /* Giá đầu tiên dùng giá khởi điểm; các lượt sau phải vượt giá hiện tại theo bước giá. */
    if (!room->has_bid) {
        return room->starting_price;
    }
    if (room->current_price > INT64_MAX - room->min_increment) {
        /* Chặn tràn số trước phép cộng để không tạo mức giá tối thiểu âm/sai. */
        return -1;
    }
    minimum = room->current_price + room->min_increment;
    return minimum;
}

/**
 * @function auction_place_bid: Kiểm tra và ghi nhận một lượt trả giá.
 * @param room: Phòng đấu giá được cập nhật.
 * @param participant_id: Mã người tham gia đặt giá.
 * @param amount: Mức giá gửi lên.
 * @param minimum_bid: Nơi nhận mức giá tối thiểu hiện hành.
 * @return: Mã kết quả phân biệt thành công, giá thấp, phiên không hoạt động,
 *          dữ liệu sai, lịch sử đầy hoặc lỗi nội bộ.
 */
enum auction_bid_result auction_place_bid(struct auction_room *room,
                                          const char *participant_id,
                                          int64_t amount,
                                          int64_t *minimum_bid)
{
    int64_t minimum;
    struct bid_record *record;
    time_t now;

    /* Phân biệt lỗi tham số với phiên không nhận bid để caller trả đúng nguyên nhân. */
    if (room == NULL || participant_id == NULL || minimum_bid == NULL ||
        (room->auction_status != AUCTION_RUNNING &&
         room->auction_status != AUCTION_WAITING) || room->ended) {
        if (minimum_bid != NULL) {
            *minimum_bid = 0;
        }
        return room != NULL &&
                       ((room->auction_status != AUCTION_RUNNING &&
                         room->auction_status != AUCTION_WAITING) ||
                        room->ended)
                   ? AUCTION_BID_NOT_ACTIVE
                   : AUCTION_BID_SERVER_ERROR;
    }
    if (amount <= 0) {
        /* Trả kèm mức tối thiểu hiện tại để client có thể sửa bid. */
        *minimum_bid = auction_get_minimum_bid(room);
        return AUCTION_BID_INVALID_AMOUNT;
    }
    minimum = auction_get_minimum_bid(room);
    if (minimum < 0) {
        *minimum_bid = 0;
        return AUCTION_BID_SERVER_ERROR;
    }
    *minimum_bid = minimum;
    /* Không ghi lịch sử hoặc đổi người dẫn đầu nếu bid thấp hơn ngưỡng hiện hành. */
    if (amount < minimum) {
        return AUCTION_BID_PRICE_TOO_LOW;
    }
    if (room->bid_count >= MAX_BID_HISTORY) {
        return AUCTION_BID_HISTORY_FULL;
    }

    /* Chỉ cập nhật giá, người dẫn đầu và lịch sử sau khi mọi kiểm tra đã qua. */
    record = &room->bid_history[room->bid_count];
    memset(record, 0, sizeof(*record));
    (void)snprintf(record->participant_id, sizeof(record->participant_id),
                   "%s", participant_id);
    record->amount = amount;
    /* Ghi timestamp và cập nhật trạng thái thắng trong cùng một lần chấp nhận bid. */
    now = time(NULL);
    record->timestamp = now;

    room->current_price = amount;
    room->has_bid = true;
    room->auction_status = AUCTION_RUNNING;
    (void)snprintf(room->highest_bidder_id,
                   sizeof(room->highest_bidder_id), "%s", participant_id);
    room->bid_count++;
    return AUCTION_BID_OK;
}

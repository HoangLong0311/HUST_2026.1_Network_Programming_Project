/**
 * @file auction.h
 * @brief API tính ngưỡng và áp dụng bid trên một auction_room.
 *
 * auction_state.h định nghĩa dữ liệu room và lịch sử bid; file này cung cấp
 * các phép nghiệp vụ đấu giá được dùng bởi server và test. State được caller
 * sở hữu, không có cấp phát động trong các API khai báo tại đây.
 */
#ifndef AUCTION_H
#define AUCTION_H

/* Cần struct room, trạng thái đấu giá và bid history do state module quản lý. */
#include "auction_state.h"

/* Dùng kiểu giá có dấu 64 bit để phát hiện/kiểm soát overflow khi cộng increment. */
#include <stdint.h>

/** Kết quả nghiệp vụ của thao tác đặt bid; các giá trị phân biệt lý do từ chối. */
enum auction_bid_result {
    /** Bid đạt ngưỡng và được ghi nhận vào room. */
    AUCTION_BID_OK = 0,
    /** Mảng lịch sử bid đã đạt MAX_BID_HISTORY. */
    AUCTION_BID_HISTORY_FULL,
    /** Số tiền không dương hoặc không hợp lệ. */
    AUCTION_BID_INVALID_AMOUNT,
    /** Room không ở trạng thái nhận bid hoặc đã kết thúc. */
    AUCTION_BID_NOT_ACTIVE,
    /** Số tiền nhỏ hơn mức tối thiểu hiện tại. */
    AUCTION_BID_PRICE_TOO_LOW,
    /** Tham số hoặc trạng thái nội bộ không thể xử lý. */
    AUCTION_BID_SERVER_ERROR
};

/**
 * @brief Tính mức bid tối thiểu hiện hành của room.
 * @param room Input: room cần truy vấn, không chuyển quyền sở hữu.
 * @return Giá khởi điểm nếu chưa có bid; giá hiện tại + increment nếu có;
 *         -1 nếu room NULL hoặc phép cộng không biểu diễn được.
 * @pre room trỏ đến struct auction_room còn hiệu lực.
 * @ownership Không cấp phát/giải phóng; room do caller quản lý.
 * @thread_safety Chỉ đọc state; caller phải tránh ghi room đồng thời.
 */
int64_t auction_get_minimum_bid(const struct auction_room *room);
/**
 * @brief Kiểm tra bid rồi cập nhật giá, leader và lịch sử nếu được chấp nhận.
 * @param room Input/Output: room được kiểm tra và có thể bị cập nhật.
 * @param participant_id Input: ID người đặt bid; chuỗi phải kết thúc NUL.
 * @param amount Input: giá bid dương, cùng đơn vị với giá room.
 * @param minimum_bid Output: mức tối thiểu hiện hành; có thể nhận 0 khi lỗi server.
 * @return Mã auction_bid_result mô tả chấp nhận hoặc nguyên nhân từ chối.
 * @pre room, participant_id và minimum_bid khác NULL; caller xác thực membership.
 * @ownership Không cấp phát/giải phóng; caller sở hữu room và buffer ID.
 * @thread_safety Không đồng bộ nội bộ; caller phải serialize thay đổi room/bid.
 */
enum auction_bid_result auction_place_bid(struct auction_room *room,
                                          const char *participant_id,
                                          int64_t amount,
                                          int64_t *minimum_bid);

#endif

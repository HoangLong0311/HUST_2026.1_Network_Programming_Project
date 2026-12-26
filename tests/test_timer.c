#include "auction.h"
#include "auction_state.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/**
 * @function test_deadline_and_one_time_expiry: Kiểm tra deadline, hết hạn đúng một lần và khóa bid sau đó.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_deadline_and_one_time_expiry(void)
{
    struct auction_state state;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(room->auction_status == AUCTION_WAITING);
    assert(!room->timer_active);
    assert(auction_room_remaining_ms(room, 1000U) == 0U);
    assert(!auction_room_expire(room, UINT64_MAX));
    assert(auction_place_bid(room, "P001", 100000, &minimum) == AUCTION_BID_OK);
    assert(room->auction_status == AUCTION_RUNNING);
    assert(room->has_bid);
    assert(auction_room_timer_start(room, 1000U, 5000U));
    assert(auction_room_remaining_ms(room, 1000U) == 5000U);
    assert(auction_room_remaining_ms(room, 5999U) == 1U);
    assert(!auction_room_expire(room, 5999U));
    assert(!room->warning_30_sent);
    assert(!room->warning_10_sent);
    assert(auction_room_remaining_ms(room, 6000U) == 0U);
    assert(auction_room_expire(room, 6000U));
    assert(room->ended && room->auction_status == AUCTION_ENDED);
    assert(room->has_bid && room->current_price == 100000);
    assert(strcmp(room->highest_bidder_id, "P001") == 0);
    assert(!auction_room_expire(room, 6000U));
    assert(!auction_room_expire(room, 7000U));
    assert(!auction_room_timer_start(room, 7000U, 1000U));
    assert(auction_place_bid(room, "P002", 110000, &minimum) ==
           AUCTION_BID_NOT_ACTIVE);
}

/**
 * @function test_each_valid_bid_resets_deadline_and_warnings: Kiểm tra bid hợp lệ gia hạn timer và bật lại cảnh báo.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_each_valid_bid_resets_deadline_and_warnings(void)
{
    struct auction_state state;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(auction_place_bid(room, "P001", 100000, &minimum) == AUCTION_BID_OK);
    assert(auction_room_timer_start(room, 100U, 5000U));
    room->warning_30_sent = true;
    room->warning_10_sent = true;

    assert(auction_place_bid(room, "P002", 110000, &minimum) == AUCTION_BID_OK);
    assert(auction_room_timer_reset(room, 2500U, 5000U));
    assert(room->deadline_ms == 7500U);
    assert(auction_room_remaining_ms(room, 2500U) == 5000U);
    assert(!room->warning_30_sent);
    assert(!room->warning_10_sent);
    assert(!auction_room_expire(room, 7499U));
    assert(auction_room_expire(room, 7500U));
    assert(room->ended && room->has_bid);
    assert(room->current_price == 110000);
    assert(strcmp(room->highest_bidder_id, "P002") == 0);
}

/**
 * @function test_rooms_without_bids_do_not_start_or_expire: Kiểm tra phòng chưa có bid không tự chạy timer.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_rooms_without_bids_do_not_start_or_expire(void)
{
    struct auction_state state;
    struct auction_room *first;
    struct auction_room *second;

    auction_state_init(&state);
    first = auction_room_find(&state, "R001");
    second = auction_room_find(&state, "R002");
    assert(first != NULL && second != NULL);
    assert(!first->timer_active && !second->timer_active);
    assert(auction_room_remaining_ms(first, UINT64_MAX) == 0U);
    assert(auction_room_remaining_ms(second, UINT64_MAX) == 0U);
    assert(!auction_room_expire(first, UINT64_MAX));
    assert(!auction_room_expire(second, UINT64_MAX));
    assert(!first->ended && !second->ended);
    assert(first->auction_status == AUCTION_WAITING);
    assert(second->auction_status == AUCTION_WAITING);
}

/**
 * @function test_invalid_duration_and_overflow: Kiểm tra thời lượng ngoài miền và phép cộng deadline tràn.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_invalid_duration_and_overflow(void)
{
    struct auction_state state;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(!auction_room_timer_start(NULL, 0U, 1000U));
    assert(!auction_room_timer_reset(NULL, 0U, 1000U));
    assert(auction_room_remaining_ms(NULL, 0U) == 0U);
    assert(!auction_room_expire(NULL, UINT64_MAX));
    assert(auction_place_bid(room, "P001", 100000, &minimum) == AUCTION_BID_OK);
    assert(!auction_room_timer_start(room, 0U, 0U));
    assert(!auction_room_timer_start(room, 0U, 999U));
    assert(!auction_room_timer_start(room, 0U, 3600001U));
    assert(!auction_room_timer_start(room, UINT64_MAX - 999U, 1000U));
    assert(!room->ended);
    assert(auction_room_timer_start(room, 0U, 3600000U));
    assert(!auction_room_timer_start(room, 10U, 1000U));
    assert(auction_room_remaining_ms(room, 10U) == 3599990U);
    assert(!auction_room_timer_reset(room, UINT64_MAX - 999U, 1000U));
}

/**
 * @function main: Chạy các kiểm tra timer đơn vị.
 * @return: 0 khi các kiểm tra hoàn tất; assertion dừng tiến trình nếu phát hiện sai lệch.
 */
int main(void)
{
    test_deadline_and_one_time_expiry();
    test_each_valid_bid_resets_deadline_and_warnings();
    test_rooms_without_bids_do_not_start_or_expire();
    test_invalid_duration_and_overflow();
    puts("auction timer tests passed");
    return 0;
}

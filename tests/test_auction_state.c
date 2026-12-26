#include "auction_state.h"
#include "auction.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/**
 * @function test_connect_disconnect_and_reconnect: Kiểm tra cấp phiên, ngắt kết nối và xác thực token reconnect.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_connect_disconnect_and_reconnect(void)
{
    struct auction_state state;
    struct participant *alice;
    struct participant *bob;
    struct participant *reconnected;
    char alice_id[PARTICIPANT_ID_CAPACITY];
    char alice_token[SESSION_TOKEN_CAPACITY];

    auction_state_init(&state);

    assert(participant_connect(&state, "Alice|Mallory", &alice) ==
           STATE_INVALID_ARGUMENT);
    assert(participant_connect(&state, "Alice", &alice) == STATE_OK);
    assert(strcmp(alice->id, "P001") == 0);
    assert(strcmp(alice->name, "Alice") == 0);
    assert(alice->connected);
    assert(strlen(alice->token) == SESSION_TOKEN_CAPACITY - 1U);

    assert(participant_connect(&state, "Bob", &bob) == STATE_OK);
    assert(strcmp(bob->id, "P002") == 0);
    assert(strcmp(alice->token, bob->token) != 0);

    (void)snprintf(alice_id, sizeof(alice_id), "%s", alice->id);
    (void)snprintf(alice_token, sizeof(alice_token), "%s", alice->token);

    assert(participant_reconnect(&state, alice_id, alice_token, &reconnected) ==
           STATE_ALREADY_CONNECTED);
    assert(reconnected == alice);

    participant_disconnect(alice);
    assert(!alice->connected);
    assert(participant_reconnect(&state, "P999", alice_token, &reconnected) ==
           STATE_NOT_FOUND);
    assert(participant_reconnect(&state, alice_id, "bad-token", &reconnected) ==
           STATE_TOKEN_MISMATCH);
    assert(participant_reconnect(&state, alice_id, alice_token, &reconnected) ==
           STATE_OK);
    assert(reconnected == alice);
    assert(reconnected->connected);
    assert(strcmp(reconnected->name, "Alice") == 0);
    assert(strcmp(reconnected->token, alice_token) == 0);
}

/**
 * @function test_multiple_rooms_are_managed_in_memory: Kiểm tra tạo phòng, mã phòng tăng dần và chặn tên trùng.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_multiple_rooms_are_managed_in_memory(void)
{
    struct auction_state state;
    struct auction_room *room;
    const struct auction_room *first_room;

    auction_state_init(&state);
    assert(state.room_count == 2U);
    first_room = auction_room_at(&state, 0U);
    assert(first_room != NULL);
    assert(strcmp(first_room->id, "R001") == 0);

    assert(auction_room_create_by_server(&state, "Sunday Auction", &room) ==
           STATE_OK);
    assert(state.room_count == 3U);
    assert(strcmp(room->id, "R003") == 0);
    assert(strcmp(room->name, "Sunday Auction") == 0);

    assert(auction_room_create_by_server(&state, "Sunday Auction", &room) ==
           STATE_DUPLICATE_NAME);
    assert(auction_room_create_by_server(&state, "", &room) ==
           STATE_INVALID_ARGUMENT);

    assert(auction_room_create_by_server(&state, "Server Room", &room) ==
           STATE_OK);
    assert(strcmp(room->id, "R004") == 0);
}

/**
 * @function test_join_leave_membership: Kiểm tra quyền tham gia, rời phòng và giới hạn thành viên.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_join_leave_membership(void)
{
    struct auction_state state;
    struct participant *alice;
    struct participant *bob;
    struct participant *carol;
    struct auction_room *room1;
    struct auction_room *room2;

    auction_state_init(&state);
    assert(participant_connect(&state, "Alice", &alice) == STATE_OK);
    assert(participant_connect(&state, "Bob", &bob) == STATE_OK);
    room1 = auction_room_find(&state, "R001");
    room2 = auction_room_find(&state, "R002");
    assert(room1 != NULL && room2 != NULL);
    assert(room1->auction_status == AUCTION_WAITING && !room1->timer_active);
    assert(room2->auction_status == AUCTION_WAITING && !room2->timer_active);

    assert(strcmp(alice->current_room_id, NO_ROOM) == 0);
    assert(auction_room_join(&state, alice, "R001") == STATE_OK);
    assert(room1->participant_count == 1U);
    assert(strcmp(room1->participant_ids[0], "P001") == 0);
    assert(strcmp(alice->current_room_id, "R001") == 0);

    assert(auction_room_join(&state, alice, "R002") ==
           STATE_ALREADY_CONNECTED);
    assert(strcmp(alice->current_room_id, "R001") == 0);
    assert(auction_room_join(&state, bob, "R001") == STATE_OK);
    assert(room1->participant_count == 2U);

    assert(auction_room_join(&state, alice, "R999") == STATE_NOT_FOUND);
    assert(participant_connect(&state, "Carol", &carol) == STATE_OK);
    room2->ended = true;
    assert(auction_room_join(&state, carol, "R002") == STATE_ROOM_ENDED);

    assert(auction_room_leave(&state, alice, "R002") ==
           STATE_ROOM_MISMATCH);
    assert(strcmp(alice->current_room_id, "R001") == 0);
    assert(auction_room_leave(&state, alice, "R001") == STATE_OK);
    assert(room1->participant_count == 1U);
    assert(strcmp(alice->current_room_id, NO_ROOM) == 0);
    assert(auction_room_leave(&state, alice, "R001") == STATE_NOT_IN_ROOM);

    participant_disconnect(bob);
    assert(room1->participant_count == 1U);
    assert(strcmp(bob->current_room_id, "R001") == 0);

    room1->participant_count = MAX_PARTICIPANTS_PER_ROOM;
    assert(auction_room_join(&state, alice, "R001") == STATE_ROOM_FULL);
}

/**
 * @function test_join_new_room_after_auction_ends: Kiểm tra chuyển phòng sau khi phiên cũ kết thúc.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_join_new_room_after_auction_ends(void)
{
    struct auction_state state;
    struct participant *alice;
    struct auction_room *ended_room;
    struct auction_room *new_room;

    auction_state_init(&state);
    assert(participant_connect(&state, "Alice", &alice) == STATE_OK);
    ended_room = auction_room_find(&state, "R001");
    assert(ended_room != NULL);
    assert(auction_room_create_by_server(&state, "New Room", &new_room) ==
           STATE_OK);
    assert(new_room->auction_status == AUCTION_WAITING);
    assert(!new_room->timer_active);
    assert(auction_room_join(&state, alice, ended_room->id) == STATE_OK);

    ended_room->ended = true;
    ended_room->auction_status = AUCTION_ENDED;
    ended_room->has_bid = true;
    ended_room->current_price = 120000;
    (void)snprintf(ended_room->highest_bidder_id,
                   sizeof(ended_room->highest_bidder_id), "%s", alice->id);

    new_room->participant_count = MAX_PARTICIPANTS_PER_ROOM;
    assert(auction_room_join(&state, alice, new_room->id) == STATE_ROOM_FULL);
    assert(strcmp(alice->current_room_id, ended_room->id) == 0);
    assert(ended_room->participant_count == 1U);

    new_room->participant_count = 0U;
    assert(auction_room_join(&state, alice, new_room->id) == STATE_OK);
    assert(strcmp(alice->current_room_id, new_room->id) == 0);
    assert(ended_room->participant_count == 0U);
    assert(new_room->participant_count == 1U);
    assert(ended_room->has_bid);
    assert(ended_room->current_price == 120000);
    assert(strcmp(ended_room->highest_bidder_id, alice->id) == 0);
}

/**
 * @function test_auction_bids: Kiểm tra giá tối thiểu, người dẫn đầu và từ chối bid sai/trên phiên kết thúc.
 * @return: Không có; các assertion sẽ dừng bài test khi điều kiện sai.
 */
static void test_auction_bids(void)
{
    struct auction_state state;
    struct participant *alice;
    struct participant *bob;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    assert(participant_connect(&state, "Alice", &alice) == STATE_OK);
    assert(participant_connect(&state, "Bob", &bob) == STATE_OK);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(auction_room_join(&state, alice, "R001") == STATE_OK);
    assert(auction_room_join(&state, bob, "R001") == STATE_OK);

    assert(auction_place_bid(room, alice->id, 100000, &minimum) ==
           AUCTION_BID_OK);
    assert(room->current_price == 100000);
    assert(strcmp(room->highest_bidder_id, "P001") == 0);
    assert(room->bid_count == 1U);

    assert(auction_place_bid(room, bob->id, 109999, &minimum) ==
           AUCTION_BID_PRICE_TOO_LOW);
    assert(minimum == 110000);
    assert(room->current_price == 100000);
    assert(room->bid_count == 1U);

    assert(auction_place_bid(room, bob->id, 160000, &minimum) ==
           AUCTION_BID_OK);
    assert(room->current_price == 160000);
    assert(strcmp(room->highest_bidder_id, "P002") == 0);
    assert(room->bid_count == 2U);

    assert(auction_place_bid(room, alice->id, 0, &minimum) ==
           AUCTION_BID_INVALID_AMOUNT);
    assert(auction_place_bid(room, alice->id, -100, &minimum) ==
           AUCTION_BID_INVALID_AMOUNT);

    room->auction_status = AUCTION_ENDED;
    room->ended = true;
    assert(auction_place_bid(room, alice->id, 170000, &minimum) ==
           AUCTION_BID_NOT_ACTIVE);
}

/**
 * @function main: Chạy các kiểm tra trạng thái phiên, phòng và bid.
 * @return: 0 khi các kiểm tra hoàn tất; assertion dừng tiến trình nếu phát hiện sai lệch.
 */
int main(void)
{
    test_connect_disconnect_and_reconnect();
    test_multiple_rooms_are_managed_in_memory();
    test_join_leave_membership();
    test_join_new_room_after_auction_ends();
    test_auction_bids();
    puts("auction state tests passed");
    return 0;
}

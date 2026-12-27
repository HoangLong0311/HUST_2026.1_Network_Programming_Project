/**
 * @file common.h
 * @brief Hằng số và mã message dùng chung giữa client, server và protocol.
 *
 * File này xác định cổng mặc định, nhận diện phiên bản frame và các message type.
 * protocol.h dùng các giá trị này để đóng/mở gói; client và server dùng cùng enum
 * để diễn giải request, response và notification.
 */
#ifndef COMMON_H
#define COMMON_H

/* Kiểu kích thước và số nguyên có độ rộng cố định dùng trong wire protocol. */
#include <stddef.h>
#include <stdint.h>

/** Cổng TCP mặc định khi chương trình không nhận cổng từ dòng lệnh. */
#define SERVER_PORT 8080
/** Magic 16 bit ('AU') giúp phát hiện frame không thuộc giao thức này. */
#define PROTOCOL_MAGIC 0x4155U
/** Phiên bản wire protocol hiện được client và server hỗ trợ. */
#define PROTOCOL_VERSION 1U
/** Kích thước header frame cố định, tính bằng byte. */
#define PROTOCOL_HEADER_SIZE 16U
/** Payload tối đa của một frame, tính bằng byte. */
#define PROTOCOL_MAX_PAYLOAD 4096U

/** Các mã message truyền trong trường type của header Protocol V1. */
enum message_type {
    /** Client xin tạo participant session mới. */
    MSG_CONNECT = 0x01,
    /** Server trả participant ID và session token. */
    MSG_CONNECT_RESULT = 0x02,
    /** Client xin khôi phục session bằng ID và token. */
    MSG_RECONNECT = 0x03,
    /** Server trả kết quả khôi phục session. */
    MSG_RECONNECT_RESULT = 0x04,
    /** Client xin danh sách vật phẩm/phòng. */
    MSG_LIST_ROOMS = 0x05,
    /** Server trả danh sách vật phẩm/phòng. */
    MSG_ROOM_LIST = 0x06,
    /** Request tạo phòng từ client; server hiện từ chối quyền này. */
    MSG_CREATE_ROOM = 0x07,
    /** Mã response dành cho thao tác tạo phòng. */
    MSG_CREATE_ROOM_RESULT = 0x08,
    /** Client xin tham gia phòng theo room ID. */
    MSG_JOIN_ROOM = 0x09,
    /** Kết quả tham gia phòng. */
    MSG_JOIN_RESULT = 0x0A,
    /** Client xin rời phòng theo room ID. */
    MSG_LEAVE_ROOM = 0x0B,
    /** Kết quả rời phòng. */
    MSG_LEAVE_RESULT = 0x0C,
    /** Client truy vấn thông tin thành viên/trạng thái phòng. */
    MSG_GET_ROOM_STATE = 0x0D,
    /** Server trả snapshot thông tin phòng. */
    MSG_ROOM_STATE = 0x0E,
    /** Notification cập nhật thời gian còn lại, không gắn request. */
    MSG_TIME_UPDATE = 0x10,
    /** Notification cảnh báo gần hết giờ, không gắn request. */
    MSG_TIME_WARNING = 0x11,
    /** Notification kết quả cuối của phiên đấu giá. */
    MSG_AUCTION_RESULT = 0x13,
    /** Client gửi mức giá cho phòng/phiên đấu giá. */
    MSG_PLACE_BID = 0x15,
    /** Kết quả chấp nhận hoặc từ chối một bid. */
    MSG_BID_RESULT = 0x16,
    /** Notification thay đổi giá dẫn đầu. */
    MSG_BID_UPDATE = 0x17,
    /** Client truy vấn phòng hiện tại của session. */
    MSG_GET_SESSION_STATE = 0x18,
    /** Server trả trạng thái session và room ID hiện tại. */
    MSG_SESSION_STATE = 0x19,
    /** Client truy vấn snapshot phiên đấu giá của một phòng. */
    MSG_GET_AUCTION_STATE = 0x1A,
    /** Server trả giá, leader, timer và cấu hình đấu giá. */
    MSG_AUCTION_STATE = 0x1B,
    /** Response lỗi chung chứa mã lỗi dạng payload. */
    MSG_ERROR = 0x14
};

#endif

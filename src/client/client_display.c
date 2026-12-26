#include "client_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @function split_payload_fields: Tách payload tại dấu '|' thành các trường.
 * @param text: Chuỗi payload bị sửa tại vị trí dấu phân cách.
 * @param fields: Mảng nhận con trỏ đến các trường.
 * @param capacity: Số phần tử tối đa của mảng.
 * @return: Số trường tách được; capacity + 1 nếu payload vượt sức chứa.
 */
static size_t split_payload_fields(char *text, char **fields, size_t capacity)
{
    size_t count = 0;
    char *cursor;

    if (capacity == 0U) {
        return 0U;
    }
    /* Tách tại chỗ để các nhánh formatter tham chiếu trực tiếp từng trường. */
    fields[count++] = text;
    for (cursor = text; *cursor != '\0'; cursor++) {
        /* Nếu quá sức chứa, báo riêng để caller không dùng danh sách thiếu trường. */
        if (*cursor == '|') {
            *cursor = '\0';
            if (count == capacity) {
                return capacity + 1U;
            }
            fields[count++] = cursor + 1;
        }
    }
    return count;
}

/**
 * @function print_money_text: Định dạng chuỗi số tiền với dấu phân cách hàng nghìn.
 * @param amount: Chuỗi số nguyên có thể có dấu âm.
 * @return: Không có.
 */
static void print_money_text(const char *amount)
{
    size_t length = strlen(amount);
    size_t index = amount[0] == '-' ? 1U : 0U;

    if (index != 0U) {
        putchar('-');
    }
    /* Dấu chấm được chèn mỗi ba chữ số tính từ phải để nhóm hàng nghìn. */
    for (; index < length; index++) {
        putchar(amount[index]);
        if (index + 1U < length && (length - index - 1U) % 3U == 0U) {
            putchar('.');
        }
    }
    printf(" VND");
}

/**
 * @function print_remaining_ms: Chuyển mili giây thành phút:giây để hiển thị.
 * @param value: Chuỗi số mili giây cần đọc.
 * @return: Không có; hiển thị giá trị hoặc trạng thái không rõ nếu dữ liệu sai.
 */
static void print_remaining_ms(const char *value)
{
    char *end;
    unsigned long long milliseconds;
    unsigned long long seconds;

    errno = 0;
    milliseconds = strtoull(value, &end, 10);
    /* Không định dạng dữ liệu số sai thành một thời lượng có vẻ hợp lệ. */
    if (errno == ERANGE || end == value || *end != '\0') {
        printf("khong ro");
        return;
    }
    seconds = milliseconds / 1000U + (milliseconds % 1000U != 0U);
    printf("%02llu:%02llu", seconds / 60U, seconds % 60U);
}

/**
 * @function print_room_list: Duyệt payload nhiều dòng và trình bày danh sách vật phẩm.
 * @param payload: Payload danh sách, mỗi dòng có mã và tên phân cách bằng '|'.
 * @return: Không có.
 */
static void print_room_list(char *payload)
{
    char *line = payload;

    printf("\n** DANH SACH VAT PHAM **\n");
    printf("  %-12s  %-30s\n", "MA VAT PHAM", "TEN VAT PHAM");
    /* Mỗi dòng payload đại diện một vật phẩm; cắt newline và delimiter tại chỗ. */
    while (*line != '\0') {
        char *line_end = strchr(line, '\n');
        char *separator;

        if (line_end != NULL) {
            *line_end = '\0';
        }
        separator = strchr(line, '|');
        if (separator != NULL) {
            *separator = '\0';
            printf("  %-12.8s  %-30.30s\n", line, separator + 1);
        }
        if (line_end == NULL) {
            break;
        }
        line = line_end + 1;
    }
    if (payload[0] == '\0') {
        printf("  Chua co phong nao.\n");
    }
}

/**
 * @function client_print_payload: Phân tích trường theo loại message và trình bày kết quả.
 * @param message: Frame nhận từ server.
 * @return: Không có; cập nhật tên vật phẩm hiện tại khi nhận ROOM_STATE hợp lệ.
 */
void client_print_payload(const struct message *message)
{
    char text[PROTOCOL_MAX_PAYLOAD + 1U];
    char *fields[10];
    size_t count;

    memcpy(text, message->payload, message->header.payload_length);
    text[message->header.payload_length] = '\0';

    /* Chọn formatter theo message type vì cấu trúc trường khác nhau giữa loại. */
    if (message->header.type == MSG_ROOM_LIST) {
        print_room_list(text);
        return;
    }
    if (message->header.type == MSG_CONNECT_RESULT ||
        message->header.type == MSG_RECONNECT_RESULT ||
        message->header.type == MSG_SESSION_STATE ||
        message->header.type == MSG_ROOM_STATE ||
        message->header.type == MSG_AUCTION_STATE ||
        message->header.type == MSG_BID_UPDATE ||
        message->header.type == MSG_BID_RESULT ||
        message->header.type == MSG_TIME_UPDATE ||
        message->header.type == MSG_TIME_WARNING ||
        message->header.type == MSG_AUCTION_RESULT) {
        count = split_payload_fields(text, fields,
                                     sizeof(fields) / sizeof(fields[0]));
    } else {
        count = 0U;
    }
    if ((message->header.type == MSG_CONNECT_RESULT ||
         message->header.type == MSG_RECONNECT_RESULT) && count == 3U &&
        strcmp(fields[0], "OK") == 0) {
        printf("\nDa ket noi voi participant %s\n", fields[1]);
        printf("Session token de ket noi lai: %s\n", fields[2]);
        printf("Hay luu token nay cho den khi ket thuc demo.\n");
        return;
    }
    if (message->header.type == MSG_SESSION_STATE && count == 2U &&
        strcmp(fields[0], "OK") == 0) {
        if (strcmp(fields[1], NO_ROOM) == 0) {
            printf("\nHien tai ban chua tham gia phien dau gia nao.\n");
        } else {
            printf("\nDa khoi phuc phong hien tai: %s\n", fields[1]);
        }
        return;
    }
    if (message->header.type == MSG_ROOM_STATE && count == 5U) {
        /* Chỉ cập nhật tên vật phẩm khi snapshot thuộc phòng client đang theo dõi. */
        if (strcmp(fields[0], current_room_id) == 0) {
            (void)snprintf(current_item_name, sizeof(current_item_name),
                           "%s", fields[1]);
        }
        printf("\n** THONG TIN VAT PHAM **\n");
        printf("Vat pham: %s (ma %s)\nTrang thai: %s\n",
               fields[1], fields[0], strcmp(fields[2], "ENDED") == 0
                                      ? "DA KET THUC" : "DANG MO");
        printf("So nguoi tham gia: %s\nThanh vien: %s\n",
               fields[4], fields[3][0] == '\0' ? "chua co" : fields[3]);
        return;
    }
    if (message->header.type == MSG_AUCTION_STATE && count == 9U) {
        printf("\n** THONG TIN DAU GIA **\n");
        printf("Vat pham: %s\nMa vat pham: %s\nMa phien: %s\n\n",
               current_item_name[0] == '\0' ? "chua ro ten" : current_item_name,
               fields[0], fields[1]);
        printf("Trang thai: %s\n\n", fields[2]);
        printf("Gia hien tai: ");
        print_money_text(fields[3]);
        printf("\nGia khoi diem: ");
        print_money_text(fields[6]);
        printf("\nBuoc gia toi thieu: ");
        print_money_text(fields[7]);
        printf("\nGia toi thieu tiep theo: ");
        {
            char *end_current;
            char *end_increment;
            int64_t current = strtoll(fields[3], &end_current, 10);
            int64_t increment = strtoll(fields[7], &end_increment, 10);
            int64_t minimum_value;
            char minimum[64];

            /* Client chỉ trình bày ngưỡng; server vẫn là nơi xác nhận bid cuối cùng. */
            if (*end_current == '\0' && *end_increment == '\0' &&
                current <= INT64_MAX - increment &&
                strcmp(fields[2], "ENDED") != 0) {
                minimum_value = strcmp(fields[4], NO_ROOM) == 0
                                    ? (int64_t)strtoll(fields[6], NULL, 10)
                                    : current + increment;
                (void)snprintf(minimum, sizeof(minimum), "%" PRId64,
                               minimum_value);
                print_money_text(minimum);
            } else if (strcmp(fields[2], "ENDED") == 0) {
                printf("phien da ket thuc");
            } else {
                printf("khong ro");
            }
        }
        printf("\n\nNguoi dan dau: %s\nSo luot dat gia: %s\n",
               strcmp(fields[4], NO_ROOM) == 0 ? "chua co" : fields[4],
               fields[8]);
        printf("Thoi gian con lai: ");
        print_remaining_ms(fields[5]);
        printf("\n");
        return;
    }
    if (message->header.type == MSG_BID_UPDATE && count == 4U) {
        printf("\nCap nhat gia vat pham %s: ",
               current_item_name[0] == '\0' ? fields[0] : current_item_name);
        print_money_text(fields[2]);
        printf(" | dan dau: %s\n", fields[3]);
        return;
    }
    if (message->header.type == MSG_BID_RESULT && count >= 2U) {
        if (strcmp(fields[0], "OK") == 0 && count == 3U) {
            printf("\nDat gia thanh cong tai vat pham %s: ",
                   current_item_name[0] == '\0' ? fields[1] : current_item_name);
            print_money_text(fields[2]);
            printf("\n");
        } else if (strcmp(fields[0], "FAIL") == 0 && count == 3U &&
                   strcmp(fields[1], "PRICE_TOO_LOW") == 0) {
            printf("\nGia chua du cao. Gia toi thieu la ");
            print_money_text(fields[2]);
            printf("\n");
        } else if (strcmp(fields[0], "FAIL") == 0) {
            printf("\nDat gia that bai: %s\n", fields[1]);
        } else {
            printf("%s\n", text);
        }
        return;
    }
    if (message->header.type == MSG_TIME_UPDATE && count == 3U) {
        printf("\nVat pham %s con ",
               current_item_name[0] == '\0' ? fields[0] : current_item_name);
        print_remaining_ms(fields[2]);
        printf("\n");
        return;
    }
    if (message->header.type == MSG_TIME_WARNING && count == 3U) {
        printf("\nCanh bao: vat pham %s con %s giay!\n",
               current_item_name[0] == '\0' ? fields[0] : current_item_name,
               fields[2]);
        return;
    }
    if (message->header.type == MSG_AUCTION_RESULT && count >= 3U) {
        if (strcmp(fields[2], "SOLD") == 0 && count == 5U) {
            printf("\nKet thuc vat pham %s: nguoi thang %s, gia ",
                   current_item_name[0] == '\0' ? fields[0] : current_item_name,
                   fields[3]);
            print_money_text(fields[4]);
            printf("\n");
        } else {
            printf("\nKet thuc vat pham %s: khong co bid hop le.\n",
                   current_item_name[0] == '\0' ? fields[0] : current_item_name);
        }
        return;
    }
    printf("%s\n", text);
}


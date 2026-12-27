#include "server_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct logger server_logger;
struct client_connection *active_clients;
size_t *active_client_count;
uint64_t auction_duration_ms = AUCTION_DEFAULT_DURATION_MS;

/**
 * @function parse_port: Đọc và kiểm tra cổng TCP từ tham số dòng lệnh.
 * @param value: Chuỗi cổng dạng thập phân.
 * @param port: Nơi nhận giá trị cổng hợp lệ.
 * @return: 0 nếu chuyển đổi thành công, -1 nếu chuỗi hoặc miền giá trị sai.
 */
static int parse_port(const char *value, uint16_t *port)
{
    char *end;
    unsigned long parsed_port;

    /* Đòi chuỗi được tiêu thụ hết để không âm thầm chấp nhận hậu tố sai. */
    errno = 0;
    parsed_port = strtoul(value, &end, 10);
    if (errno != 0 || value == end || *end != '\0' ||
        parsed_port > UINT16_MAX) {
        return -1;
    }
    *port = (uint16_t)parsed_port;
    return 0;
}

/**
 * @function parse_duration: Kiểm tra thời lượng đấu giá nhập từ dòng lệnh.
 * @param value: Chuỗi mili giây chỉ gồm chữ số.
 * @param duration: Nơi nhận thời lượng trong giới hạn cấu hình.
 * @return: 0 nếu hợp lệ, -1 nếu sai cú pháp hoặc ngoài giới hạn.
 */
static int parse_duration(const char *value, uint64_t *duration)
{
    const char *digit;
    char *end;
    unsigned long long parsed;

    /* Thời lượng chỉ nhận chữ số thập phân, không nhận dấu hay khoảng trắng. */
    if (value == NULL || *value == '\0') {
        return -1;
    }
    for (digit = value; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9') {
            return -1;
        }
    }
    /* Giới hạn nghiệp vụ và ERANGE đều được kiểm tra trước khi lưu duration. */
    errno = 0;
    parsed = strtoull(value, &end, 10);
    if (errno == ERANGE || *end != '\0' ||
        parsed < AUCTION_MIN_DURATION_MS || parsed > AUCTION_MAX_DURATION_MS) {
        return -1;
    }
    *duration = (uint64_t)parsed;
    return 0;
}

/**
 * @function print_server_menu: Hiển thị lựa chọn quản trị server trên terminal.
 * @return: Không có.
 */
static void print_server_menu(void)
{
    printf("\n** QUAN TRI DAU GIA **\n");
    printf("  1. Them vat pham dau gia\n");
    printf("  2. Xem danh sach vat pham\n");
    printf("  3. Dung server\n");
    printf("Lua chon: ");
    fflush(stdout);
}

/**
 * @function print_server_room_list: Hiển thị mã, tên và trạng thái các vật phẩm.
 * @param state: Trạng thái chứa danh sách phòng.
 * @return: Không có.
 */
static void print_server_room_list(const struct auction_state *state)
{
    size_t index;

    printf("\n** DANH SACH VAT PHAM **\n");
    printf("  %-12s  %-30s  %-12s  %-8s\n",
           "MA VAT PHAM", "TEN VAT PHAM", "TRANG THAI", "THANH VIEN");
    for (index = 0; index < state->room_count; index++) {
        const struct auction_room *room = &state->rooms[index];

        printf("  %-12.8s  %-30.30s  %-12s  %-8zu\n",
               room->id, room->name,
               room->ended ? "DA KET THUC" : "DANG MO",
               room->participant_count);
    }
    if (state->room_count == 0U) {
        printf("  Chua co phong nao.\n");
    }
    printf("\n");
}

/**
 * @function server_room_name_valid: Kiểm tra tên vật phẩm nhập tại terminal.
 * @param name: Chuỗi tên cần xác thực.
 * @return: 1 nếu tên không rỗng, vừa bộ đệm và an toàn cho payload; nếu không thì 0.
 */
static int server_room_name_valid(const char *name)
{
    size_t index;

    /* Tên được nhúng vào payload phân cách nên cấm byte điều khiển và '|'. */
    if (name == NULL || name[0] == '\0') {
        return 0;
    }
    if (strlen(name) >= ROOM_NAME_CAPACITY) {
        return 0;
    }
    for (index = 0; name[index] != '\0'; index++) {
        unsigned char byte = (unsigned char)name[index];
        if (byte < 0x20U || byte > 0x7eU || byte == '|') {
            return 0;
        }
    }
    return 1;
}

/**
 * @function main: Khởi tạo server và chạy vòng lặp poll cho socket, timer, terminal.
 * @param argc: Số lượng đối số dòng lệnh.
 * @param argv: Đối số gồm cổng tùy chọn và thời lượng đấu giá tùy chọn.
 * @return: EXIT_FAILURE nếu khởi tạo/vòng lặp lỗi; sau khi thoát vòng lặp hiện trả EXIT_FAILURE.
 */
int main(int argc, char *argv[])
{
    int server_fd;
    int option = 1;
    struct pollfd poll_fds[MAX_CLIENTS + 2U];
    struct client_connection clients[MAX_CLIENTS] = {0};
    size_t client_count = 0;
    uint16_t server_port = SERVER_PORT;
    struct auction_state state;
    struct sockaddr_in server_address;
    char server_input[ROOM_NAME_CAPACITY + 32U];
    size_t server_input_length = 0;
    int server_create_mode = 0;
    int server_exit = 0;

    /* Đọc cấu hình trước khi mở tài nguyên để lỗi tham số thoát gọn. */
    if (argc > 3 || (argc >= 2 && parse_port(argv[1], &server_port) != 0) ||
        (argc == 3 && parse_duration(argv[2], &auction_duration_ms) != 0)) {
        fprintf(stderr, "Su dung: %s [port [duration_ms]]\n", argv[0]);
        return EXIT_FAILURE;
    }

    if (logger_open(&server_logger, "auction.log", "SERVER") != 0) {
        perror("auction.log");
        return EXIT_FAILURE;
    }
    /* Một client đóng socket không được làm SIGPIPE kết thúc toàn server. */
    signal(SIGPIPE, SIG_IGN);
    auction_state_init(&state);
    active_clients = clients;
    active_client_count = &client_count;

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        logger_close(&server_logger);
        return EXIT_FAILURE;
    }
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &option,
                   sizeof(option)) < 0) {
        perror("setsockopt");
        close(server_fd);
        logger_close(&server_logger);
        return server_exit ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    /* Nonblocking cho phép poll phục vụ nhiều client mà không chờ một socket. */
    if (fcntl(server_fd, F_SETFL, O_NONBLOCK) < 0) {
        perror("fcntl");
        close(server_fd);
        logger_close(&server_logger);
        return EXIT_FAILURE;
    }

    memset(&server_address, 0, sizeof(server_address));
    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = htonl(INADDR_ANY);
    server_address.sin_port = htons(server_port);
    if (bind(server_fd, (struct sockaddr *)&server_address,
             sizeof(server_address)) < 0 ||
        listen(server_fd, 5) < 0) {
        perror("bind/listen");
        close(server_fd);
        logger_close(&server_logger);
        return EXIT_FAILURE;
    }

    {
        socklen_t address_length = sizeof(server_address);

        if (getsockname(server_fd, (struct sockaddr *)&server_address,
                        &address_length) < 0) {
            perror("getsockname");
            close(server_fd);
            logger_close(&server_logger);
            return EXIT_FAILURE;
        }
        server_port = ntohs(server_address.sin_port);
    }

    printf("Server dang lang nghe tai port %u...\n",
           (unsigned int)server_port);
    printf("Thoi luong moi luot sau bid hop le: %" PRIu64 " giay\n",
           auction_duration_ms / 1000U);
    fflush(stdout);
    print_server_menu();
    /* Một vòng lặp duy nhất sở hữu state, timer và I/O để serialize các bid. */
    for (;;) {
        size_t index;
        int ready;
        uint64_t now;
        if (server_exit) {
            break;
        }

        if (monotonic_ms(&now) != 0) {
            perror("clock_gettime");
            break;
        }
        /* Timer được kiểm tra cả khi không có message mới từ client. */
        process_timers(&state, now, clients, client_count);

        poll_fds[0].fd = server_fd;
        poll_fds[0].events = POLLIN;
        poll_fds[0].revents = 0;
        poll_fds[1].fd = STDIN_FILENO;
        poll_fds[1].events = POLLIN;
        poll_fds[1].revents = 0;
        for (index = 0; index < client_count; index++) {
            poll_fds[index + 2U].fd = clients[index].socket_fd;
            poll_fds[index + 2U].events = clients[index].input_closed ? 0 : POLLIN;
            if (clients[index].output_offset < clients[index].output_length) {
                poll_fds[index + 2U].events |= POLLOUT;
            }
            poll_fds[index + 2U].revents = 0;
        }

        ready = poll(poll_fds, client_count + 2U, 250);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            break;
        }

        /* Duyệt ngược để có thể xóa client bằng cách thay với phần tử cuối. */
        for (index = client_count; index > 0; index--) {
            size_t client_index = index - 1U;
            struct client_connection *client = &clients[client_index];
            short events = poll_fds[client_index + 2U].revents;
            int drop = client->output_failed || (events & (POLLERR | POLLNVAL));

            /* Các timeout giải phóng socket chưa xác thực hoặc frame bị treo. */
            if (!drop && client->participant == NULL &&
                now >= client->connected_ms &&
                now - client->connected_ms >= AUTH_TIMEOUT_MS) {
                logger_event(&server_logger, "WARN",
                             "unauthenticated client timed out; closing");
                drop = 1;
            }
            if (!drop && client->input_length != 0U &&
                now >= client->input_started_ms &&
                now - client->input_started_ms >= INPUT_STALL_TIMEOUT_MS) {
                logger_event(&server_logger, "WARN",
                             "incomplete client frame timed out; closing");
                drop = 1;
            }

            if (!drop && client->output_offset < client->output_length &&
                monotonic_ms(&now) == 0 && now >= client->output_progress_ms &&
                now - client->output_progress_ms >= OUTPUT_STALL_TIMEOUT_MS) {
                logger_event(&server_logger, "WARN", "client output stalled; closing");
                drop = 1;
            }

            /* Xử lý đọc trước ghi; handler có thể vừa xếp response vào output queue. */
            if (!drop && !client->input_closed && (events & (POLLIN | POLLHUP))) {
                int result = read_client(client, &state, clients, client_count);
                if (result < 0) {
                    drop = 1;
                } else if (result > 0) {
                    client->input_closed = 1;
                }
            }
            if (!drop && client->output_offset < client->output_length &&
                (events & (POLLOUT | POLLHUP))) {
                drop = write_client(client) != 0;
            }
            if (client->output_failed ||
                (client->input_closed && client->output_offset == client->output_length)) {
                drop = 1;
            }
            /* Swap-delete giữ mảng client gọn mà không cần dịch toàn bộ phần đuôi. */
            if (drop) {
                close_client(client);
                clients[client_index] = clients[client_count - 1U];
                client_count--;
            }
        }

        if (poll_fds[1].revents & POLLIN) {
            char input_chunk[128];
            ssize_t received = read(STDIN_FILENO, input_chunk,
                                    sizeof(input_chunk));
            if (received > 0) {
                ssize_t byte_index;
                for (byte_index = 0; byte_index < received; byte_index++) {
                    char byte = input_chunk[byte_index];
                    /* Terminal có thể trả dòng thành nhiều chunk; tích lũy tới CR/LF. */
                    if (byte != '\n' && byte != '\r') {
                        if (server_input_length + 1U < sizeof(server_input)) {
                            server_input[server_input_length++] = byte;
                        }
                        continue;
                    }

                    size_t end = server_input_length;
                    while (end > 0U &&
                           (server_input[end - 1U] == ' ' ||
                            server_input[end - 1U] == '\t')) {
                        end--;
                    }
                    server_input[end] = '\0';

                    /* Menu chỉ đổi state server; người tham gia không tạo phòng qua mạng. */
                    if (server_create_mode) {
                        enum state_result result;
                        struct auction_room *room;

                        if (!server_room_name_valid(server_input)) {
                            printf("Ten vat pham khong hop le.\n");
                        } else {
                            result = auction_room_create_by_server(
                                &state, server_input, &room);
                            if (result == STATE_CAPACITY_REACHED) {
                                printf("Da dat gioi han so vat pham.\n");
                            } else if (result == STATE_DUPLICATE_NAME) {
                                printf("Ten vat pham da ton tai.\n");
                            } else if (result != STATE_OK) {
                                printf("Khong the them vat pham.\n");
                            } else {
                                printf("\nDa them vat pham thanh cong: %s - %s\n",
                                       room->id, room->name);
                            }
                        }
                        server_create_mode = 0;
                    } else if (strcmp(server_input, "1") == 0) {
                        server_create_mode = 1;
                        printf("Ten vat pham (toi da %u ky tu): ",
                               (unsigned int)(ROOM_NAME_CAPACITY - 1U));
                        fflush(stdout);
                    } else if (strcmp(server_input, "2") == 0) {
                        print_server_room_list(&state);
                    } else if (strcmp(server_input, "3") == 0) {
                        server_exit = 1;
                    } else if (server_input_length != 0U) {
                        printf("Lua chon khong hop le.\n");
                    }

                    server_input_length = 0;
                    if (!server_create_mode && !server_exit) {
                        print_server_menu();
                    }
                }
            }
        }

        if (poll_fds[0].revents & POLLIN) {
            unsigned int accepted;
            /* Giới hạn số lần accept mỗi vòng để nhiều kết nối không làm trễ timer. */
            /* Giới hạn accept mỗi nhịp để kết nối dồn dập không làm đói timer. */
            for (accepted = 0; accepted < 16U; accepted++) {
                int client_fd = accept(server_fd, NULL, NULL);

                if (client_fd < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    perror("accept");
                    break;
                }
                /* Từ chối vượt giới hạn trước khi ghi vào mảng cố định. */
                if (client_count == MAX_CLIENTS) {
                    logger_event(&server_logger, "WARN",
                                 "client limit reached; connection rejected");
                    close(client_fd);
                    continue;
                }
                memset(&clients[client_count], 0, sizeof(clients[client_count]));
                clients[client_count].socket_fd = client_fd;
                if (monotonic_ms(&clients[client_count].connected_ms) != 0) {
                    close(client_fd);
                    continue;
                }
                client_count++;
                printf("Client da ket noi (%zu/%u).\n", client_count,
                       MAX_CLIENTS);
                fflush(stdout);
            }
        }

    }

    while (client_count > 0) {
        close_client(&clients[client_count - 1U]);
        client_count--;
    }
    close(server_fd);
    logger_close(&server_logger);
    return EXIT_FAILURE;
}

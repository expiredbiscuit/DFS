#include "../../include/common.h"
#include "../../include/protocol.h"
#include "../../include/error_codes.h"

char username[MAX_USERNAME];
int ns_sock;
// Forward declaration
void cmd_write(char *filename, int sentence_num);
void cmd_stream(char *filename);
void cmd_exec(char *filename);
void cmd_checkpoint(char *filename, char *checkpoint_tag);
void cmd_viewcheckpoint(char *filename, char *checkpoint_tag);
void cmd_revert(char *filename, char *checkpoint_tag);
void cmd_listcheckpoints(char *filename);
void cmd_requestaccess(char *flag, char *filename);
void cmd_viewrequests();
void cmd_approverequest(char *filename, char *target_user);
void cmd_denyrequest(char *filename, char *target_user);



void register_with_name_server()
{
    // Connect to Name Server for registration
    int reg_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    printf("Registering with Name Server at %s:%d...\n", get_name_server_ip(), NAME_SERVER_PORT);

    if (connect(reg_sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        perror("ERROR: Failed to connect to Name Server");
        close(reg_sock);
        exit(1);
    }

    // // Prepare client registration info
    // ClientInfo client_info = {0};
    // strcpy(client_info.username, username);
    // strcpy(client_info.ip, "127.0.0.1");  // Client IP (localhost for now)
    // client_info.nm_port = 0;              // Client's port for NS (not used in current impl)
    // client_info.ss_port = 0;              // Client's port for SS (not used in current impl)
    // Prepare client registration info
ClientInfo client_info = {0};
strcpy(client_info.username, username);

// Get client's actual IP address from the socket used to connect to NS
struct sockaddr_in local_addr;
socklen_t addr_len = sizeof(local_addr);
if (getsockname(reg_sock, (struct sockaddr*)&local_addr, &addr_len) == 0) {
    strcpy(client_info.ip, inet_ntoa(local_addr.sin_addr));
} else {
    strcpy(client_info.ip, "0.0.0.0");  // Fallback if detection fails
}

client_info.nm_port = 0;
client_info.ss_port = 0;


    // Send registration message
    Message reg_msg = {0};
    reg_msg.type = CMD_CLIENT_REGISTER;
    
    send(reg_sock, &reg_msg, sizeof(Message), 0);
    send(reg_sock, &client_info, sizeof(ClientInfo), 0);

    // Wait for ACK
    Message response;
    recv(reg_sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("✅ Successfully registered as '%s'\n", username);
    }
    else
    {
        printf("❌ Registration failed\n");
        close(reg_sock);
        exit(1);
    }

    close(reg_sock);
}

void connect_to_name_server()
{
    // Test connection to Name Server (legacy function - can be removed)
    int test_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    printf("Connecting to Name Server at %s:%d\n", get_name_server_ip(), NAME_SERVER_PORT);

    if (connect(test_sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        perror("Failed to connect to Name Server");
        close(test_sock);
        exit(1);
    }

    printf("Successfully connected to Name Server\n");
    close(test_sock);
}

void cmd_create(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_CREATE;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("File Created Successfully!\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_read(char *filename)
{
    // Step 1: Connect to NS and ask for SS location
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_READ;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    close(sock);

    if (response.error_code != SUCCESS)
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
        return;
    }

    // Step 2: Connect to SS
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ss_addr;
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(response.word_index);
    ss_addr.sin_addr.s_addr = inet_addr(response.data);

    if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
    {
        printf("ERROR: Cannot connect to Storage Server\n");
        return;
    }

    // Step 3: Request file from SS
    Message ss_msg = {0};
    ss_msg.type = CMD_READ;
    strcpy(ss_msg.filename, filename);

    send(ss_sock, &ss_msg, sizeof(Message), 0);
    recv(ss_sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("%s\n", response.data);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(ss_sock);
}

void cmd_delete(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_DELETE;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("File '%s' deleted successfully!\n", filename);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_view(char *args)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_VIEW;
    strcpy(msg.username, username);

    // Parse flags (-a, -l, -al)
    msg.flags = FLAG_NONE;
    if (args && strlen(args) > 0)
    {
        if (strchr(args, 'a'))
            msg.flags |= FLAG_ALL;
        if (strchr(args, 'l'))
            msg.flags |= FLAG_LONG;
    }

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS && response.data_length > 0)
    {
        // Parse and display files
        char *line = strtok(response.data, "\n");
        while (line != NULL)
        {
            if (msg.flags & FLAG_LONG)
            {
                // Detailed view: filename|owner|timestamp|size|words|chars
                char filename[MAX_FILENAME];
                char owner[MAX_USERNAME];
                long accessed;
                size_t size;
                int words, chars;

                if (sscanf(line, "%[^|]|%[^|]|%ld|%zu|%d|%d", filename, owner, &accessed, &size, &words, &chars) == 6)
                {
                    // Convert timestamp to readable format
                    struct tm *tm_info = localtime(&accessed);
                    char time_str[64];
                    strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", tm_info);

                    printf("%-20s  Owner: %-10s  Size: %4zu bytes  Words: %4d  Chars: %4d  Accessed: %s\n",
                           filename, owner, size, words, chars, time_str);
                }
            }
            else
            {
                // Simple view
                printf("--> %s\n", line);
            }
            line = strtok(NULL, "\n");
        }
    }
    else if (response.data_length == 0)
    {
        printf("No files found\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}
void cmd_list()
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_LIST;
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS && response.data_length > 0)
    {
        // Parse and display users
        char *line = strtok(response.data, "\n");
        while (line != NULL)
        {
            printf("--> %s\n", line);
            line = strtok(NULL, "\n");
        }
    }
    else if (response.data_length == 0)
    {
        printf("No users found\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_info(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_INFO;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS && response.data_length > 0)
    {
        // Print the formatted info directly
        printf("%s", response.data);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_addaccess(char *flag, char *filename, char *target_user)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_ADDACCESS;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.target_user, target_user);

    // Parse flag
    if (strcmp(flag, "-R") == 0)
    {
        msg.flags = ACCESS_READ;
    }
    else if (strcmp(flag, "-W") == 0)
    {
        msg.flags = ACCESS_WRITE;
    }
    else
    {
        printf("ERROR: Invalid flag. Use -R for read or -W for write\n");
        close(sock);
        return;
    }

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("Access granted successfully!\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_remaccess(char *filename, char *target_user)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_REMACCESS;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.target_user, target_user);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("Access removed successfully!\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_undo(char *filename)
{
    // Step 1: Connect to NS to get SS info
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_UNDO;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);
    close(sock);

    if (response.error_code != SUCCESS)
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
        return;
    }

    // Step 2: Connect to Storage Server
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ss_addr;
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(response.word_index);
    ss_addr.sin_addr.s_addr = inet_addr(response.data);

    if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
    {
        printf("ERROR: Cannot connect to Storage Server\n");
        return;
    }

    // Step 3: Send UNDO request to SS
    Message undo_msg = {0};
    undo_msg.type = CMD_UNDO;
    strcpy(undo_msg.filename, filename);
    strcpy(undo_msg.username, username);

    send(ss_sock, &undo_msg, sizeof(Message), 0);
    recv(ss_sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("Undo Successful!\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(ss_sock);
}

//=============================================================================
// BONUS: UNIQUE FACTOR - WHO IS EDITING
//=============================================================================

void cmd_whoisediting(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_WHOISEDITING;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        if (response.data_length == 0)
        {
            printf("No one is currently editing this file.\n");
        }
        else
        {
            printf("Currently editing '%s':\n", filename);
            printf("%s", response.data);
        }
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void parse_command(char *input)
{
    char command[MAX_COMMAND];
    char arg1[MAX_FILENAME];
    char arg2[MAX_FILENAME];
    char arg3[MAX_USERNAME];

    // Parse command and arguments
    int parsed = sscanf(input, "%s %s %s %s", command, arg1, arg2, arg3);

    if (strcmp(command, "CREATE") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: CREATE <filename>\n");
        }
        else
        {
            cmd_create(arg1);
        }
    }
    else if (strcmp(command, "READ") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: READ <filename>\n");
        }
        else
        {
            cmd_read(arg1);
        }
    }
    else if (strcmp(command, "DELETE") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: DELETE <filename>\n");
        }
        else
        {
            cmd_delete(arg1);
        }
    }
    else if (strcmp(command, "VIEW") == 0)
    {
        cmd_view(parsed > 1 ? arg1 : NULL);
    }
    else if (strcmp(command, "LIST") == 0)
    {
        cmd_list();
    }
    else if (strcmp(command, "INFO") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: INFO <filename>\n");
        }
        else
        {
            cmd_info(arg1);
        }
    }
    else if (strcmp(command, "ADDACCESS") == 0)
    {
        if (parsed < 4)
        {
            printf("Usage: ADDACCESS -R|-W <filename> <username>\n");
        }
        else
        {
            cmd_addaccess(arg1, arg2, arg3); // flag, filename, target_user
        }
    }
    else if (strcmp(command, "REMACCESS") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: REMACCESS <filename> <username>\n");
        }
        else
        {
            cmd_remaccess(arg1, arg2); // filename, target_user
        }
    }
    else if (strcmp(command, "UNDO") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: UNDO <filename>\n");
        }
        else
        {
            cmd_undo(arg1);
        }
    }
    else if (strcmp(command, "exit") == 0)
    {
        printf("Goodbye!\n");
        exit(0);
    }

    else if (strcmp(command, "WRITE") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: WRITE <filename> <sentence_number>\n");
        }
        else
        {
            int sentence_num = atoi(arg2);
            cmd_write(arg1, sentence_num);
        }
    }
else if (strcmp(command, "STREAM") == 0)
{
    if (parsed < 2)
    {
        printf("Usage: STREAM <filename>\n");
    }
    else
    {
        cmd_stream(arg1);
    }
}

    else if (strcmp(command, "EXEC") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: EXEC <filename>\n");
        }
        else
        {
            cmd_exec(arg1);
        }
    }
    else if (strcmp(command, "CHECKPOINT") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: CHECKPOINT <filename> <checkpoint_tag>\n");
        }
        else
        {
            cmd_checkpoint(arg1, arg2);
        }
    }
    else if (strcmp(command, "VIEWCHECKPOINT") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: VIEWCHECKPOINT <filename> <checkpoint_tag>\n");
        }
        else
        {
            cmd_viewcheckpoint(arg1, arg2);
        }
    }
    else if (strcmp(command, "REVERT") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: REVERT <filename> <checkpoint_tag>\n");
        }
        else
        {
            cmd_revert(arg1, arg2);
        }
    }
    else if (strcmp(command, "LISTCHECKPOINTS") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: LISTCHECKPOINTS <filename>\n");
        }
        else
        {
            cmd_listcheckpoints(arg1);
        }
    }
    else if (strcmp(command, "REQUESTACCESS") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: REQUESTACCESS <-R|-W|-RW> <filename>\n");
            printf("  -R : Request read access\n");
            printf("  -W : Request write access\n");
            printf("  -RW: Request both read and write access\n");
        }
        else
        {
            cmd_requestaccess(arg1, arg2);
        }
    }
    else if (strcmp(command, "VIEWREQUESTS") == 0)
    {
        cmd_viewrequests();
    }
    else if (strcmp(command, "APPROVEREQUEST") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: APPROVEREQUEST <filename> <username>\n");
        }
        else
        {
            cmd_approverequest(arg1, arg2);
        }
    }
    else if (strcmp(command, "DENYREQUEST") == 0)
    {
        if (parsed < 3)
        {
            printf("Usage: DENYREQUEST <filename> <username>\n");
        }
        else
        {
            cmd_denyrequest(arg1, arg2);
        }
    }
    // BONUS: Unique factor - who is editing
    else if (strcmp(command, "WHOISEDITING") == 0)
    {
        if (parsed < 2)
        {
            printf("Usage: WHOISEDITING <filename>\n");
        }
        else
        {
            cmd_whoisediting(arg1);
        }
    }
    else
    {
        printf("Unknown command. Available: CREATE, READ, DELETE, VIEW, LIST, INFO, ADDACCESS, REMACCESS, WRITE, STREAM, UNDO, EXEC, CHECKPOINT, VIEWCHECKPOINT, REVERT, LISTCHECKPOINTS, REQUESTACCESS, VIEWREQUESTS, APPROVEREQUEST, DENYREQUEST, WHOISEDITING, exit\n");
    }
}

void cmd_write(char *filename, int sentence_num)
{
    // Step 1: Connect to NS to get SS info
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_WRITE;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    msg.sentence_num = sentence_num;

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);
    close(sock);

    if (response.error_code != SUCCESS)
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
        return;
    }

    // Step 2: Connect to Storage Server
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ss_addr;
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(response.word_index);
    ss_addr.sin_addr.s_addr = inet_addr(response.data);

    if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
    {
        printf("ERROR: Cannot connect to Storage Server\n");
        return;
    }

    // Step 3: Lock the sentence
    Message lock_msg = {0};
    lock_msg.type = CMD_WRITE_LOCK;
    strcpy(lock_msg.filename, filename);
    strcpy(lock_msg.username, username);
    lock_msg.sentence_num = sentence_num;

    send(ss_sock, &lock_msg, sizeof(Message), 0);
    recv(ss_sock, &response, sizeof(Message), 0);

    if (response.error_code != SUCCESS)
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
        close(ss_sock);
        return;
    }

    printf("Sentence locked. Current content: %s\n", response.data);
    printf("Enter word updates (format: <word_index> <content>)\n");
    printf("Type 'ETIRW' when done\n");

    // Step 4: Accept word updates
    char current_sentence[MAX_SENTENCE_LENGTH];
    strcpy(current_sentence, response.data);

    char input[MAX_BUFFER];
    while (1)
    {
        printf("%s> ", username);
        fgets(input, sizeof(input), stdin);
        input[strcspn(input, "\n")] = 0;

        if (strcmp(input, "ETIRW") == 0)
        {
            // Unlock and save
            Message unlock_msg = {0};
            unlock_msg.type = CMD_WRITE_UNLOCK;
            strcpy(unlock_msg.filename, filename);
            strcpy(unlock_msg.username, username);
            unlock_msg.sentence_num = sentence_num;
            strcpy(unlock_msg.data, current_sentence);

            send(ss_sock, &unlock_msg, sizeof(Message), 0);
            recv(ss_sock, &response, sizeof(Message), 0);

            if (response.error_code == SUCCESS)
            {
                printf("Write Successful!\n");
            }
            else
            {
                printf("ERROR: %s\n", get_error_message(response.error_code));
            }
            break;
        }

        // Parse word_index and content
        int word_idx;
        char content[MAX_BUFFER];
        if (sscanf(input, "%d %[^\n]", &word_idx, content) == 2)
        {
            Message word_msg = {0};
            word_msg.type = CMD_WRITE_WORD;
            strcpy(word_msg.filename, filename);
            strcpy(word_msg.username, username);
            word_msg.sentence_num = sentence_num;
            word_msg.word_index = word_idx;
            strcpy(word_msg.data, content);

            send(ss_sock, &word_msg, sizeof(Message), 0);
            recv(ss_sock, &response, sizeof(Message), 0);

            if (response.error_code == SUCCESS)
            {
                strcpy(current_sentence, response.data);
                printf("Updated: %s\n", current_sentence);
            }
            else
            {
                printf("ERROR: %s\n", get_error_message(response.error_code));
            }
        }
        else
        {
            printf("Invalid format. Use: <word_index> <content>\n");
        }
    }

    close(ss_sock);
}
void cmd_stream(char *filename)
{
    // Step 1: Connect to NS to get SS info
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_STREAM;  // Use STREAM command
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);
    close(sock);

    if (response.error_code != SUCCESS)
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
        return;
    }

    // Step 2: Connect to Storage Server
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ss_addr;
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(response.word_index);
    ss_addr.sin_addr.s_addr = inet_addr(response.data);

    if (connect(ss_sock, (struct sockaddr *)&ss_addr, sizeof(ss_addr)) < 0)
    {
        printf("ERROR: Cannot connect to Storage Server\n");
        return;
    }

    // Step 3: Request STREAM from SS
    Message stream_msg = {0};
    stream_msg.type = CMD_STREAM;
    strcpy(stream_msg.filename, filename);

    send(ss_sock, &stream_msg, sizeof(Message), 0);
    
    // Receive and display word by word
    while (1)
    {
        memset(&response, 0, sizeof(Message));
        int bytes = recv(ss_sock, &response, sizeof(Message), 0);
        
        if (bytes <= 0)
        {
            printf("\nERROR: Storage Server disconnected during streaming\n");
            break;
        }
        
        if (response.error_code != SUCCESS)
        {
            printf("\nERROR: %s\n", get_error_message(response.error_code));
            break;
        }
        
        if (response.data_length == 0 || strlen(response.data) == 0)
        {
            // End of file
            printf("\n");
            break;
        }
        
        // Display word with space
        printf("%s ", response.data);
        fflush(stdout);  // Force display immediately
        
        // usleep(100000);  // 0.1 second delay (100,000 microseconds)
    }

    close(ss_sock);
}

// Function to test STREAM command with server failure
void cmd_test_stream_failure(const char *filename) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0) {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_STREAM;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    while (recv(sock, &response, sizeof(Message), 0) > 0) {
        if (response.error_code != SUCCESS) {
            printf("ERROR: %s\n", get_error_message(response.error_code));
            break;
        }

        if (response.data_length == 0) {
            break; // End of response
        }

        printf("%s ", response.data);
        fflush(stdout);
        usleep(100000); // Simulate streaming delay
    }

    if (recv(sock, &response, sizeof(Message), 0) <= 0) {
        printf("\nERROR: Stream interrupted (connection lost)\n");
    }

    close(sock);
}

void cmd_exec(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_EXEC;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS && response.data_length > 0)
    {
        printf("%s", response.data);
    }
    else if (response.error_code == SUCCESS && response.data_length == 0)
    {
        printf("(No output)\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_checkpoint(char *filename, char *checkpoint_tag)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_CHECKPOINT;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.checkpoint_tag, checkpoint_tag);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("%s\n", response.data);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_viewcheckpoint(char *filename, char *checkpoint_tag)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_VIEWCHECKPOINT;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.checkpoint_tag, checkpoint_tag);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("--- Checkpoint '%s' for %s ---\n", checkpoint_tag, filename);
        printf("%s\n", response.data);
        printf("--- End of checkpoint ---\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_revert(char *filename, char *checkpoint_tag)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_REVERT;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.checkpoint_tag, checkpoint_tag);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("%s\n", response.data);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_listcheckpoints(char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection to Name Server failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_LISTCHECKPOINTS;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("%s", response.data);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_requestaccess(char *flag, char *filename)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_REQUESTACCESS;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);

    // Parse flag
    if (strcmp(flag, "-R") == 0)
    {
        msg.flags = ACCESS_READ;
    }
    else if (strcmp(flag, "-W") == 0)
    {
        msg.flags = ACCESS_WRITE;
    }
    else if (strcmp(flag, "-RW") == 0 || strcmp(flag, "-WR") == 0)
    {
        msg.flags = ACCESS_READ | ACCESS_WRITE;
    }
    else
    {
        printf("ERROR: Invalid flag. Use -R for read, -W for write, or -RW for both\n");
        close(sock);
        return;
    }

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("✅ Access request sent successfully!\n");
        printf("   Waiting for owner approval...\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_viewrequests()
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_VIEWREQUESTS;
    strcpy(msg.username, username);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS && response.data_length > 0)
    {
        printf("📬 PENDING ACCESS REQUESTS:\n\n");
        
        // Parse and display requests
        // Format: filename|requester|type|seconds_ago
        char *line = strtok(response.data, "\n");
        int count = 0;
        
        while (line != NULL)
        {
            char filename[MAX_FILENAME];
            char requester[MAX_USERNAME];
            char access_type[16];
            long seconds_ago;
            
            if (sscanf(line, "%[^|]|%[^|]|%[^|]|%ld",
                      filename, requester, access_type, &seconds_ago) == 4)
            {
                count++;
                
                // Convert seconds to human-readable time
                char time_str[64];
                if (seconds_ago < 60) {
                    snprintf(time_str, sizeof(time_str), "%lds ago", seconds_ago);
                } else if (seconds_ago < 3600) {
                    snprintf(time_str, sizeof(time_str), "%ldm ago", seconds_ago / 60);
                } else {
                    snprintf(time_str, sizeof(time_str), "%ldh ago", seconds_ago / 3600);
                }
                
                printf("  [%d]%s\n", count, filename);
                printf("       User: %s\n", requester);
                printf("      Access: %s\n", access_type);
                printf("      Requested: %s\n\n", time_str);
            }
            
            line = strtok(NULL, "\n");
        }
        
        if (count > 0) {
            printf("To approve: APPROVEREQUEST <filename> <user>\n");
            printf("To deny:    DENYREQUEST <filename> <user>\n");
        }
    }
    else if (response.data_length == 0)
    {
        printf("📭 No pending access requests\n");
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_approverequest(char *filename, char *target_user)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_APPROVEREQUEST;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.target_user, target_user);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("✅ Access request APPROVED!\n");
        printf("   %s can now access %s\n", target_user, filename);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

void cmd_denyrequest(char *filename, char *target_user)
{
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in ns_addr;
    ns_addr.sin_family = AF_INET;
    ns_addr.sin_port = htons(NAME_SERVER_PORT);
    ns_addr.sin_addr.s_addr = inet_addr(get_name_server_ip());

    if (connect(sock, (struct sockaddr *)&ns_addr, sizeof(ns_addr)) < 0)
    {
        printf("ERROR: Connection failed\n");
        return;
    }

    Message msg = {0};
    msg.type = CMD_DENYREQUEST;
    strcpy(msg.filename, filename);
    strcpy(msg.username, username);
    strcpy(msg.target_user, target_user);

    send(sock, &msg, sizeof(Message), 0);

    Message response;
    recv(sock, &response, sizeof(Message), 0);

    if (response.error_code == SUCCESS)
    {
        printf("❌ Access request DENIED\n");
        printf("   %s cannot access %s\n", target_user, filename);
    }
    else
    {
        printf("ERROR: %s\n", get_error_message(response.error_code));
    }

    close(sock);
}

int main()
{
    printf("Enter username: ");
    fgets(username, sizeof(username), stdin);
    username[strcspn(username, "\n")] = 0;

    // Register with Name Server
    register_with_name_server();

    printf("\n");
    printf("Commands:\n");
    printf("  CREATE <file>     - Create a new file\n");
    printf("  READ <file>       - Read file contents\n");
    printf("  DELETE <file>     - Delete a file\n");
    printf("  VIEW [flags]      - List files\n");
    printf("    Flags: -a (all), -l (details), -al (all with details)\n");
    printf("  LIST              - List all users\n");
    printf("  INFO <file>       - Show file details\n");
    printf("  ADDACCESS -R|-W <file> <user> - Grant read/write access\n");
    printf("  REMACCESS <file> <user>    - Remove access\n");
    printf("  WRITE <file> <sentence#> - Edit a sentence\n");
    printf("  STREAM <file>     - Stream file word-by-word\n");
    printf("  UNDO <file>       - Undo last change\n");
    printf("  EXEC <file>       - Execute file as shell commands\n");
    printf("  CHECKPOINT <file> <tag>    - Create a checkpoint\n");
    printf("  VIEWCHECKPOINT <file> <tag> - View checkpoint content\n");
    printf("  REVERT <file> <tag>        - Revert to checkpoint\n");
    printf("  LISTCHECKPOINTS <file>     - List all checkpoints\n");
    printf("  REQUESTACCESS -R|-W|-RW <file> - Request access to a file\n");
    printf("  VIEWREQUESTS      - View pending access requests (owner only)\n");
    printf("  APPROVEREQUEST <file> <user> - Approve access request\n");
    printf("  DENYREQUEST <file> <user>    - Deny access request\n");
    printf("  exit              - Exit client\n\n");

    char input[MAX_BUFFER];

    while (1)
    {
        printf("%s> ", username);
        fgets(input, sizeof(input), stdin);
        input[strcspn(input, "\n")] = 0;

        if (strlen(input) > 0)
        {
            parse_command(input);
        }
    }

    return 0;
}

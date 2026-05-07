#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define MAX_USERS 30
#define MAX_NP 1000

extern char **environ;

typedef struct {
    int read_fd;
    int write_fd;
    int use;
} NumberPipeEntry;

typedef struct {
    int id;
    char name[21];
    int port;
    char ip[INET_ADDRSTRLEN];
    int fd;
    int cur_line;
    char **env;
    NumberPipeEntry np_table[MAX_NP];
    char buf[15002];
    int buf_len;
} clientInfo;

clientInfo Clients[MAX_USERS];
NumberPipeEntry UserPipe[MAX_USERS][MAX_USERS]; // [sender_idx][receiver_idx]

fd_set master_set;
int max_fd;
int server_fd;

static void write_to(int fd, const char *msg) {
    write(fd, msg, strlen(msg));
}

static void broadcast(const char *msg) {
    for (int i = 0; i < MAX_USERS; i++)
        if (Clients[i].id != -1)
            write_to(Clients[i].fd, msg);
}

static int find_free_slot() {
    for (int i = 0; i < MAX_USERS; i++)
        if (Clients[i].id == -1)
            return i;
    return -1;
}

/* Forward declarations */
int builtin_help(char **args, int id);
int builtin_exit(char **args, int id);
int builtin_setenv(char **args, int id);
int builtin_printenv(char **args, int id);
int builtin_who(char **args, int id);
int builtin_tell(char **args, int id);
int builtin_yell(char **args, int id);
int builtin_name(char **args, int id);
void handle_disconnect(int id);

char *builtin_str[] = {"help", "exit", "setenv", "printenv", "who", "tell", "yell", "name"};

// It’s an array of function pointers (that take array of strings and int, return an int)
int (*builtin_func[])(char **, int) = {
    &builtin_help, &builtin_exit, &builtin_setenv, &builtin_printenv,
    &builtin_who, &builtin_tell, &builtin_yell, &builtin_name
};

int builtin_num() {
    return sizeof(builtin_str) / sizeof(char *);
}

int builtin_help(char **args, int id) {
    write_to(Clients[id].fd, "Network Programming Project 2, made by kjhsieh.\n");
    write_to(Clients[id].fd, "Type program names and arguments, and hit enter.\n");
    return 1;
}

int builtin_exit(char **args, int id) {
    return 0;
}

int builtin_setenv(char **args, int id) {
    if (args[1] == NULL || args[2] == NULL) {
        write_to(Clients[id].fd, "usage: setenv <name> <value>\n");
        return 1;
    }
    char *var = args[1], *value = args[2];
    int len = strlen(var);
    char *new_entry = malloc(len + strlen(value) + 2); // +2 for '=' & '\0'
    if (!new_entry) return 1;
    sprintf(new_entry, "%s=%s", var, value); // Write var=value to new_entry
    int i;
    for (i = 0; Clients[id].env[i]; i++) {
        if (!strncmp(var, Clients[id].env[i], len) && Clients[id].env[i][len] == '=') {
            free(Clients[id].env[i]);
            Clients[id].env[i] = new_entry;
            return 1;
        }
    }
    char **new_env = malloc((i + 2) * sizeof(char *));
    if (!new_env) { free(new_entry); return 1; }
    for (i = 0; Clients[id].env[i]; i++) new_env[i] = Clients[id].env[i];
    new_env[i] = new_entry;
    new_env[i + 1] = NULL; // NULL-terminated
    free(Clients[id].env);
    Clients[id].env = new_env;
    return 1;
}

int builtin_printenv(char **args, int id) {
    char *var = args[1];
    for (int i = 0; Clients[id].env[i]; i++) {
        char *str = Clients[id].env[i];
        if (var == NULL) {
            write_to(Clients[id].fd, str);
            write_to(Clients[id].fd, "\n");
        } else {
            int len = strlen(var);
            if (!strncmp(var, str, len) && str[len] == '=') {
                write(Clients[id].fd, str + len + 1, strlen(str) - (len + 1));
                write_to(Clients[id].fd, "\n");
                break;
            }
        }
    }
    return 1;
}

int builtin_who(char **args, int id) {
    write_to(Clients[id].fd, "<ID>\t<fd>\t<nickname>\t<IP:port>\t<indicate me>\n");
    for (int i = 0; i < MAX_USERS; i++) {
        if (Clients[i].id == -1) continue;
        char line[512];
        if (i == id)
            snprintf(line, sizeof(line), "%d\t%d\t%s\t%s:%d\t<-me\n",
                     Clients[i].id, Clients[i].fd, Clients[i].name,
                     Clients[i].ip, Clients[i].port);
        else
            snprintf(line, sizeof(line), "%d\t%d\t%s\t%s:%d\n",
                     Clients[i].id, Clients[i].fd, Clients[i].name,
                     Clients[i].ip, Clients[i].port);
        write_to(Clients[id].fd, line);
    }
    return 1;
}

int builtin_tell(char **args, int id) {
    if (args[1] == NULL) return 1;
    int target_id = atoi(args[1]);
    if (target_id < 1 || target_id > MAX_USERS || Clients[target_id - 1].id == -1) {
        // sender/receiver does not exist
        char msg[64];
        snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", target_id);
        write_to(Clients[id].fd, msg);
        return 1;
    }
    char message[1100] = "";
    for (int i = 2; args[i] != NULL; i++) {
        if (i > 2) strncat(message, " ", sizeof(message) - strlen(message) - 1);
        strncat(message, args[i], sizeof(message) - strlen(message) - 1);
    }
    char msg[1300];
    snprintf(msg, sizeof(msg), "*** %s told you ***: %s\n", Clients[id].name, message);
    write_to(Clients[target_id - 1].fd, msg);
    return 1;
}

int builtin_yell(char **args, int id) {
    char message[1100] = "";
    for (int i = 1; args[i] != NULL; i++) {
        if (i > 1) strncat(message, " ", sizeof(message) - strlen(message) - 1);
        strncat(message, args[i], sizeof(message) - strlen(message) - 1);
    }
    char msg[1300];
    snprintf(msg, sizeof(msg), "*** %s yelled ***: %s\n", Clients[id].name, message);
    broadcast(msg);
    return 1;
}

int builtin_name(char **args, int id) {
    if (args[1] == NULL) return 1;
    char *new_name = args[1];
    for (int i = 0; i < MAX_USERS; i++) {
        if (Clients[i].id != -1 && i != id && strcmp(Clients[i].name, new_name) == 0) {
            // the name CAN NOT be the same as other users’ name
            char msg[64];
            snprintf(msg, sizeof(msg), "*** User '%s' already exists. ***\n", new_name);
            write_to(Clients[id].fd, msg);
            return 1;
        }
    }
    strncpy(Clients[id].name, new_name, 20);
    Clients[id].name[20] = '\0';
    char msg[256];
    snprintf(msg, sizeof(msg), "*** User from %s:%d is named '%s'. ***\n",
             Clients[id].ip, Clients[id].port, new_name);
    broadcast(msg);
    return 1;
}

#define TOK_BUFFER_SIZE 64
char **parse_line(char *line, int id) {
    int buf_size = TOK_BUFFER_SIZE, pos = 0;
    char **tokens = malloc(sizeof(char *) * buf_size);

    if (!tokens) { 
        char *msg = "np_shell: allocation error\n"; // return ptrs to within the string you give it, and place \0 bytes at the end of each token.  
        write(STDERR_FILENO, msg, strlen(msg));
        _exit(EXIT_FAILURE); 
    }

    char *token = strtok(line, " \t\r\n\a");
    while (token != NULL) {
        tokens[pos++] = token;
        if (pos >= buf_size) {
            buf_size += TOK_BUFFER_SIZE;
            char **tmp = realloc(tokens, sizeof(char *) * buf_size);
            if(!tmp){
                char *msg = "np_shell: allocation error\n";
                write(STDERR_FILENO, msg, strlen(msg));
                free(tokens);
                exit(EXIT_FAILURE);
            } else {
                tokens = tmp;
            }
        }
        token = strtok(NULL, " \t\r\n\a");
    }
    tokens[pos] = NULL; // evecvp needs a null-terminated arr
    return tokens;
}

int parse_redirec(char **args, char **filename) {
    for (int i = 0; args[i] != NULL; i++) {
        if (!strcmp(args[i], ">")) {
            *filename = args[i + 1];
            if (*filename == NULL) return -1;
            args[i] = NULL;
        }
    }
    return 1;
}

int parse_num_pipe(char *token, bool *err) {
    if (token[0] == '|' && token[1] != '\0') {
        char *end;
        long n = strtol(token + 1, &end, 10);
        if (*end == '\0' && n > 0 && n < 1001)
            return (int)n;
    }
    if (token[0] == '!' && token[1] != '\0') {
        char *end;
        long n = strtol(token + 1, &end, 10);
        *err = true;
        if (*end == '\0' && n > 0 && n < 1001)
            return (int)n;
    }
    return -1;
}

/* Returns user ID (1-based) if token is a user pipe token, else -1.
   Sets *is_out: 1 for >n (write), 0 for <n (read). */
static int parse_user_pipe_token(const char *token, int *is_out) {
    if ((token[0] == '>' || token[0] == '<') && token[1] != '\0') {
        char *end;
        long n = strtol(token + 1, &end, 10); // string to long, end points to first unconvertable char
        if (*end == '\0' && n >= 1) {
            *is_out = (token[0] == '>') ? 1 : 0;
            return (int)n;
        }
    }
    return -1;
}

// close all client fds (except keep_fd), server fd, and all UserPipe fds
static void close_extra_fds(int keep_fd) {
    for (int i = 0; i < MAX_USERS; i++)
        if (Clients[i].fd != -1 && Clients[i].fd != keep_fd)
            close(Clients[i].fd);
    close(server_fd);
    for (int i = 0; i < MAX_USERS; i++)
        for (int j = 0; j < MAX_USERS; j++)
            if (UserPipe[i][j].use) {
                if (UserPipe[i][j].read_fd != -1)  close(UserPipe[i][j].read_fd);
                if (UserPipe[i][j].write_fd != -1) close(UserPipe[i][j].write_fd);
            }
}

int launch(char **args, int output_fd, bool number_pipe, bool number_pipe_err, int id, int up_in_fd, int up_out_fd) {
    int cur = Clients[id].cur_line % MAX_NP;
    char *filename = NULL;
    if (parse_redirec(args, &filename) == -1) {
        write_to(Clients[id].fd, "Enter a filename after '>'.\n");
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); _exit(EXIT_FAILURE); }
    else if (pid == 0) {
        // Child process
        // set stdio to client socket 
        dup2(Clients[id].fd, STDIN_FILENO);
        dup2(Clients[id].fd, STDOUT_FILENO);
        dup2(Clients[id].fd, STDERR_FILENO);

        // stdin
        if (Clients[id].np_table[cur].use)
            dup2(Clients[id].np_table[cur].read_fd, STDIN_FILENO);
        if (up_in_fd != -1)
            dup2(up_in_fd, STDIN_FILENO);

        // stdout
        if (number_pipe) {
            dup2(output_fd, STDOUT_FILENO);
            if (number_pipe_err) dup2(output_fd, STDERR_FILENO);
        }
        if (up_out_fd != -1)
            dup2(up_out_fd, STDOUT_FILENO);
        if (filename) {
            int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644); // O_TRUNC for overwrite, 0644 -> -rw-r--r--
            if (fd < 0) { perror("open"); _exit(EXIT_FAILURE); }
            dup2(fd, STDOUT_FILENO);
            close(fd);
        }

        // Close fds
        close_extra_fds(-1);
        for (int j = 0; j < MAX_NP; j++)
            if (Clients[id].np_table[j].use) {
                close(Clients[id].np_table[j].read_fd);
                close(Clients[id].np_table[j].write_fd);
            }
        if (number_pipe) close(output_fd);

        environ = Clients[id].env;
        if (execvp(args[0], args) == -1) {
            write(STDERR_FILENO, "Unknown command: [", 18);
            write(STDERR_FILENO, args[0], strlen(args[0]));
            write(STDERR_FILENO, "].\n", 3);
        }
        _exit(EXIT_FAILURE);
    }

    // Parent process
    if (!number_pipe && up_out_fd == -1) {
        int status;
        pid_t wpid;
        do {
            wpid = waitpid(pid, &status, WUNTRACED); // if WUNTRACED bit is set in OPTIONS, return status for stopped children; otherwise don't.
        } while (wpid > 0 && !WIFEXITED(status) && !WIFSIGNALED(status)); // exit when child process is exit or kill by signal
    }

    if (Clients[id].np_table[cur].use) {
        close(Clients[id].np_table[cur].read_fd);
        Clients[id].np_table[cur].read_fd = -1;
        Clients[id].np_table[cur].use = 0;
    }
    Clients[id].cur_line++;
    return 1;
}

int execute_single_cmd(char **args, int output_fd, bool number_pipe, bool number_pipe_err,
                       int id, int up_in_fd, int up_out_fd) {
    if (args[0] == NULL) return 1;

    for (int i = 0; i < builtin_num(); i++) {
        if (!strcmp(builtin_str[i], args[0])) {
            // Messaging builtins first, cause no pipe and redirect
            if (!strcmp(builtin_str[i], "who")  || !strcmp(builtin_str[i], "tell") ||
                !strcmp(builtin_str[i], "yell") || !strcmp(builtin_str[i], "name")) {
                int cur = Clients[id].cur_line % MAX_NP;
                int status = (*builtin_func[i])(args, id);
                if (Clients[id].np_table[cur].use) {
                    close(Clients[id].np_table[cur].read_fd);
                    Clients[id].np_table[cur].read_fd = -1;
                    Clients[id].np_table[cur].use = 0;
                }
                Clients[id].cur_line++;
                return status;
            }

            int old_in = -1, old_out = -1, old_err = -1;
            char *filename = NULL;
            if (parse_redirec(args, &filename) == -1) {
                write_to(Clients[id].fd, "Enter a filename after '>'.\n");
                return 1;
            }

            int cur = Clients[id].cur_line % MAX_NP;

            if (Clients[id].np_table[cur].use) {
                old_in = dup(STDIN_FILENO);
                dup2(Clients[id].np_table[cur].read_fd, STDIN_FILENO);
            }
            if (up_in_fd != -1) {
                old_in = dup(STDIN_FILENO);
                dup2(up_in_fd, STDIN_FILENO);
            }
            if (number_pipe || output_fd != STDOUT_FILENO) {
                old_out = dup(STDOUT_FILENO);
                dup2(output_fd, STDOUT_FILENO);
            }
            if (number_pipe_err) {
                old_err = dup(STDERR_FILENO);
                dup2(output_fd, STDERR_FILENO);
            }
            if (up_out_fd != -1) {
                if (old_out == -1) old_out = dup(STDOUT_FILENO);
                dup2(up_out_fd, STDOUT_FILENO);
            }
            if (filename) {
                int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644); // O_TRUNC for overwrite, 0644 -> -rw-r--r--
                if (fd < 0) { perror("open"); return 1; }
                if (old_out == -1) old_out = dup(STDOUT_FILENO);
                dup2(fd, STDOUT_FILENO);
                close(fd);
            }

            int status = (*builtin_func[i])(args, id);

            // stdin and stdout recovery
            if (old_in  != -1) { dup2(old_in,  STDIN_FILENO);  close(old_in); }
            if (old_out != -1) { dup2(old_out, STDOUT_FILENO); close(old_out); }
            if (old_err != -1) { dup2(old_err, STDERR_FILENO); close(old_err); }

            if (Clients[id].np_table[cur].use) {
                close(Clients[id].np_table[cur].read_fd);
                Clients[id].np_table[cur].read_fd = -1;
                Clients[id].np_table[cur].use = 0;
            }
            Clients[id].cur_line++;
            return status;
        }
    }

    return launch(args, output_fd, number_pipe, number_pipe_err, id, up_in_fd, up_out_fd);
}

int execute_pipe(char **args, int pipe_num, int output_fd, bool number_pipe, bool number_pipe_err, int id, int up_in_fd, int up_out_fd) {
    int cmd_count = 1, cur = Clients[id].cur_line % MAX_NP;
    char **cmds[pipe_num + 1];
    char *filename = NULL;
    if (parse_redirec(args, &filename) == -1) {
        write_to(Clients[id].fd, "Enter a filename after '>'.\n");
        return 1;
    }

    cmds[0] = args;
    for (int i = 0; args[i] != NULL; i++) {
        // Parse cmds
        if (!strcmp(args[i], "|")) {
            args[i] = NULL;
            cmds[cmd_count++] = &args[i + 1];
        }
    }

    int cur_pipe[2];
    int prev_pipe[2] = {-1, -1};
    pid_t prev_pid = -1;

    for (int i = 0; i < cmd_count; i++) {
        if (i != cmd_count - 1) {
            if (pipe(cur_pipe) < 0) { perror("pipe"); exit(EXIT_FAILURE); }
        }

        pid_t pid = fork();
        if (pid < 0) { perror("fork"); _exit(EXIT_FAILURE); }

        if (pid == 0) {
            // Child process
            // set stdio to client socket
            dup2(Clients[id].fd, STDIN_FILENO);
            dup2(Clients[id].fd, STDOUT_FILENO);
            dup2(Clients[id].fd, STDERR_FILENO);

            // stdin 
            if (i == 0 && Clients[id].np_table[cur].use)
                dup2(Clients[id].np_table[cur].read_fd, STDIN_FILENO);
            if (i == 0 && up_in_fd != -1)
                dup2(up_in_fd, STDIN_FILENO);
            if (i > 0)
                dup2(prev_pipe[0], STDIN_FILENO);

            // stdout 
            if (i < pipe_num)
                dup2(cur_pipe[1], STDOUT_FILENO);
            if (i == cmd_count - 1) {
                if (number_pipe) {
                    dup2(output_fd, STDOUT_FILENO);
                    if (number_pipe_err) dup2(output_fd, STDERR_FILENO);
                }
                if (up_out_fd != -1)
                    dup2(up_out_fd, STDOUT_FILENO);
                if (filename) {
                    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (fd < 0) { perror("open"); _exit(EXIT_FAILURE); }
                    dup2(fd, STDOUT_FILENO);
                    close(fd);
                }
            }

            // close fds 
            if (prev_pipe[0] != -1) { close(prev_pipe[0]); close(prev_pipe[1]); }
            if (i != cmd_count - 1) { close(cur_pipe[0]); close(cur_pipe[1]); }
            if (number_pipe) close(output_fd);
            close_extra_fds(-1);
            for (int j = 0; j < MAX_NP; j++)
                if (Clients[id].np_table[j].use) {
                    close(Clients[id].np_table[j].read_fd);
                    close(Clients[id].np_table[j].write_fd);
                }

            environ = Clients[id].env;
            if (execvp(cmds[i][0], cmds[i]) == -1) {
                write(STDERR_FILENO, "Unknown command: [", 18);
                write(STDERR_FILENO, cmds[i][0], strlen(cmds[i][0]));
                write(STDERR_FILENO, "].\n", 3);
            }
            _exit(EXIT_FAILURE);
        }

        // Parent process
        if (prev_pipe[0] != -1) {
            close(prev_pipe[0]);
            close(prev_pipe[1]);
            waitpid(prev_pid, NULL, 0);
        }
        prev_pid = pid;
        // update prev_pipe
        if (i != cmd_count - 1) {
            prev_pipe[0] = cur_pipe[0];
            prev_pipe[1] = cur_pipe[1];
        }
    }

    if (!number_pipe && up_out_fd == -1) {
        int status;
        pid_t wpid;
        do {
            wpid = waitpid(prev_pid, &status, WUNTRACED);
        } while (wpid > 0 && !WIFEXITED(status) && !WIFSIGNALED(status));
    }

    if (Clients[id].np_table[cur].use) {
        close(Clients[id].np_table[cur].read_fd);
        Clients[id].np_table[cur].read_fd = -1;
        Clients[id].np_table[cur].use = 0;
    }
    Clients[id].cur_line++;
    return 1;
}

int execute_num_pipe(char **args, int num, bool err, int id, int up_in_fd, int up_out_fd) {
    int target = (Clients[id].cur_line + num) % MAX_NP;
    if (!Clients[id].np_table[target].use) {
        int pipefd[2];
        if (pipe(pipefd) < 0) { perror("pipe"); exit(EXIT_FAILURE); }
        Clients[id].np_table[target].read_fd  = pipefd[0];
        Clients[id].np_table[target].write_fd = pipefd[1];
        Clients[id].np_table[target].use = 1;
    }
    int output_fd = Clients[id].np_table[target].write_fd;

    int pipe_num = 0;
    for (int i = 0; args[i] != NULL; i++)
        if (!strcmp(args[i], "|")) pipe_num++;

    if (pipe_num > 0)
        return execute_pipe(args, pipe_num, output_fd, true, err, id, up_in_fd, -1);
    else
        return execute_single_cmd(args, output_fd, true, err, id, up_in_fd, -1);
}

int execute(char **args, int id, const char *orig_line) {
    while (waitpid(-1, NULL, WNOHANG) > 0);

    if (args[0] == NULL) return 1;

    int cur = Clients[id].cur_line % MAX_NP;
    if (Clients[id].np_table[cur].use) {
        close(Clients[id].np_table[cur].write_fd);
        Clients[id].np_table[cur].write_fd = -1;
    }

    // Check messaging builtins
    bool is_msg_builtin = args[0] != NULL &&
        (!strcmp(args[0], "who")  || !strcmp(args[0], "tell") ||
         !strcmp(args[0], "yell") || !strcmp(args[0], "name"));

    // Extract user pipe
    int user_in_id = -1, user_out_id = -1;
    if (!is_msg_builtin) {
        int j = 0;
        for (int i = 0; args[i] != NULL; i++) {
            int is_out;
            int uid = parse_user_pipe_token(args[i], &is_out);
            if (uid != -1) {
                if (is_out) user_out_id = uid;
                else        user_in_id  = uid;
            } else {
                args[j++] = args[i]; // store un-userpipe cmd
            }
        }
        args[j] = NULL;
    }

    int my_id  = Clients[id].id;   /* 1-based */
    int my_idx = id;               /* 0-based */
    int up_in_fd = -1, up_out_fd = -1;
    bool up_in_err = false, up_out_err = false;

    // <n first
    if (user_in_id != -1) {
        int src_idx = user_in_id - 1;
        if (src_idx < 0 || src_idx >= MAX_USERS || Clients[src_idx].id == -1) { 
            // sender/receiver does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", user_in_id);
            write_to(Clients[id].fd, msg);
            up_in_err = true;
        } else if (!UserPipe[src_idx][my_idx].use) {
            // pipe does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: the pipe #%d->#%d does not exist yet. ***\n",
                     user_in_id, my_id);
            write_to(Clients[id].fd, msg);
            up_in_err = true;
        } else {
            up_in_fd = UserPipe[src_idx][my_idx].read_fd;
        }
    }

    // >n second
    if (user_out_id != -1) {
        int dst_idx = user_out_id - 1;
        if (dst_idx < 0 || dst_idx >= MAX_USERS || Clients[dst_idx].id == -1) {
            // sender/receiver does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", user_out_id);
            write_to(Clients[id].fd, msg);
            up_out_err = true;
        } else if (UserPipe[my_idx][dst_idx].use) {
            // pipe already exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: the pipe #%d->#%d already exists. ***\n",
                     my_id, user_out_id);
            write_to(Clients[id].fd, msg);
            up_out_err = true;
        } else {
            int pfd[2];
            if (pipe(pfd) < 0) { perror("pipe"); exit(EXIT_FAILURE); }
            UserPipe[my_idx][dst_idx].read_fd  = pfd[0];
            UserPipe[my_idx][dst_idx].write_fd = pfd[1];
            UserPipe[my_idx][dst_idx].use = 1;
            up_out_fd = pfd[1];
        }
    }

    /* If <n failed, redirect stdin from /dev/null so command still runs */
    int devnull_in = -1, devnull_out = -1;
    if (user_in_id != -1 && up_in_err) {
        devnull_in = open("/dev/null", O_RDONLY);
        up_in_fd = devnull_in;
    }
    /* If >n failed, suppress stdout so command output doesn't reach client */
    if (user_out_id != -1 && up_out_err) {
        devnull_out = open("/dev/null", O_WRONLY);
        up_out_fd = devnull_out;
    }

    // Broadcast <n first
    if (user_in_id != -1 && !up_in_err) {
        int src_idx = user_in_id - 1;
        char bmsg[2048];
        snprintf(bmsg, sizeof(bmsg),
                 "*** %s (#%d) just received from %s (#%d) by '%s' ***\n",
                 Clients[id].name, my_id,
                 Clients[src_idx].name, user_in_id,
                 orig_line);
        broadcast(bmsg);
    }
    // Broadcast >n second
    if (user_out_id != -1 && !up_out_err) {
        int dst_idx = user_out_id - 1;
        char bmsg[2048];
        snprintf(bmsg, sizeof(bmsg),
                 "*** %s (#%d) just piped '%s' to %s (#%d) ***\n",
                 Clients[id].name, my_id,
                 orig_line,
                 Clients[dst_idx].name, user_out_id);
        broadcast(bmsg);
    }

    /* Execute the command */
    int status = 1;
    if (args[0] != NULL && !up_in_err) {
        int cmd_start = 0;
        int i;
        for (i = 0; args[i] != NULL && !is_msg_builtin; i++) {
            bool err = false;
            int num = parse_num_pipe(args[i], &err);
            if (num != -1) {
                args[i] = NULL;
                status = execute_num_pipe(&args[cmd_start], num, err, id, up_in_fd, -1);
                if (status != 1) goto done;
                int nc = Clients[id].cur_line % MAX_NP;
                if (Clients[id].np_table[nc].use) {
                    close(Clients[id].np_table[nc].write_fd);
                    Clients[id].np_table[nc].write_fd = -1;
                }
                cmd_start = i + 1;
                up_in_fd = -1; // user pipe in only used in first cmd
            }
        }

        if (args[cmd_start] != NULL) {
            int pipe_num = 0;
            for (i = cmd_start; args[i] != NULL && !is_msg_builtin; i++)
                if (!strcmp(args[i], "|")) pipe_num++;

            if (pipe_num > 0)
                status = execute_pipe(&args[cmd_start], pipe_num, STDOUT_FILENO,
                                      false, false, id, up_in_fd, up_out_fd);
            else
                status = execute_single_cmd(&args[cmd_start], STDOUT_FILENO,
                                            false, false, id, up_in_fd, up_out_fd);
        }
    }

done:
    /* Close write end of user pipe out (keep read end for receiver) */
    if (user_out_id != -1 && !up_out_err) {
        int dst_idx = user_out_id - 1;
        close(UserPipe[my_idx][dst_idx].write_fd);
        UserPipe[my_idx][dst_idx].write_fd = -1;
    }

    /* Close read end of user pipe in (done reading) */
    if (user_in_id != -1 && !up_in_err) {
        int src_idx = user_in_id - 1;
        close(UserPipe[src_idx][my_idx].read_fd);
        UserPipe[src_idx][my_idx].read_fd = -1;
        UserPipe[src_idx][my_idx].use = 0;
    }

    if (devnull_in  != -1) close(devnull_in);
    if (devnull_out != -1) close(devnull_out);
    return status;
}

void execute_for_client(int id, char *line) {
    char orig_line[15002];
    strncpy(orig_line, line, sizeof(orig_line) - 1);
    orig_line[sizeof(orig_line) - 1] = '\0';

    char **args = parse_line(line, id);
    if (args[0] == NULL) { free(args); return; }

    int status = execute(args, id, orig_line);
    free(args);
    if (status == 0)
        handle_disconnect(id);
}

void handle_disconnect(int id) {
    char bmsg[64];
    snprintf(bmsg, sizeof(bmsg), "*** User '%s' left. ***\n", Clients[id].name);

    int fd = Clients[id].fd;
    FD_CLR(fd, &master_set);
    close(fd);

    if (Clients[id].env) {
        for (int i = 0; Clients[id].env[i]; i++)
            free(Clients[id].env[i]);
        free(Clients[id].env);
        Clients[id].env = NULL;
    }

    /* Close all user pipes involving this user */
    for (int i = 0; i < MAX_USERS; i++) {
        if (UserPipe[id][i].use) {
            if (UserPipe[id][i].read_fd  != -1) close(UserPipe[id][i].read_fd);
            if (UserPipe[id][i].write_fd != -1) close(UserPipe[id][i].write_fd);
            UserPipe[id][i].use = 0;
            UserPipe[id][i].read_fd = UserPipe[id][i].write_fd = -1;
        }
        if (UserPipe[i][id].use) {
            if (UserPipe[i][id].read_fd  != -1) close(UserPipe[i][id].read_fd);
            if (UserPipe[i][id].write_fd != -1) close(UserPipe[i][id].write_fd);
            UserPipe[i][id].use = 0;
            UserPipe[i][id].read_fd = UserPipe[i][id].write_fd = -1;
        }
    }

    /* Close number pipes */
    for (int j = 0; j < MAX_NP; j++) {
        if (Clients[id].np_table[j].use) {
            if (Clients[id].np_table[j].read_fd  != -1) close(Clients[id].np_table[j].read_fd);
            if (Clients[id].np_table[j].write_fd != -1) close(Clients[id].np_table[j].write_fd);
            Clients[id].np_table[j].use = 0;
            Clients[id].np_table[j].read_fd = Clients[id].np_table[j].write_fd = -1;
        }
    }

    Clients[id].fd = -1;
    Clients[id].id = -1;

    broadcast(bmsg);
}

void handle_new_client() {
    struct sockaddr_in cliaddr;
    socklen_t clilen = sizeof(cliaddr);
    int new_fd = accept(server_fd, (struct sockaddr *)&cliaddr, &clilen);
    if (new_fd < 0) return;

    int idx = find_free_slot();
    if (idx == -1) { close(new_fd); return; }

    Clients[idx].fd       = new_fd;
    Clients[idx].id       = idx + 1;
    Clients[idx].port     = ntohs(cliaddr.sin_port);
    inet_ntop(AF_INET, &cliaddr.sin_addr, Clients[idx].ip, INET_ADDRSTRLEN);
    strcpy(Clients[idx].name, "(no name)");
    Clients[idx].cur_line = 0;
    Clients[idx].buf_len  = 0;

    for (int j = 0; j < MAX_NP; j++) {
        Clients[idx].np_table[j].read_fd  = -1;
        Clients[idx].np_table[j].write_fd = -1;
        Clients[idx].np_table[j].use      = 0;
    }

    Clients[idx].env = malloc(sizeof(char *));
    Clients[idx].env[0] = NULL;
    char *sa[] = {"setenv", "PATH", "bin:."};
    builtin_setenv(sa, idx);

    FD_SET(new_fd, &master_set);
    if (new_fd > max_fd) max_fd = new_fd;

    write_to(new_fd, "****************************************\n"
                     "** Welcome to the information server. **\n"
                     "****************************************\n");

    char bmsg[256];
    snprintf(bmsg, sizeof(bmsg), "*** User '(no name)' entered from %s:%d. ***\n",
             Clients[idx].ip, Clients[idx].port);
    broadcast(bmsg);

    write_to(new_fd, "% ");
}

void handle_client_input(int id) {
    int fd = Clients[id].fd;
    char *buf = Clients[id].buf;
    int *blen = &Clients[id].buf_len;

    int n = read(fd, buf + *blen, sizeof(Clients[id].buf) - *blen - 1);
    if (n <= 0) { handle_disconnect(id); return; }
    *blen += n;
    buf[*blen] = '\0';

    char *newline;
    while ((newline = strchr(buf, '\n')) != NULL) {
        *newline = '\0';
        char line[15002];
        strcpy(line, buf);

        int len = strlen(line);
        if (len > 0 && line[len - 1] == '\r')
            line[len - 1] = '\0';

        int used = (newline - buf) + 1;
        *blen -= used;
        memmove(buf, newline + 1, *blen); // move remaining cmd to the head of buf
        buf[*blen] = '\0';

        execute_for_client(id, line);

        if (Clients[id].id == -1) break;
        usleep(1000);
        write_to(Clients[id].fd, "% ");
    }
}

void sigchld_handler(int sig) {
    while (waitpid(-1, NULL, WNOHANG) > 0);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "Usage: %s <port>\n", argv[0]); return 1; }

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in servaddr;
    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family      = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port        = htons(atoi(argv[1]));

    bind(server_fd, (struct sockaddr *)&servaddr, sizeof(servaddr));
    listen(server_fd, 30);
    signal(SIGCHLD, sigchld_handler);

    for (int i = 0; i < MAX_USERS; i++) {
        Clients[i].fd = -1;
        Clients[i].id = -1;
    }
    memset(UserPipe, 0, sizeof(UserPipe));
    for (int i = 0; i < MAX_USERS; i++)
        for (int j = 0; j < MAX_USERS; j++) {
            UserPipe[i][j].read_fd  = -1;
            UserPipe[i][j].write_fd = -1;
        }

    FD_ZERO(&master_set);
    FD_SET(server_fd, &master_set);
    max_fd = server_fd;

    while (1) {
        fd_set rfds = master_set;
        if (select(max_fd + 1, &rfds, NULL, NULL, NULL) < 0) continue;

        if (FD_ISSET(server_fd, &rfds))
            handle_new_client();

        for (int i = 0; i < MAX_USERS; i++)
            if (Clients[i].fd != -1 && FD_ISSET(Clients[i].fd, &rfds))
                handle_client_input(i);
    }

    return 0;
}

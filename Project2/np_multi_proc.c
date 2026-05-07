#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/shm.h>
#include <sys/ipc.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define MAX_USERS 30
#define MAX_NP 1000
#define MSG_BUF_SIZE 65536
#define TOK_BUFFER_SIZE 64
#define MAX_GROUPS 20
#define MAX_GROUP_NAME 32

extern char **environ;
char **env;
static int server_fd;

/* Shared memory */
typedef struct {
    int used;
    int id;
    pid_t pid;
    int fd;
    char name[21];
    int port;
    char ip[INET_ADDRSTRLEN];
    char  msg_buf[MSG_BUF_SIZE];
    int msg_len;
    volatile int has_msg; // volatile -> force compiler to access data from register, not from cache.
} clientInfo;

typedef struct {
    int used;
    char name[MAX_GROUP_NAME];
    int members[MAX_USERS];
    int member_count;
} GroupInfo;

typedef struct {
    clientInfo clients[MAX_USERS];
    GroupInfo groups[MAX_GROUPS];
} SharedMem;

SharedMem *shm;
int shmid;

/* per-process info */
typedef struct {
    int read_fd;
    int write_fd;
    int use;
} NumberPipeEntry;

static NumberPipeEntry np_table[MAX_NP];
static int cur_line = 0;
static int self_fd = -1, self_idx = -1;
static int dummy_read_fd[MAX_USERS];

static void write_to(int fd, const char *msg) {
    write(fd, msg, strlen(msg));
}

static void append_message(int target_id, const char *msg, int len){
    clientInfo *ci = &shm->clients[target_id];
    if (!ci->used) return;
    int space = MSG_BUF_SIZE - ci->msg_len;
    int to_copy = (len < space) ? len : space;
    if (to_copy <= 0) return;
    memcpy(ci->msg_buf + ci->msg_len, msg, to_copy);
    ci->msg_len += to_copy;
    ci->has_msg = 1;
    if(ci->pid > 0) kill(ci->pid, SIGUSR1); // send SIGUSR1 signal to target id client
}

static void broadcast(const char *msg) {
    int len = strlen(msg);
    for (int i = 0; i < MAX_USERS; i++)
        if (shm->clients[i].used){
            //if (i == self_idx)
            //    write(self_fd, msg, len);
            //else
                append_message(i, msg, len);
        }
    usleep(1000);
}

static void flush_messages() {
    if (self_idx < 0) return;

    clientInfo *ci = &shm->clients[self_idx];
    if(ci->has_msg){
        write(ci->fd, ci->msg_buf, ci->msg_len);
        ci->has_msg = 0;
        ci->msg_len = 0;
    }
}

/* Forward declarations */
int builtin_help(char **args);
int builtin_exit(char **args);
int builtin_setenv(char **args);
int builtin_printenv(char **args);
int builtin_who(char **args);
int builtin_tell(char **args);
int builtin_yell(char **args);
int builtin_name(char **args);
int builtin_group(char **args);
int builtin_grouptell(char **args);

char *builtin_str[] = {"help", "exit", "setenv", "printenv", "who", "tell", "yell", "name", "group", "grouptell"};

// It’s an array of function pointers (that take array of strings and int, return an int)
int (*builtin_func[])(char **) = {
    &builtin_help, &builtin_exit, &builtin_setenv, &builtin_printenv,
    &builtin_who, &builtin_tell, &builtin_yell, &builtin_name,
    &builtin_group, &builtin_grouptell
};

int builtin_num() {
    return sizeof(builtin_str) / sizeof(char *);
}

int builtin_help(char **args) {
    write_to(self_fd, "Network Programming Project 2, made by kjhsieh.\n");
    write_to(self_fd, "Type program names and arguments, and hit enter.\n");
    return 1;
}

int builtin_exit(char **args) {
    return 0;
}

int builtin_setenv(char **args) {
    if (args[1] == NULL || args[2] == NULL) {
        write_to(self_fd, "usage: setenv <name> <value>\n");
        return 1;
    }
    char *var = args[1], *value = args[2];
    int len = strlen(var);
    char *new_entry = malloc(len + strlen(value) + 2); // +2 for '=' & '\0'
    if (!new_entry) return 1;
    sprintf(new_entry, "%s=%s", var, value); // Write var=value to new_entry
    int i;
    for (i = 0; env[i]; i++) {
        if (!strncmp(var, env[i], len) && env[i][len] == '=') {
            free(env[i]);
            env[i] = new_entry;
            return 1;
        }
    }
    char **new_env = malloc((i + 2) * sizeof(char *));
    if (!new_env) { free(new_entry); return 1; }
    for (i = 0; env[i]; i++) new_env[i] = env[i];
    new_env[i] = new_entry;
    new_env[i + 1] = NULL; // NULL-terminated
    free(env);
    env = new_env;
    return 1;
}

int builtin_printenv(char **args) {
    char *var = args[1];
    for (int i = 0; env[i]; i++) {
        char *str = env[i];
        if (var == NULL) {
            write_to(self_fd, str);
            write_to(self_fd, "\n");
        } else {
            int len = strlen(var);
            if (!strncmp(var, str, len) && str[len] == '=') {
                write(self_fd, str + len + 1, strlen(str) - (len + 1));
                write_to(self_fd, "\n");
                break;
            }
        }
    }
    return 1;
}

int builtin_who(char **args) {
    write_to(self_fd, "<ID>\t<fd>\t<nickname>\t<IP:port>\t<indicate me>\n");
    for (int i = 0; i < MAX_USERS; i++) {
        if (!shm->clients[i].used) continue;
        char line[512];
        if (i == self_idx)
            snprintf(line, sizeof(line), "%d\t%d\t%s\t%s:%d\t<-me\n",
                     shm->clients[i].id, shm->clients[i].fd, shm->clients[i].name,
                     shm->clients[i].ip, shm->clients[i].port);
        else
            snprintf(line, sizeof(line), "%d\t%d\t%s\t%s:%d\n",
                     shm->clients[i].id, shm->clients[i].fd, shm->clients[i].name,
                     shm->clients[i].ip, shm->clients[i].port);
        write_to(self_fd, line);
    }
    return 1;
}

int builtin_tell(char **args) {
    if (args[1] == NULL) return 1;
    int target_id = atoi(args[1]);
    if (target_id < 1 || target_id > MAX_USERS || !shm->clients[target_id - 1].used) {
        // sender/receiver does not exist
        char msg[64];
        snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", target_id);
        write_to(self_fd, msg);
        return 1;
    }
    char message[1100] = "";
    for (int i = 2; args[i] != NULL; i++) {
        if (i > 2) strncat(message, " ", sizeof(message) - strlen(message) - 1);
        strncat(message, args[i], sizeof(message) - strlen(message) - 1);
    }
    char msg[1300];
    snprintf(msg, sizeof(msg), "*** %s told you ***: %s\n", shm->clients[self_idx].name, message);
    if (target_id-1 == self_idx)
        write_to(self_fd, msg);
    else
        append_message(target_id-1, msg, strlen(msg));
    return 1;
}

int builtin_yell(char **args) {
    char message[1100] = "";
    for (int i = 1; args[i] != NULL; i++) {
        if (i > 1) strncat(message, " ", sizeof(message) - strlen(message) - 1);
        strncat(message, args[i], sizeof(message) - strlen(message) - 1);
    }
    char msg[1300];
    snprintf(msg, sizeof(msg), "*** %s yelled ***: %s\n", shm->clients[self_idx].name, message);
    broadcast(msg);
    return 1;
}

int builtin_name(char **args) {
    if (args[1] == NULL) return 1;
    char *new_name = args[1];
    for (int i = 0; i < MAX_USERS; i++) {
        if (shm->clients[i].used && i != self_idx && strcmp(shm->clients[i].name, new_name) == 0) {
            // the name CAN NOT be the same as other users’ name
            char msg[64];
            snprintf(msg, sizeof(msg), "*** User '%s' already exists. ***\n", new_name);
            write_to(self_fd, msg);
            return 1;
        }
    }
    strncpy(shm->clients[self_idx].name, new_name, 20);
    shm->clients[self_idx].name[20] = '\0';
    char msg[256];
    snprintf(msg, sizeof(msg), "*** User from %s:%d is named '%s'. ***\n",
             shm->clients[self_idx].ip, shm->clients[self_idx].port, new_name);
    broadcast(msg);
    return 1;
}

int builtin_group(char **args) {
    if (args[1] == NULL || args[2] == NULL) {
        write_to(self_fd, "usage: group <group_name> <userID> [userID ...]\n");
        return 1;
    }
    char *group_name = args[1];

    /* Find existing group with same name, or a free slot */
    int gidx = -1;
    for (int i = 0; i < MAX_GROUPS; i++) {
        if (shm->groups[i].used && strcmp(shm->groups[i].name, group_name) == 0) {
            gidx = i;
            break;
        }
    }
    if (gidx == -1) {
        for (int i = 0; i < MAX_GROUPS; i++) {
            if (!shm->groups[i].used) { gidx = i; break; }
        }
    }
    if (gidx == -1) {
        write_to(self_fd, "*** Error: too many groups. ***\n");
        return 1;
    }

    /* Validate members and collect 0-based indices */
    int members[MAX_USERS];
    int member_count = 0;
    for (int i = 2; args[i] != NULL; i++) {
        int uid = atoi(args[i]);
        if (uid < 1 || uid > MAX_USERS || !shm->clients[uid - 1].used) {
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", uid);
            write_to(self_fd, msg);
            return 1;
        }
        members[member_count++] = uid - 1;
    }

    shm->groups[gidx].used = 1;
    strncpy(shm->groups[gidx].name, group_name, MAX_GROUP_NAME - 1);
    shm->groups[gidx].name[MAX_GROUP_NAME - 1] = '\0';
    shm->groups[gidx].member_count = member_count;
    for (int i = 0; i < member_count; i++)
        shm->groups[gidx].members[i] = members[i];

    char msg[256];
    snprintf(msg, sizeof(msg), "*** Group '%s' created. ***\n", group_name);
    write_to(self_fd, msg);
    return 1;
}

int builtin_grouptell(char **args) {
    if (args[1] == NULL || args[2] == NULL) {
        write_to(self_fd, "usage: grouptell <group_name> <message>\n");
        return 1;
    }
    char *group_name = args[1];

    int gidx = -1;
    for (int i = 0; i < MAX_GROUPS; i++) {
        if (shm->groups[i].used && strcmp(shm->groups[i].name, group_name) == 0) {
            gidx = i;
            break;
        }
    }
    if (gidx == -1) {
        char msg[64];
        snprintf(msg, sizeof(msg), "*** Error: group '%s' does not exist. ***\n", group_name);
        write_to(self_fd, msg);
        return 1;
    }

    /* Check sender is a member of the group */
    GroupInfo *g = &shm->groups[gidx];
    int is_member = 0;
    for (int i = 0; i < g->member_count; i++) {
        if (g->members[i] == self_idx) { is_member = 1; break; }
    }
    if (!is_member) {
        char msg[64];
        snprintf(msg, sizeof(msg), "*** Error: you are not in group '%s'. ***\n", group_name);
        write_to(self_fd, msg);
        return 1;
    }

    char message[1100] = "";
    for (int i = 2; args[i] != NULL; i++) {
        if (i > 2) strncat(message, " ", sizeof(message) - strlen(message) - 1);
        strncat(message, args[i], sizeof(message) - strlen(message) - 1);
    }
    char msg[1300];
    snprintf(msg, sizeof(msg), "*** %s told group %s ***: %s\n",
             shm->clients[self_idx].name, group_name, message);

    for (int i = 0; i < g->member_count; i++) {
        int midx = g->members[i];
        if (midx >= 0 && midx < MAX_USERS && shm->clients[midx].used) {
            if (midx == self_idx)
                write_to(self_fd, msg);
            else
                append_message(midx, msg, strlen(msg));
        }
    }
    return 1;
}

static int find_free_slot(){
    for(int i = 0; i < MAX_USERS; i++)
        if(!shm->clients[i].used)
            return i;
    return -1;
}

char **parse_line(char *line) {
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

int launch(char **args, int output_fd, bool number_pipe, bool number_pipe_err, int up_in_fd, int up_out_fd) {
    int cur = cur_line % MAX_NP;
    char *filename = NULL;
    if (parse_redirec(args, &filename) == -1) {
        write_to(self_fd, "Enter a filename after '>'.\n");
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); _exit(EXIT_FAILURE); }
    else if (pid == 0) {
        // Child process
        // set stdio to client socket 
        dup2(self_fd, STDIN_FILENO);
        dup2(self_fd, STDOUT_FILENO);
        dup2(self_fd, STDERR_FILENO);

        // stdin
        if (np_table[cur].use)
            dup2(np_table[cur].read_fd, STDIN_FILENO);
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
        close(server_fd);
        for (int j = 0; j < MAX_NP; j++)
            if (np_table[j].use) {
                close(np_table[j].read_fd);
                close(np_table[j].write_fd);
            }
        if(number_pipe) close(output_fd);
        if(up_in_fd != -1) close(up_in_fd);
        if(up_out_fd != -1) close(up_out_fd);

        environ = env;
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

    if (np_table[cur].use) {
        close(np_table[cur].read_fd);
        np_table[cur].read_fd = -1;
        np_table[cur].use = 0;
    }
    cur_line++;
    return 1;
}

int execute_single_cmd(char **args, int output_fd, bool number_pipe, bool number_pipe_err, int up_in_fd, int up_out_fd) {
    if (args[0] == NULL) return 1;

    for (int i = 0; i < builtin_num(); i++) {
        if (!strcmp(builtin_str[i], args[0])) {
            // Messaging builtins first, cause no pipe and redirect
            if (!strcmp(builtin_str[i], "who")       || !strcmp(builtin_str[i], "tell") ||
                !strcmp(builtin_str[i], "yell")      || !strcmp(builtin_str[i], "name") ||
                !strcmp(builtin_str[i], "group")     || !strcmp(builtin_str[i], "grouptell")) {
                int cur = cur_line % MAX_NP;
                int status = (*builtin_func[i])(args);
                if (np_table[cur].use) {
                    close(np_table[cur].read_fd);
                    np_table[cur].read_fd = -1;
                    np_table[cur].use = 0;
                }
                cur_line++;
                return status;
            }

            int old_in = -1, old_out = -1, old_err = -1;
            char *filename = NULL;
            if (parse_redirec(args, &filename) == -1) {
                write_to(self_fd, "Enter a filename after '>'.\n");
                return 1;
            }

            int cur = cur_line % MAX_NP;

            if (np_table[cur].use) {
                old_in = dup(STDIN_FILENO);
                dup2(np_table[cur].read_fd, STDIN_FILENO);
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

            int status = (*builtin_func[i])(args);

            // stdin and stdout recovery
            if (old_in  != -1) { dup2(old_in,  STDIN_FILENO);  close(old_in); }
            if (old_out != -1) { dup2(old_out, STDOUT_FILENO); close(old_out); }
            if (old_err != -1) { dup2(old_err, STDERR_FILENO); close(old_err); }

            if (np_table[cur].use) {
                close(np_table[cur].read_fd);
                np_table[cur].read_fd = -1;
                np_table[cur].use = 0;
            }
            cur_line++;
            return status;
        }
    }

    return launch(args, output_fd, number_pipe, number_pipe_err, up_in_fd, up_out_fd);
}

int execute_pipe(char **args, int pipe_num, int output_fd, bool number_pipe, bool number_pipe_err, int up_in_fd, int up_out_fd) {
    int cmd_count = 1, cur = cur_line % MAX_NP;
    char **cmds[pipe_num + 1];
    char *filename = NULL;
    if (parse_redirec(args, &filename) == -1) {
        write_to(self_fd, "Enter a filename after '>'.\n");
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
            dup2(self_fd, STDIN_FILENO);
            dup2(self_fd, STDOUT_FILENO);
            dup2(self_fd, STDERR_FILENO);

            // stdin 
            if (i == 0 && np_table[cur].use)
                dup2(np_table[cur].read_fd, STDIN_FILENO);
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
            if(prev_pipe[0] != -1) { close(prev_pipe[0]); close(prev_pipe[1]); }
            if(i != cmd_count - 1) { close(cur_pipe[0]); close(cur_pipe[1]); }
            if(number_pipe) close(output_fd);
            if(up_in_fd != -1) close(up_in_fd);
            if(up_out_fd != -1) close(up_out_fd);
            close(server_fd);
            for (int j = 0; j < MAX_NP; j++)
                if (np_table[j].use) {
                    close(np_table[j].read_fd);
                    close(np_table[j].write_fd);
                }

            environ = env;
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

    if (np_table[cur].use) {
        close(np_table[cur].read_fd);
        np_table[cur].read_fd = -1;
        np_table[cur].use = 0;
    }
    cur_line++;
    return 1;
}

int execute_num_pipe(char **args, int num, bool err, int up_in_fd, int up_out_fd) {
    int target = (cur_line + num) % MAX_NP;
    if (!np_table[target].use) {
        int pipefd[2];
        if (pipe(pipefd) < 0) { perror("pipe"); exit(EXIT_FAILURE); }
        np_table[target].read_fd  = pipefd[0];
        np_table[target].write_fd = pipefd[1];
        np_table[target].use = 1;
    }
    int output_fd = np_table[target].write_fd;

    int pipe_num = 0;
    for (int i = 0; args[i] != NULL; i++)
        if (!strcmp(args[i], "|")) pipe_num++;

    if (pipe_num > 0)
        return execute_pipe(args, pipe_num, output_fd, true, err, up_in_fd, -1);
    else
        return execute_single_cmd(args, output_fd, true, err, up_in_fd, -1);
}

static void fifo_path(char *buf, int sender_id, int receiver_id) {
    snprintf(buf, 64, "user_pipe/%d-%d", sender_id, receiver_id);
}

int fifo_exists(int sender_id, int receiver_id) { /* 1-based */
    char path[64];
    fifo_path(path, sender_id, receiver_id);
    return access(path, F_OK) == 0; // exist then access return 0, F_OK -> don't care about rw, care about file exist or not
}

void remove_fifo(int sender_id, int receiver_id) {
    char path[64];
    fifo_path(path, sender_id, receiver_id);
    unlink(path); // unlink == rm in CLI
}

int open_fifo_write(int sender_id, int receiver_id) {
    char path[64];
    fifo_path(path, sender_id, receiver_id);
    int fd = open(path, O_WRONLY);
    char log[128];
    snprintf(log, sizeof(log), "open_fifo_write %s → fd=%d\n", path, fd);
    write(2, log, strlen(log));
    return fd;
}

int open_fifo_read(int sender_id, int receiver_id) {
    char path[64];
    fifo_path(path, sender_id, receiver_id);
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    char log[128];
    snprintf(log, sizeof(log), "open_fifo_read %s → fd=%d\n", path, fd);
    write(2, log, strlen(log));
    int flags = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    return fd;
}

int execute(char **args, const char *orig_line) {
    while (waitpid(-1, NULL, WNOHANG) > 0);

    if (args[0] == NULL) return 1;

    int cur = cur_line % MAX_NP;
    if (np_table[cur].use) {
        close(np_table[cur].write_fd);
        np_table[cur].write_fd = -1;
    }

    // Check messaging builtins
    bool is_msg_builtin = args[0] != NULL &&
        (!strcmp(args[0], "who")       || !strcmp(args[0], "tell") ||
         !strcmp(args[0], "yell")      || !strcmp(args[0], "name") ||
         !strcmp(args[0], "group")     || !strcmp(args[0], "grouptell"));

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

    int my_id  = self_idx + 1;   /* 1-based */
    int my_idx = self_idx;               /* 0-based */
    int up_in_fd = -1, up_out_fd = -1;
    bool up_in_err = false, up_out_err = false;

    for (int i = 0; i < MAX_USERS; i++) {
        if (dummy_read_fd[i] != -1 && !fifo_exists(my_id, i + 1)) {
            close(dummy_read_fd[i]);
            dummy_read_fd[i] = -1;
        }
    }

    // <n first
    if (user_in_id != -1) {
        int src_idx = user_in_id - 1;
        if (src_idx < 0 || src_idx >= MAX_USERS || !shm->clients[src_idx].used) { 
            // sender/receiver does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", user_in_id);
            write_to(self_fd, msg);
            up_in_err = true;
        } else if (!fifo_exists(user_in_id, my_id)) {
            // pipe does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: the pipe #%d->#%d does not exist yet. ***\n",
                     user_in_id, my_id);
            write_to(self_fd, msg);
            up_in_err = true;
        } else {
            //char msg[64];
            //snprintf(msg, sizeof(msg), "open %d-%d user pipe\n", user_in_id, my_id);
            //write_to(self_fd, msg);
            up_in_fd = open_fifo_read(user_in_id, my_id);
        }
    }

    // >n second
    if (user_out_id != -1) {
        int dst_idx = user_out_id - 1;
        if (dst_idx < 0 || dst_idx >= MAX_USERS || !shm->clients[dst_idx].used) {
            // sender/receiver does not exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: user #%d does not exist yet. ***\n", user_out_id);
            write_to(self_fd, msg);
            up_out_err = true;
        } else if (fifo_exists(my_id, user_out_id)) {
            // pipe already exist
            char msg[64];
            snprintf(msg, sizeof(msg), "*** Error: the pipe #%d->#%d already exists. ***\n",
                     my_id, user_out_id);
            write_to(self_fd, msg);
            up_out_err = true;
        } else {
            char path[64];
            fifo_path(path, my_id, user_out_id);
            if (mknod(path, S_IFIFO | 0666, 0) < 0 && errno != EEXIST) {
                perror("mknod");
                up_out_err = true;
            }
            if (dummy_read_fd[dst_idx] == -1) {
                dummy_read_fd[dst_idx] = open(path, O_RDONLY | O_NONBLOCK);
            }
            if (!up_out_err)
                up_out_fd = open_fifo_write(my_id, user_out_id);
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
                 shm->clients[self_idx].name, my_id,
                 shm->clients[src_idx].name, user_in_id,
                 orig_line);
        broadcast(bmsg);
    }
    // Broadcast >n second
    if (user_out_id != -1 && !up_out_err) {
        int dst_idx = user_out_id - 1;
        char bmsg[2048];
        snprintf(bmsg, sizeof(bmsg),
                 "*** %s (#%d) just piped '%s' to %s (#%d) ***\n",
                 shm->clients[self_idx].name, my_id,
                 orig_line,
                 shm->clients[dst_idx].name, user_out_id);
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
                status = execute_num_pipe(&args[cmd_start], num, err, up_in_fd, -1);
                if (status != 1) goto done;
                int nc = cur_line % MAX_NP;
                if (np_table[nc].use) {
                    close(np_table[nc].write_fd);
                    np_table[nc].write_fd = -1;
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
                                      false, false, up_in_fd, up_out_fd);
            else
                status = execute_single_cmd(&args[cmd_start], STDOUT_FILENO,
                                            false, false, up_in_fd, up_out_fd);
        }
    }

done:
    if (user_out_id != -1 && !up_out_err) {
        char log[64];
        snprintf(log, sizeof(log), "sender close up_out_fd=%d\n", up_out_fd);
        write(2, log, strlen(log));
        close(up_out_fd);
    }
    if (user_in_id != -1 && !up_in_err) {
        close(up_in_fd);
        remove_fifo(user_in_id, my_id); // delete fifo after read
    }

    if (devnull_in != -1) close(devnull_in);
    if (devnull_out != -1) close(devnull_out);
    return status;
}

void handle_disconnect(){
    char bmsg[64];
    snprintf(bmsg, sizeof(bmsg), "*** User '%s' left. ***\n", shm->clients[self_idx].name);

    if (env) {
        for (int i = 0; env[i]; i++)
            free(env[i]);
        free(env);
        env = NULL;
    }

    for (int i = 1; i <= MAX_USERS; i++) {
        remove_fifo(self_idx + 1, i);
        remove_fifo(i, self_idx + 1);
    }

    for (int i = 0; i < MAX_USERS; i++) {
        if (dummy_read_fd[i] != -1) {
            close(dummy_read_fd[i]);
            dummy_read_fd[i] = -1;
        }
    }

    /* Close number pipes */
    for (int j = 0; j < MAX_NP; j++) {
        if (np_table[j].use) {
            if (np_table[j].read_fd  != -1) close(np_table[j].read_fd);
            if (np_table[j].write_fd != -1) close(np_table[j].write_fd);
            np_table[j].use = 0;
            np_table[j].read_fd = np_table[j].write_fd = -1;
        }
    }

    shm->clients[self_idx].used = 0;
    shm->clients[self_idx].id   = -1;
    shm->clients[self_idx].pid  = 0;

    broadcast(bmsg);
    close(self_fd);
}

void execute_for_client(char *line) {
    char orig_line[15002];
    strncpy(orig_line, line, sizeof(orig_line) - 1);
    orig_line[sizeof(orig_line) - 1] = '\0';

    char **args = parse_line(line);
    if (args[0] == NULL) { free(args); return; }

    int status = execute(args, orig_line);
    free(args);

    if(status == 0) handle_disconnect();
}

void sigchld_handler(int sig){
    while (waitpid(-1, NULL, WNOHANG) > 0);
}

// clean up shm
void cleanup_handler(int sig){
    int i, j;
    for(i = 1; i <= MAX_USERS; i++)
        for(j = 1; j <= MAX_USERS; j++)
            if(i != j && fifo_exists(i, j))
                remove_fifo(i, j);

    shmdt(shm);
    shmctl(shmid, IPC_RMID, NULL);
    exit(0);
}

void sigusr1_handler(int sig){
    if(self_idx < 0) return;

    clientInfo *ci = &shm->clients[self_idx];
    if(ci->has_msg){
        write(ci->fd, ci->msg_buf, ci->msg_len);
        ci->has_msg = 0;
        ci->msg_len = 0;
    }
}

static void setup_signals() {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigusr1_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;  // automatically retry read/write, so no EINTR errno
    sigaction(SIGUSR1, &sa, NULL);
}

void init_local_variables(){
    int i;
    for(i = 0; i < MAX_NP; i++){
        np_table[i].read_fd = -1;
        np_table[i].write_fd = -1;
        np_table[i].use = 0;
    }

    for (i = 0; i < MAX_USERS; i++)
        dummy_read_fd[i] = -1;

    cur_line = 0;

    env = malloc(2 * sizeof(char *));
    if (!env) { write_to(self_fd, "Error: malloc failed\n"); return; }

    env[0] = NULL;
    char *setenv_args[] = {"setenv", "PATH", "bin:."};
    builtin_setenv(setenv_args);
}

void handle_new_client(int idx, int fd){
    self_fd = fd;
    self_idx = idx;
    shm->clients[idx].pid = getpid();

    setup_signals();
    init_local_variables();

    write_to(self_fd, "****************************************\n"
                      "** Welcome to the information server. **\n"
                      "****************************************\n");

    char bmsg[256];
    snprintf(bmsg, sizeof(bmsg), "*** User '(no name)' entered from %s:%d. ***\n",
             shm->clients[self_idx].ip, shm->clients[self_idx].port);
    broadcast(bmsg);

    flush_messages();
    write_to(self_fd, "% ");

    char buf[15002];
    int blen = 0;
    while(1){
        int n = read(self_fd, buf + blen, sizeof(buf) - blen - 1);
        if (n <= 0) { handle_disconnect(); return; }
        blen += n;
        buf[blen] = '\0';

        char *newline;
        while ((newline = strchr(buf, '\n')) != NULL) {
            *newline = '\0';
            char line[15002];
            strcpy(line, buf);

            int len = strlen(line);
            if (len > 0 && line[len - 1] == '\r')
                line[len - 1] = '\0';

            int used = (newline - buf) + 1;
            blen -= used;
            memmove(buf, newline + 1, blen); // move remaining cmd to the head of buf
            buf[blen] = '\0';

            execute_for_client(line);
            if (!shm->clients[self_idx].used) return; // disconnect in execute_for_client()

            flush_messages();
            usleep(1000);
            write_to(self_fd, "% ");
        }
    }
}

int main(int argc, char **argv){
    if (argc < 2) { fprintf(stderr, "Usage: %s <port>\n", argv[0]); return 1; }

    // create shared memory, IPC_PRIVATE -> OS automatically assign a unique key.
    // IPC_CREAT | 0666 → create new key, rw-rw-rw-
    shmid = shmget(IPC_PRIVATE, sizeof(SharedMem), IPC_CREAT | 0666);
    if(shmid < 0){ 
        perror("shmget"); 
        return 1; 
    }
    // attach shmid to process's virtual memory, return ptr
    shm = (SharedMem *)shmat(shmid, NULL, 0); // shmflg 0 -> read + write
    if(shm == (SharedMem *)-1){
        perror("shmat");
        return 1;
    }

    // init
    memset(shm, 0, sizeof(SharedMem));
    for (int i = 0; i < MAX_USERS; i++) {
        shm->clients[i].id      = -1;
        shm->clients[i].pid     = 0;
        shm->clients[i].fd      = -1;
        shm->clients[i].has_msg = 0;
    }
    for (int i = 0; i < MAX_GROUPS; i++)
        shm->groups[i].used = 0;

    // ssock
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(server_fd < 0){ 
        perror("socket"); 
        return 1; 
    }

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
    signal(SIGINT,  cleanup_handler); // Ctrl + C
    signal(SIGTERM, cleanup_handler); // kill

    while(1){
        struct sockaddr_in cliaddr;
        socklen_t clilen = sizeof(cliaddr);
        int connfd = accept(server_fd, (struct sockaddr*)&cliaddr, &clilen);
        if(connfd < 0) continue;

        int new_client_id = find_free_slot();
        if(new_client_id == -1){
            close(connfd);
            continue;
        }

        clientInfo *ci = &shm->clients[new_client_id];
        ci->used = 1;
        ci->fd = connfd;
        ci->id = new_client_id + 1;
        ci->port = ntohs(cliaddr.sin_port);
        ci->has_msg = 0;
        ci->msg_len = 0;
        inet_ntop(AF_INET, &cliaddr.sin_addr, ci->ip, INET_ADDRSTRLEN);
        strcpy(ci->name, "(no name)");

        pid_t pid = fork();
        if(pid < 0){
            perror("fork");
            ci->used = 0;
            close(connfd);
            continue;
        }else if(pid == 0) {
            // Child process
            close(server_fd);
            handle_new_client(new_client_id, connfd);
            exit(0);
        }else{
            // Parent process
            shm->clients[new_client_id].pid = pid;
            close(connfd);
        }
    }


    shmdt(shm);
    shmctl(shmid, IPC_RMID, NULL); // IPC_RMID -> delete shm
    return 0;
}

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>

/* ── Shell variable table ─────────────────────────────────────────── */
#define MAX_VARS 64
typedef struct { char name[64]; char value[256]; } ShellVar;
ShellVar var_table[MAX_VARS];
int var_count = 0;

void set_var(const char *name, const char *value) {
    for (int i = 0; i < var_count; i++) {
        if (!strcmp(var_table[i].name, name)) {
            strncpy(var_table[i].value, value, 255);
            var_table[i].value[255] = '\0';
            return;
        }
    }
    if (var_count < MAX_VARS) {
        strncpy(var_table[var_count].name, name, 63);
        var_table[var_count].name[63] = '\0';
        strncpy(var_table[var_count].value, value, 255);
        var_table[var_count].value[255] = '\0';
        var_count++;
    }
}

const char *get_var(const char *name) {
    for (int i = 0; i < var_count; i++)
        if (!strcmp(var_table[i].name, name))
            return var_table[i].value;
    return NULL;
}

#define MAX_NP 1000
typedef struct {
    int read_fd;
    int write_fd;
    int use;
} NumberPipeEntry;
NumberPipeEntry NumberPipeTable[MAX_NP];
int cur_line = 0;
void init_NumberPipeTable() {
    for (int i = 0; i < MAX_NP; i++) {
        NumberPipeTable[i].read_fd  = -1;
        NumberPipeTable[i].write_fd = -1;
        NumberPipeTable[i].use = 0;
    }
}

extern char **environ;

int builtin_help(char **args);
int builtin_exit(char **args);
int builtin_setenv(char **args);
int builtin_printenv(char **args);

char *builtin_str[] = {"help", "exit", "setenv", "printenv"};

// It’s an array of function pointers (that take array of strings and return an int)
int (*builtin_func[])(char **) = {&builtin_help, &builtin_exit, &builtin_setenv, &builtin_printenv};

int builtin_num(){
    return sizeof(builtin_str) / sizeof(char *);
}

int builtin_help(char **args){
    char *msg = "Network Programming Project 1, made by kjhsieh.\n"; 
    write(STDOUT_FILENO, msg, strlen(msg));
    msg = "Type program names and arguments, and hit enter.\n";
    write(STDOUT_FILENO, msg, strlen(msg));
    msg = "The following are built in:\n";
    write(STDOUT_FILENO, msg, strlen(msg));

    int i;
    for(i=0; i<builtin_num(); i++){
        write(STDOUT_FILENO, "  ", 2);
        write(STDOUT_FILENO, builtin_str[i], strlen(builtin_str[i]));
        write(STDOUT_FILENO, "\n", 1);
    }

    return 1;
}

int builtin_exit(char **args){
    return 0;
}

int builtin_setenv(char **args){
    if(args[1] == NULL || args[2] == NULL) {
        char *msg = "usage: setenv <name> <value>\n";
        write(STDERR_FILENO, msg, strlen(msg));
        return 1;
    }

    char *var = args[1];
    char *value = args[2];
    int i, len = strlen(var);

    char *new_entry = malloc(len + strlen(value) + 2); // +2 for '=' & '\0'
    if(!new_entry){
        perror("malloc");
        return 1;
    }
    sprintf(new_entry, "%s=%s", var, value); // Write var=value to new_entry

    for(i=0; environ[i]; i++){
        if(!strncmp(var, environ[i], len) && environ[i][len] == '='){
            free(environ[i]);
            environ[i] = new_entry;
            return 1;
        }
    }

    char **new_environ = malloc((i+2) * sizeof(char *));
    if(!new_environ){
        perror("malloc");
        free(new_entry);
        return 1;
    }
    
    for(i=0; environ[i]; i++){
        new_environ[i] = environ[i];
    }
    new_environ[i] = new_entry;
    new_environ[i+1] = NULL; // NULL-terminated
    
    free(environ);
    environ = new_environ;

    return 1;
}

int builtin_printenv(char **args){
    int i, j;
    char *var = args[1];

    for(i=0; environ[i]; i++){
        char *str = environ[i];
        if(var == NULL) {
            write(STDOUT_FILENO, str, strlen(str));
            write(STDOUT_FILENO, "\n", 1);
        } else {
            int len = strlen(var);
            if(!strncmp(var, str, len) && str[len] == '='){
                write(STDOUT_FILENO, str + len + 1, strlen(str) - (len + 1));
                write(STDOUT_FILENO, "\n", 1);
                break;
            }
        }
    }
    
    return 1;
}

int parse_redirec(char **args, char **filename){
    int i;
    for(i=0; args[i] != NULL; i++){
        if(!strcmp(args[i], ">")){
            *filename = args[i+1];
            if(*filename == NULL)
                return -1;
            args[i] = NULL;
        }
    }
    return 1;
}

int launch(char **args, int output_fd, bool number_pipe, bool number_pipe_err){
    pid_t wpid, pid;
    int status, cur = cur_line % MAX_NP;;
    char *filename = NULL;
    char *msg;
    if(parse_redirec(args, &filename) == -1){
        msg = "Enter a filename after '>'.\n";
        write(STDERR_FILENO, msg, strlen(msg));
        return 1;
    }

    pid = fork();
    if(pid < 0){
        perror("np_shell"); // system will add ":" and errno
        _exit(EXIT_FAILURE);
    } else if(pid == 0){
        // Child process
        if(filename){
            int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644); // O_TRUNC for overwrite
            if(fd < 0) { 
                perror("open"); 
                _exit(EXIT_FAILURE); 
            }
            dup2(fd, STDOUT_FILENO);
            close(fd);
        }

        if(number_pipe){
            dup2(output_fd, STDOUT_FILENO);
            if(number_pipe_err)
                dup2(output_fd, STDERR_FILENO);
            close(output_fd);
        }

        if(NumberPipeTable[cur].use){
            dup2(NumberPipeTable[cur].read_fd, STDIN_FILENO);
            close(NumberPipeTable[cur].read_fd);
        }

        int j;
        for(j=0; j<MAX_NP; j++){
            if(NumberPipeTable[j].use){
                close(NumberPipeTable[j].read_fd);
                close(NumberPipeTable[j].write_fd);
            }
        }

        if(execvp(args[0], args) == -1){
            msg = "Unknown command: [";
            write(STDERR_FILENO, msg, strlen(msg));
            msg = args[0];
            write(STDERR_FILENO, msg, strlen(msg));
            msg = "].\n";
            write(STDERR_FILENO, msg, strlen(msg));
        }
        _exit(EXIT_FAILURE); // _exit wouldn't do any clean up and flush stdin buffer.
        //exit(EXIT_FAILURE);
    } else {
        // Parent process
        if(!number_pipe){
            do {
                wpid = waitpid(pid, &status, WUNTRACED); // if WUNTRACED bit is set in OPTIONS, return status for stopped children; otherwise don't.
            } while(wpid > 0 && !WIFEXITED(status) && !WIFSIGNALED(status)); // exit when child process is exit or kill by signal
        }
    }

    if(NumberPipeTable[cur].use){
        close(NumberPipeTable[cur].read_fd);
        NumberPipeTable[cur].read_fd = -1;
        NumberPipeTable[cur].use = 0;
    }

    cur_line++;
    return 1;
}

int execute_single_cmd(char **args, int output_fd, bool number_pipe, bool number_pipe_err){
    if(args[0] == NULL)
        return 1;
    
    int i;
    for(i=0; i<builtin_num(); i++){
        if(!strcmp(builtin_str[i], args[0])){
            int fd, old_output_fd, old_input_fd, old_err_fd;
            char *filename = NULL;
            if(parse_redirec(args, &filename) == -1){
                char *msg = "Enter a filename after '>'.\n";
                write(STDERR_FILENO, msg, strlen(msg));
                return 1;
            }
            if(filename){
                fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if(fd < 0) { 
                    perror("open"); 
                    return 1; 
                }
                old_output_fd = dup(1);
                dup2(fd, STDOUT_FILENO);
                close(fd);
            }

            if(output_fd != STDOUT_FILENO){
                old_output_fd = dup(1);
                dup2(output_fd, STDOUT_FILENO);
            }

            if(number_pipe_err){
                old_err_fd = dup(2);
                dup2(output_fd, STDERR_FILENO);
            }

            int cur = cur_line % MAX_NP;
            if(NumberPipeTable[cur].use){
                old_input_fd = dup(0);
                dup2(NumberPipeTable[cur].read_fd, STDIN_FILENO);
            }

            int status = (*builtin_func[i])(args);

            // stdin and stdout recovery
            if(filename){
                dup2(old_output_fd, STDOUT_FILENO);
                close(old_output_fd);
            }
            if(NumberPipeTable[cur].use){
                dup2(old_input_fd, STDIN_FILENO);
                close(old_input_fd);
            }
            if(output_fd != STDOUT_FILENO){
                dup2(old_output_fd, STDOUT_FILENO);
                close(old_output_fd);
                if(number_pipe_err){
                    dup2(old_err_fd, STDERR_FILENO);
                    close(old_err_fd);
                }
            }

            if(NumberPipeTable[cur].use){
                close(NumberPipeTable[cur].read_fd);
                NumberPipeTable[cur].read_fd = -1;
                NumberPipeTable[cur].use = 0;
            }

            cur_line++;
            return status;
        }
    }

    return launch(args, output_fd, number_pipe, number_pipe_err);
}

int execute_pipe(char **args, int pipe_num, int output_fd, bool number_pipe, bool number_pipe_err){
    int i, cmd_count = 1, cur = cur_line % MAX_NP;
    char **cmds[pipe_num+1];
    char *msg;
    char *filename = NULL;
    if(parse_redirec(args, &filename) == -1){
        msg = "Enter a filename after '>'.\n";
        write(STDERR_FILENO, msg, strlen(msg));
        return 1;
    }

    cmds[0] = args;
    for(i=0; args[i] != NULL; i++){
        // Parse cmds
        if(!strcmp(args[i], "|")){
            args[i] = NULL;
            cmds[cmd_count++] = &args[i+1];
        }
    }

    int cur_pipe[2];
    int prev_pipe[2] = {-1, -1};
    pid_t prev_pid = -1;

    for(i=0; i<cmd_count; i++){
        if(i != cmd_count-1){
            if(pipe(cur_pipe) < 0){
                perror("pipe");
                exit(EXIT_FAILURE);
            }
        }

        pid_t pid = fork();
        if(pid < 0){
            perror("np_shell"); // system will add ":" and errno
            _exit(EXIT_FAILURE);
        } else if(pid == 0){
            // Child process
            if(i > 0){
                dup2(prev_pipe[0], STDIN_FILENO); // int dup2(int oldfd, int newfd); newfd points to oldfd
            }
            if (i < pipe_num) {
                dup2(cur_pipe[1], STDOUT_FILENO); 
            }
            if(i == cmd_count-1 && filename){
                int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if(fd < 0) { 
                    perror("open"); 
                    _exit(EXIT_FAILURE);
                }
                dup2(fd, STDOUT_FILENO);
                close(fd);
            }
            if(i == cmd_count-1 && output_fd != STDOUT_FILENO){
                dup2(output_fd, STDOUT_FILENO);
                //close(output_fd);
            }

            if(i == cmd_count-1 && number_pipe_err){
                dup2(output_fd, STDERR_FILENO);
                //close(output_fd);
            }            

            if(i == 0 && NumberPipeTable[cur].use){
                dup2(NumberPipeTable[cur].read_fd, STDIN_FILENO);
                //close(NumberPipeTable[cur].read_fd);
            }

            if(prev_pipe[0] != -1){
                close(prev_pipe[0]);
                close(prev_pipe[1]);
            }
            if(i != cmd_count - 1){
                close(cur_pipe[0]);
                close(cur_pipe[1]);
            }

            int j;
            for(j=0; j<MAX_NP; j++){
                if(NumberPipeTable[j].use){
                    close(NumberPipeTable[j].read_fd);
                    close(NumberPipeTable[j].write_fd);
                }
            }

            if(execvp(cmds[i][0], cmds[i]) == -1){
                msg = "Unknown command: [";
                write(STDERR_FILENO, msg, strlen(msg));
                msg = cmds[i][0];
                write(STDERR_FILENO, msg, strlen(msg));
                msg = "].\n";
                write(STDERR_FILENO, msg, strlen(msg));
                //perror("np_shell");
            }
            _exit(EXIT_FAILURE);
        } else {
            // Parent process
            if(prev_pipe[0] != -1){
                close(prev_pipe[0]);
                close(prev_pipe[1]);

                waitpid(prev_pid, NULL, 0);
            }

            prev_pid = pid;

            // update prev_pipe
            if(i != cmd_count - 1){
                prev_pipe[0] = cur_pipe[0];
                prev_pipe[1] = cur_pipe[1];
            }
        }
    }

    // parent process
    int status;
    pid_t wpid;
    if(!number_pipe){
        do {
            wpid = waitpid(prev_pid, &status, WUNTRACED); // if WUNTRACED bit is set in OPTIONS, return status for stopped children; otherwise don't.
        } while(wpid > 0 && !WIFEXITED(status) && !WIFSIGNALED(status)); // exit when child process is exit or kill by signal
    }

    if(NumberPipeTable[cur].use){
        close(NumberPipeTable[cur].read_fd);
        NumberPipeTable[cur].read_fd = -1;
        NumberPipeTable[cur].use = 0;
    }

    cur_line++;
    return 1;
}

int execute_num_pipe(char **args, int num, bool err){
    int target = (cur_line + num) % MAX_NP;
    if(!NumberPipeTable[target].use){
        int pipefd[2];
        if(pipe(pipefd) < 0){
            perror("pipe");
            exit(EXIT_FAILURE);
        }
        NumberPipeTable[target].read_fd = pipefd[0];
        NumberPipeTable[target].write_fd = pipefd[1];
        NumberPipeTable[target].use = 1;
    }
    int output_fd = NumberPipeTable[target].write_fd;

    int i, pipe_num = 0;
    for(i=0; args[i] != NULL; i++){
        if(!strcmp(args[i], "|"))
            pipe_num++;
    }

    int status;
    if(pipe_num > 0)
        status = execute_pipe(args, pipe_num, output_fd, true, err);
    else
        status = execute_single_cmd(args, output_fd, true, err);

    return status;
}

int parse_num_pipe(char *token, bool *err){
    if(token[0] == '|' && token[1] != '\0'){
        char *end;
        long int num = strtol(token+1, &end, 10); // 10 -> decimal
        if(*end == '\0' && num > 0 && num < 1001){
            return (int)num;
        }
    }

    if(token[0] == '|' && token[1] == '$'){
        const char *c_value = get_var(token+2);  /* token+2 跳過 '|' 和 '$' */
        if(c_value != NULL){
            char *end;
            long int num = strtol(c_value, &end, 10);
            if(*end == '\0' && num > 0 && num < 1001)
                return (int)num;
        }
    }

    if(token[0] == '!' && token[1] != '\0'){
        char *end;
        long int num = strtol(token+1, &end, 10); // 10 -> decimal
        *err = true;
        if(*end == '\0' && num > 0 && num < 1001){
            return (int)num;
        }
    }

    return -1;
}

int execute(char **args){
    while(waitpid(-1, NULL, WNOHANG) > 0); // kill number pipe zombie

    if(args[0] == NULL){
        return 1;
    }

    if (args[1] == NULL) {
        char *eq = strchr(args[0], '=');
        if (eq != NULL && eq != args[0]) { 
            *eq = '\0';
            set_var(args[0], eq + 1);
            *eq = '=';
            cur_line++;
            return 1;
        }
    }

    int cur = cur_line % MAX_NP;
    if(NumberPipeTable[cur].use){
        close(NumberPipeTable[cur].write_fd);
        NumberPipeTable[cur].write_fd = -1;
    }

    int i, cmd_start = 0, status = 1;
    for(i=0; args[i] != NULL; i++){
        bool err = false;
        int num = parse_num_pipe(args[i], &err);
        if(num != -1){
            args[i] = NULL;
            status = execute_num_pipe(&args[cmd_start], num, err);
            if(status != 1)
                return status;
            if(NumberPipeTable[cur_line%MAX_NP].use){
                close(NumberPipeTable[cur_line%MAX_NP].write_fd);
                NumberPipeTable[cur_line%MAX_NP].write_fd = -1;
            }
            cmd_start = i+1;
        }
    }

    if(args[cmd_start] != NULL){
        int pipe_num = 0;
        for(i=cmd_start; args[i] != NULL; i++){
            if(!strcmp(args[i], "|"))
                pipe_num++;
        }

        if(pipe_num > 0)
            status = execute_pipe(&args[cmd_start], pipe_num, STDOUT_FILENO, false, false);
        else
            status = execute_single_cmd(&args[cmd_start], STDOUT_FILENO, false, false);
    }

    /*
    if(NumberPipeTable[cur].use){
        close(NumberPipeTable[cur].read_fd);
        NumberPipeTable[cur].read_fd = -1;
        NumberPipeTable[cur].use = 0;
    }
    */
    
    return status;
}

char* read_line(){
    char *line = NULL;
    ssize_t bufsize = 0;

    if (getline(&line, &bufsize, stdin) == -1){
        if (feof(stdin)) {
            exit(EXIT_SUCCESS);
        } else  {
            perror("readline");
            exit(EXIT_FAILURE);
        }
    }

    return line;
}

#define TOK_BUFFER_SIZE 64
char** parse_line(char *line){
    int buf_size = TOK_BUFFER_SIZE, pos = 0;
    char **tokens = malloc(sizeof(char*) * buf_size);
    char *token;

    if(!tokens){
        char *msg = "np_shell: allocation error\n";
        write(STDERR_FILENO, msg, strlen(msg));
        exit(EXIT_FAILURE);
    }

    token = strtok(line, " \t\n\r\a"); // return ptrs to within the string you give it, and place \0 bytes at the end of each token.  
    while(token != NULL){
        tokens[pos++] = token;

        if(pos >= buf_size){
            buf_size += TOK_BUFFER_SIZE;
            char **tmp = realloc(tokens, sizeof(char*) * buf_size);
            if(!tmp){
                char *msg = "np_shell: allocation error\n";
                write(STDERR_FILENO, msg, strlen(msg));
                free(tokens);
                exit(EXIT_FAILURE);
            } else {
                tokens = tmp;
            }
        }

        token = strtok(NULL, " \t\n\r\a");
    }

    tokens[pos] = NULL; // evecvp needs a null-terminated arr
    return tokens;
}

// Basic loop of a shell -> read, parse, exec
void shell_loop(){
    char *line;
    char **args;
    int status = 1, pipe_num;
    init_NumberPipeTable();

    do{
        usleep(5000);
        write(STDOUT_FILENO, "% ", 2);
        line = read_line(); 
        if(line == NULL){
            free(line);
            break;
        }
        args = parse_line(line);
        status = execute(args);
        //cur_line++;

        free(line);
        free(args);
    } while(status);

    return;
}


int main(int argc, char **argv, char **envp){
    // copy environ to heap enable me to free memory
    int env_count = 0;
    while(environ[env_count]) env_count++;
    char **my_environ = malloc((env_count + 1) * sizeof(char*));
    for(int i = 0; i < env_count; i++)
        my_environ[i] = strdup(environ[i]);
    my_environ[env_count] = NULL;
    environ = my_environ;

    char *setenv_args[] = {"setenv", "PATH", "bin:."};
    builtin_setenv(setenv_args);

    shell_loop();

    return EXIT_SUCCESS;
}
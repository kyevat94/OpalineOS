/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * sh: the OpalineOS shell. Since stage SE3 an ordinary C program on musl (the E5 shell was
 * built on the minimal user/lib library); the real Terminal app comes in stage E10.
 *
 * Built-in commands: help, ls [-l] [DIR], cat FILE..., echo TEXT, touch FILE, mkdir DIR,
 * rmdir DIR, rm FILE, mv OLD NEW, ln [-s] TARGET NAME, cd [DIR], pwd, export NAME=VALUE...,
 * unset NAME..., env, fg, poweroff, reboot, exit [CODE].
 * Anything else runs a program: a path, or a name looked up in $PATH. The shell forks, the
 * child gets its own process group and the terminal, and execve() passes it the environment.
 * The terminal settings (termios) are saved when a program stops and restored afterwards, so a
 * program that left the terminal in raw mode cannot break the prompt.
 *
 * Words: spaces separate them; "double quotes" keep spaces, 'single quotes' keep everything as
 * typed, \ takes the next character as it is. $NAME, ${NAME} and $? (the last exit code) expand,
 * except inside single quotes. "NAME=VALUE" alone sets a variable; "NAME=VALUE program" sets it
 * for that program only. "> FILE" and ">> FILE" at the end of a command redirect the output.
 * Commands separated by ";" run one after the other; "a && b" runs b only if a succeeded, and
 * "a || b" only if it failed. "sh -c LINE" runs one line and exits with its code; "sh FILE" runs
 * the lines of a script; "exec PROGRAM ARG..." replaces the shell with the program.
 *
 * Line editing (arrows, Home/End, Delete, history with Up/Down) is done by the terminal.
 * Leaving the main shell (exit or Ctrl+D) turns the computer off: the kernel does that when
 * the shell it started ends.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define SH_LINE 1024
#define ARGS_MAX 64

extern char **environ;

static int interactive;          /* the shell on the terminal (not "sh -c") */
static int last_status;          /* $? */
static struct termios shell_tio; /* the terminal as the shell wants it */
static int have_tio;

/* Short error names, the same in every program of the shell. */
static const char *err_name(int e) {
    switch (e) {
    case ENOENT: return "ENOENT (no such file or directory)";
    case EBADF: return "EBADF (bad file descriptor)";
    case EEXIST: return "EEXIST (already exists)";
    case ENOTDIR: return "ENOTDIR (not a directory)";
    case EISDIR: return "EISDIR (is a directory)";
    case EINVAL: return "EINVAL (invalid argument)";
    case ENOTEMPTY: return "ENOTEMPTY (directory not empty)";
    case ENAMETOOLONG: return "ENAMETOOLONG (name too long)";
    case EFAULT: return "EFAULT (bad address)";
    case ENOSYS: return "ENOSYS (not implemented)";
    case EACCES: return "EACCES (permission denied)";
    case EPERM: return "EPERM (operation not permitted)";
    case ELOOP: return "ELOOP (too many symbolic links)";
    case EXDEV: return "EXDEV (not on the same file system)";
    case ENOEXEC: return "ENOEXEC (not a program)";
    case ENOSPC: return "ENOSPC (no space left)";
    case ENOMEM: return "ENOMEM (out of memory)";
    default: return strerror(e);
    }
}

static void err(const char *what, const char *arg, int e) {
    fflush(stdout);
    fprintf(stderr, "%s: %s: %s\n", what, arg, err_name(e));
}

static int check(const char *what, int r, const char *arg) {
    if (r < 0) {
        err(what, arg, errno);
        return 1;
    }
    return 0;
}

/* ---- built-in commands -------------------------------------------------------------------- */

static int cmd_ls(int argc, char **argv) {
    int longform = argc > 1 && !strcmp(argv[1], "-l");
    const char *dir = argc > 1 + longform ? argv[1 + longform] : ".";
    DIR *d = opendir(dir);
    if (!d) {
        err("ls", dir, errno);
        return 1;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        const char *suffix = e->d_type == DT_DIR ? "/" : e->d_type == DT_LNK && !longform ? "@" : "";
        if (!longform) {
            printf("%s%s\n", e->d_name, suffix);
            continue;
        }
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        long size = lstat(path, &st) == 0 ? (long)st.st_size : 0;
        if (e->d_type == DT_LNK) {
            char target[512];
            ssize_t n = readlink(path, target, sizeof target - 1);
            target[n > 0 ? n : 0] = 0;
            printf("%10ld  %s -> %s\n", size, e->d_name, target);
        } else {
            printf("%10ld  %s%s\n", e->d_type == DT_DIR ? 0L : size, e->d_name, suffix);
        }
    }
    closedir(d);
    return 0;
}

static int cmd_cat(int argc, char **argv) {
    int status = 0;
    fflush(stdout);
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            err("cat", argv[i], errno);
            status = 1;
            continue;
        }
        static char buf[4096];
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) write(1, buf, (size_t)n);
        if (n < 0) {
            err("cat", argv[i], errno);
            status = 1;
        }
        close(fd);
    }
    return status;
}

static int valid_name(const char *s, size_t len) {
    if (!len || (s[0] >= '0' && s[0] <= '9')) return 0;
    for (size_t i = 0; i < len; i++)
        if (!(s[i] == '_' || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9')))
            return 0;
    return 1;
}

/* "NAME=VALUE": the length of NAME, or 0 if the word is not an assignment. */
static size_t assignment(const char *w) {
    const char *eq = strchr(w, '=');
    return eq && valid_name(w, (size_t)(eq - w)) ? (size_t)(eq - w) : 0;
}

static int set_var(const char *what, const char *w) {
    size_t len = assignment(w);
    if (!len) {
        if (valid_name(w, strlen(w))) return 0;   /* "export NAME": the environment is all there is */
        fflush(stdout);
        fprintf(stderr, "%s: %s: not a valid name\n", what, w);
        return 1;
    }
    char name[256];
    snprintf(name, sizeof name, "%.*s", (int)len, w);
    return check(what, setenv(name, w + len + 1, 1), name);
}

static int cmd_env(void) {
    for (char **e = environ; *e; e++) printf("%s\n", *e);
    return 0;
}

/* ---- help --------------------------------------------------------------------------------- */

/* "help" prints every topic; "help TOPIC" one of them. Colors and paging only on a terminal, so
   "help > FILE" stays plain text. On the terminal the text stops at each screenful (the console
   keeps no lines that scroll off the top): Enter shows the next one, q stops. */

#define HELP_COLUMN 28        /* where the descriptions start */

static FILE *help_out;        /* the text is built in memory, then printed a screenful at a time */
static int help_color;

static const char *hc(const char *sgr) { return help_color ? sgr : ""; }

/* A topic's title; the \f before it marks where a page may break (help_page never prints it). */
static void help_title(const char *text) {
    fprintf(help_out, "\f\n%s%s%s\n\n", hc("\033[1;33m"), text, hc("\033[0m"));
}

/* One line: the command in bright cyan, its arguments in cyan, the description from HELP_COLUMN. */
static void help_item(const char *cmd, const char *args, const char *text) {
    int width = 4 + (int)strlen(cmd) + (*args ? 1 + (int)strlen(args) : 0);
    fprintf(help_out, "    %s%s%s%s%s%s", hc("\033[1;96m"), cmd, hc("\033[0;36m"), *args ? " " : "", args,
            hc("\033[0m"));
    fprintf(help_out, "%*s%s\n", width < HELP_COLUMN ? HELP_COLUMN - width : 2, "", text);
}

/* A program's line, only if the program is installed. */
static void help_program(const char *path, const char *cmd, const char *args, const char *text) {
    if (access(path, X_OK) == 0) help_item(cmd, args, text);
}

static void help_files(void) {
    help_title("Files and folders");
    help_item("ls", "[-l] [DIR]", "list a folder (-l: one entry per line, with details)");
    help_item("cat", "FILE...", "show the contents of files");
    help_item("touch", "FILE", "create an empty file");
    help_item("mkdir", "DIR", "make a folder");
    help_item("rmdir", "DIR", "remove an empty folder");
    help_item("rm", "FILE", "remove a file");
    help_item("mv", "OLD NEW", "rename or move a file or folder");
    help_item("ln", "TARGET NAME", "make a hard link");
    help_item("ln", "-s TARGET NAME", "make a symbolic link");
    help_item("cd", "[DIR]", "go to a folder (alone: the home folder)");
    help_item("pwd", "", "show the current folder");
    help_item("echo", "TEXT", "print text");
}

static void help_variables(void) {
    help_title("Variables");
    help_item("env", "", "show every variable");
    help_item("export", "NAME=VALUE...", "set variables; programs started later get them too");
    help_item("NAME=VALUE", "", "the same as export NAME=VALUE");
    help_item("unset", "NAME...", "remove variables");
    help_item("$NAME  ${NAME}", "", "the value of a variable, inside a command line");
    help_item("$?", "", "the exit code of the last command");
}

static void help_running(void) {
    help_title("Running programs");
    help_item("PROGRAM", "[ARG...]", "run a program by name (from $PATH) or by its path");
    help_item("NAME=VALUE", "PROGRAM", "run a program with one more variable, for it only");
    help_item("exec", "PROGRAM [ARG...]", "replace this shell with the program");
    help_item("fg", "", "continue the program stopped with Ctrl+Z");
    help_item("sh", "-c LINE", "run one command line in a new shell");
    help_item("sh", "FILE", "run the lines of a script");
    help_item("poweroff", "", "turn the computer off");
    help_item("reboot", "", "restart the computer");
    help_item("exit", "[CODE]", "leave the shell (the main shell turns the computer off)");
    help_item("help", "[TOPIC]", "this text, or one topic of it");
}

static void help_programs(void) {
    help_title("Installed programs");
    help_program("/system/bin/python3", "python3", "[FILE]", "Python 3.14 (alone: interactive)");
    help_program("/apps/loadkeys", "loadkeys", "[LAYOUT]", "show or change the keyboard layout (us, us-intl, abnt2)");
    help_program("/apps/hello", "hello", "", "say hello from user space");
    help_program("/apps/fbtest", "fbtest", "paint", "paint a test picture on the screen (Enter: back to text)");
    help_program("/apps/fbtest", "fbtest", "info", "show the screen mode");
    help_program("/apps/inputtest", "inputtest", "", "show keyboard and mouse events (Esc ends)");
    help_program("/apps/kbdtest", "kbdtest", "", "show the bytes of each line typed (q ends)");
    help_program("/apps/posixtest", "posixtest", "", "run the system's POSIX checks");
    help_program("/apps/posixtest", "posixtest", "rawkeys", "show each key as it is pressed (q ends)");
    help_title("Test programs");
    help_program("/apps/fstest", "fstest", "", "check the file system (also run at boot)");
    help_program("/apps/usertest", "usertest", "", "check the system calls (also run at boot)");
    help_program("/apps/crashnull", "crashnull", "", "read address 0: the program ends, the system goes on");
    help_program("/apps/crashkernel", "crashkernel", "", "read kernel memory: the same");
    help_program("/apps/crashpriv", "crashpriv", "", "run a privileged instruction: the same");
}

static void help_lines(void) {
    help_title("Writing command lines");
    help_item("A ; B", "", "run A, then B");
    help_item("A && B", "", "run B only if A succeeded");
    help_item("A || B", "", "run B only if A failed");
    help_item("COMMAND > FILE", "", "send the output to FILE (replacing it)");
    help_item("COMMAND >> FILE", "", "add the output to the end of FILE");
    help_item("\"TEXT\"", "", "keep the spaces ($NAME still expands)");
    help_item("'TEXT'", "", "keep everything as typed");
    help_item("\\", "", "take the next character as it is");
}

static void help_keys(void) {
    help_title("Keys");
    help_item("Left  Right", "", "move in the line");
    help_item("Home  End", "", "go to the start or the end of the line");
    help_item("Backspace  Delete", "", "erase before or under the cursor");
    help_item("Up  Down", "", "bring back earlier lines");
    help_item("Ctrl+C", "", "end the running program");
    help_item("Ctrl+Z", "", "stop the running program (fg continues it)");
    help_item("Ctrl+D", "", "leave the shell (the main shell turns the computer off)");
}

static const struct {
    const char *name;
    void (*print)(void);
} help_topics[] = {
    {"files", help_files}, {"variables", help_variables}, {"running", help_running},
    {"programs", help_programs}, {"lines", help_lines}, {"keys", help_keys},
};

/* Asks for the next page; 0 when the reader typed q (or Ctrl+C, or the input ended). */
static int help_more(void) {
    printf("%s-- Enter: more   q: stop --%s ", hc("\033[7m"), hc("\033[0m"));
    fflush(stdout);
    char answer[64];
    ssize_t n = read(0, answer, sizeof answer);
    printf("\033[A\r\033[K");   /* the prompt line goes away */
    return n > 0 && answer[0] != 'q' && answer[0] != 'Q';
}

/* Prints `text` without its \f marks. On a terminal, a screenful at a time: a page breaks before a
   topic that does not fit in what is left of it, and inside a topic only when the topic alone is
   longer than a page. */
static void help_page(const char *text) {
    struct winsize ws;
    int page = 0;
    if (help_color && isatty(0) && ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 4) page = ws.ws_row - 2;
    int shown = 0;
    for (const char *block = text; *block;) {
        if (*block == '\f') block++;
        const char *next = strchr(block, '\f');
        if (!next) next = block + strlen(block);
        int lines = 0;
        for (const char *c = block; c < next; c++) lines += *c == '\n';
        if (page && shown && shown + lines > page) {
            if (!help_more()) return;
            shown = 0;
        }
        while (block < next) {
            const char *end = memchr(block, '\n', (size_t)(next - block));
            size_t len = end ? (size_t)(end - block) + 1 : (size_t)(next - block);
            if (page && shown == page) {
                if (!help_more()) return;
                shown = 0;
            }
            fwrite(block, 1, len, stdout);
            shown += end != NULL;
            block += len;
        }
    }
}

static int help(int argc, char **argv) {
    help_color = isatty(1);
    char *text = NULL;
    size_t size = 0;
    help_out = open_memstream(&text, &size);
    if (!help_out) return check("help", -1, "");
    size_t ntopics = sizeof help_topics / sizeof help_topics[0];
    int bad = 0;
    if (argc > 1) {
        for (int i = 1; i < argc; i++) {
            size_t t = 0;
            while (t < ntopics && strcmp(argv[i], help_topics[t].name)) t++;
            if (t < ntopics) help_topics[t].print();
            else bad = 1;
        }
    } else {
        struct utsname u;
        const char *version = uname(&u) == 0 ? u.release : "";
        fprintf(help_out, "%sOpalineOS %s%s  %s·  shell help%s\n", hc("\033[1;97m"), version, hc("\033[0m"),
                hc("\033[90m"), hc("\033[0m"));
        for (size_t t = 0; t < ntopics; t++) help_topics[t].print();
    }
    fprintf(help_out, "\n");
    if (bad || argc == 1) {
        fprintf(help_out, "%s", hc("\033[90m"));
        fprintf(help_out, "    help TOPIC shows one part:");
        for (size_t t = 0; t < ntopics; t++) fprintf(help_out, " %s", help_topics[t].name);
        fprintf(help_out, "%s\n\n", hc("\033[0m"));
    }
    fclose(help_out);
    if (bad) {
        fflush(stdout);
        fprintf(stderr, "help: no such topic\n");
    }
    help_page(text);
    free(text);
    return bad;
}

/* ---- programs ----------------------------------------------------------------------------- */

/* The program stopped with Ctrl+Z, if any (one job at a time for now), and its terminal settings. */
static pid_t stopped_pid;
static char stopped_name[64];
static struct termios stopped_tio;

/* Waits for the foreground job, then takes the terminal back as the shell left it. */
static int wait_job(pid_t pid, const char *name) {
    int status = 0;
    while (waitpid(pid, &status, WUNTRACED) < 0 && errno == EINTR) {}
    if (interactive) {
        tcsetpgrp(0, getpgrp());
        if (WIFSTOPPED(status)) tcgetattr(0, &stopped_tio);   /* fg gives it back */
        if (have_tio) tcsetattr(0, TCSADRAIN, &shell_tio);
    }
    if (WIFSTOPPED(status)) {
        stopped_pid = pid;
        snprintf(stopped_name, sizeof stopped_name, "%s", name);
        fprintf(stderr, "[%s stopped; type fg to continue it]\n", name);
        return 128 + WSTOPSIG(status);
    }
    if (pid == stopped_pid) stopped_pid = 0;
    if (!WIFEXITED(status)) {
        if (WTERMSIG(status) != SIGINT) fprintf(stderr, "[%s was stopped by signal %d]\n", name, WTERMSIG(status));
        return 128 + WTERMSIG(status);
    }
    return WEXITSTATUS(status);
}

static int fg(void) {
    if (!stopped_pid) {
        fprintf(stderr, "fg: no stopped program\n");
        return 1;
    }
    pid_t pid = stopped_pid;
    printf("%s\n", stopped_name);
    fflush(stdout);
    tcsetattr(0, TCSADRAIN, &stopped_tio);
    tcsetpgrp(0, pid);   /* the job's group has its leader's pid */
    kill(-pid, SIGCONT);
    return wait_job(pid, stopped_name);
}

/* A name with no "/" is looked up in each directory of $PATH. */
static int find_program(const char *name, char *path, size_t size) {
    if (strchr(name, '/')) {
        snprintf(path, size, "%s", name);
        return access(path, F_OK) == 0 ? 0 : -1;
    }
    const char *p = getenv("PATH");
    if (!p) p = "/apps:/system/bin";
    for (;;) {
        const char *end = strchr(p, ':');
        int len = end ? (int)(end - p) : (int)strlen(p);
        snprintf(path, size, "%.*s/%s", len, len ? p : ".", name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) return 0;
        if (!end) return -1;
        p = end + 1;
    }
}

static const int job_signals[] = {SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU};

/* Runs a program (with "NAME=VALUE" words just for it) and waits for it. */
static int run(char **argv, char **vars, int nvars) {
    char path[1024];
    if (find_program(argv[0], path, sizeof path) < 0) {
        fflush(stdout);
        fprintf(stderr, "%s: command not found\n", argv[0]);
        return 127;
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        err("sh", argv[0], errno);
        return 126;
    }
    if (pid == 0) {
        if (interactive) {
            setpgid(0, 0);            /* a job of its own: the keyboard signals go to it, not to us */
            tcsetpgrp(0, getpid());
        }
        for (unsigned i = 0; i < sizeof job_signals / sizeof job_signals[0]; i++) signal(job_signals[i], SIG_DFL);
        for (int i = 0; i < nvars; i++) set_var("sh", vars[i]);
        execve(path, argv, environ);
        int e = errno;
        err("sh", argv[0], e);
        _exit(e == ENOENT ? 127 : 126);
    }
    if (interactive) {
        setpgid(pid, pid);   /* both sides do it: whichever runs first */
        tcsetpgrp(0, pid);
    }
    return wait_job(pid, argv[0]);
}

static int need_args(int argc, char **argv, int n, const char *usage) {
    if (argc > n) return 0;
    fflush(stdout);
    fprintf(stderr, "%s: usage: %s\n", argv[0], usage);
    return 1;
}

static int execute(int argc, char **argv) {
    /* leading NAME=VALUE words */
    int nvars = 0;
    while (nvars < argc && assignment(argv[nvars])) nvars++;
    if (nvars == argc) {
        int r = 0;
        for (int i = 0; i < nvars; i++) r |= set_var("sh", argv[i]);
        return r;
    }
    char **vars = argv;
    argv += nvars;
    argc -= nvars;

    const char *c = argv[0];
    if (!strcmp(c, "help")) return help(argc, argv);
    if (!strcmp(c, "fg")) return fg();
    if (!strcmp(c, "ls")) return cmd_ls(argc, argv);
    if (!strcmp(c, "cat")) return cmd_cat(argc, argv);
    if (!strcmp(c, "env")) return cmd_env();
    if (!strcmp(c, "echo")) {
        for (int i = 1; i < argc; i++) printf("%s%s", argv[i], i + 1 < argc ? " " : "");
        printf("\n");
        return 0;
    }
    if (!strcmp(c, "export")) {
        if (argc == 1) return cmd_env();
        int r = 0;
        for (int i = 1; i < argc; i++) r |= set_var("export", argv[i]);
        return r;
    }
    if (!strcmp(c, "unset")) {
        for (int i = 1; i < argc; i++) unsetenv(argv[i]);
        return 0;
    }
    if (!strcmp(c, "poweroff")) return check(c, reboot(RB_POWER_OFF), "");
    if (!strcmp(c, "reboot")) return check(c, reboot(RB_AUTOBOOT), "");
    if (!strcmp(c, "pwd")) {
        char buf[1024];
        if (!getcwd(buf, sizeof buf)) return check("pwd", -1, ".");
        printf("%s\n", buf);
        return 0;
    }
    if (!strcmp(c, "cd")) {
        const char *dir = argc > 1 ? argv[1] : getenv("HOME") ? getenv("HOME") : "/home";
        if (check("cd", chdir(dir), dir)) return 1;
        char buf[1024];
        if (getcwd(buf, sizeof buf)) setenv("PWD", buf, 1);
        return 0;
    }
    if (!strcmp(c, "mkdir")) return need_args(argc, argv, 1, "mkdir DIR") || check(c, mkdir(argv[1], 0777), argv[1]);
    if (!strcmp(c, "rmdir")) return need_args(argc, argv, 1, "rmdir DIR") || check(c, rmdir(argv[1]), argv[1]);
    if (!strcmp(c, "rm")) return need_args(argc, argv, 1, "rm FILE") || check(c, unlink(argv[1]), argv[1]);
    if (!strcmp(c, "touch")) {
        if (need_args(argc, argv, 1, "touch FILE")) return 1;
        int fd = open(argv[1], O_WRONLY | O_CREAT, 0666);
        if (fd >= 0) close(fd);
        return check(c, fd, argv[1]);
    }
    if (!strcmp(c, "mv")) return need_args(argc, argv, 2, "mv OLD NEW") || check(c, rename(argv[1], argv[2]), argv[1]);
    if (!strcmp(c, "ln")) {
        int sym = argc > 1 && !strcmp(argv[1], "-s");
        if (need_args(argc, argv, 2 + sym, "ln [-s] TARGET NAME")) return 1;
        const char *target = argv[1 + sym], *name = argv[2 + sym];
        return check(c, sym ? symlink(target, name) : link(target, name), name);
    }
    return run(argv, vars, nvars);
}

/* ---- reading a line ----------------------------------------------------------------------- */

/* Appends $NAME, ${NAME} or $? (p points after the '$'). Returns the characters used from p. */
static size_t expand(const char *p, char *out, size_t *n, size_t size) {
    char name[256], num[16];
    const char *value;
    size_t used;
    if (*p == '?') {
        snprintf(num, sizeof num, "%d", last_status);
        value = num;
        used = 1;
    } else {
        int braced = *p == '{';
        const char *s = p + braced;
        size_t len = 0;
        while (valid_name(s, len + 1)) len++;
        if (!len || (braced && s[len] != '}')) {   /* not a variable: a plain '$' */
            if (*n < size - 1) out[(*n)++] = '$';
            return 0;
        }
        snprintf(name, sizeof name, "%.*s", (int)len, s);
        value = getenv(name);
        used = len + 2 * (size_t)braced;
    }
    for (; value && *value && *n < size - 1; value++) out[(*n)++] = *value;
    return used;
}

/* Splits a line into words (see the top of the file). Returns the number of words. */
static int split(const char *p, char **argv, char *buf, size_t size) {
    int argc = 0;
    size_t n = 0;
    while (*p && argc < ARGS_MAX - 1) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        size_t start = n;
        char quote = 0;
        int quoted = 0;   /* "" is a word; an unquoted $NOTHING is not */
        while (*p && (quote || (*p != ' ' && *p != '\t'))) {
            char ch = *p++;
            if (quote == '\'' && ch != '\'') {
                if (n < size - 1) buf[n++] = ch;
            } else if (ch == quote) {
                quote = 0;
            } else if (!quote && (ch == '"' || ch == '\'')) {
                quote = ch;
                quoted = 1;
            } else if (ch == '\\' && *p && (!quote || *p == '"' || *p == '\\' || *p == '$')) {
                if (n < size - 1) buf[n++] = *p;
                p++;
            } else if (ch == '$') {
                p += expand(p, buf, &n, size);
            } else if (n < size - 1) {
                buf[n++] = ch;
            }
        }
        if (n == start && !quoted) continue;
        buf[n++] = 0;
        argv[argc++] = buf + start;
        if (n >= size) break;
    }
    argv[argc] = NULL;
    return argc;
}

/* Runs one line. Returns 1 if it was "exit" (the code is in last_status). */
static int run_line(const char *line) {
    static char words[SH_LINE * 4];
    char *argv[ARGS_MAX];
    int argc = split(line, argv, words, sizeof words);
    if (!argc) return 0;
    if (!strcmp(argv[0], "exit")) {
        if (argc > 1) last_status = atoi(argv[1]);
        return 1;
    }
    if (!strcmp(argv[0], "exec") && argc > 1) {   /* the program replaces the shell */
        fflush(stdout);
        execvp(argv[1], argv + 1);
        err("sh", argv[1], errno);
        last_status = errno == ENOENT ? 127 : 126;
        return 1;
    }

    /* "> FILE" / ">> FILE" at the end: redirect standard output */
    int saved = -1, out = -1;
    if (argc >= 3 && (!strcmp(argv[argc - 2], ">") || !strcmp(argv[argc - 2], ">>"))) {
        int append = argv[argc - 2][1] == '>';
        /* both descriptors are closed on execve: the program sees only its standard output */
        out = open(argv[argc - 1], O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0666);
        if (out < 0) {
            err("sh", argv[argc - 1], errno);
            last_status = 1;
            return 0;
        }
        argc -= 2;
        argv[argc] = NULL;
        fflush(stdout);
        saved = fcntl(1, F_DUPFD_CLOEXEC, 10);
        dup2(out, 1);
    }
    if (argc) last_status = execute(argc, argv);
    if (saved >= 0) {
        fflush(stdout);
        dup2(saved, 1);
        close(saved);
        close(out);
    }
    return 0;
}

/* Runs a line of commands separated by ";", "&&" and "||" (outside quotes), left to right as
   in POSIX and-or lists: a command skipped by && or || leaves $? as it was. Returns 1 on exit. */
static int run_list(const char *line) {
    static char cmd[SH_LINE];
    char op = ';';   /* the separator before the current command */
    const char *p = line;
    for (;;) {
        size_t n = 0;
        char quote = 0, next = 0;
        for (; *p; p++) {
            if (quote) {
                if (*p == quote) quote = 0;
                else if (quote == '"' && *p == '\\' && p[1] && n < sizeof cmd - 2) cmd[n++] = *p++;
            } else if (*p == '\'' || *p == '"') {
                quote = *p;
            } else if (*p == '\\' && p[1]) {
                if (n < sizeof cmd - 2) cmd[n++] = *p;
                p++;
            } else if (*p == ';' || ((*p == '&' || *p == '|') && p[1] == *p)) {
                next = *p;
                p += *p == ';' ? 1 : 2;
                break;
            }
            if (n < sizeof cmd - 1) cmd[n++] = *p;
        }
        cmd[n] = 0;
        int skip = (op == '&' && last_status != 0) || (op == '|' && last_status == 0);
        if (!skip && run_line(cmd)) return 1;
        if (!next) return 0;
        op = next;
    }
}

static void on_interrupt(int sig) { (void)sig; }

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "-c")) {
        run_list(argv[2]);
        return last_status;
    }
    if (argc >= 2 && argv[1][0] != '-') {   /* sh FILE: runs the lines of a script ("#" lines skipped) */
        FILE *script = fopen(argv[1], "re");
        if (!script) {
            err("sh", argv[1], errno);
            return 127;
        }
        static char sline[SH_LINE];
        while (fgets(sline, sizeof sline, script)) {
            size_t n = strlen(sline);
            if (n && sline[n - 1] == '\n') sline[--n] = 0;
            const char *q = sline + strspn(sline, " \t");
            if (*q == '#') continue;
            if (run_list(sline)) break;
        }
        fclose(script);
        return last_status;
    }
    interactive = 1;
    static char motd[1024];
    int fd = open("/etc/motd", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, motd, sizeof motd - 1);
        if (n > 0) write(1, motd, (size_t)n);
        close(fd);
    }
    printf("Type \"help\" for the list of commands.\n");
    /* the shell itself is not stopped or ended from the keyboard; its programs are (they start
       with the default actions again) */
    for (unsigned i = 0; i < sizeof job_signals / sizeof job_signals[0]; i++) signal(job_signals[i], SIG_IGN);
    /* except that Ctrl+C at the prompt must interrupt the read (no SA_RESTART), so that the loop
       below prints a fresh prompt; the terminal has already thrown the line away */
    struct sigaction sa = {0};
    sa.sa_handler = on_interrupt;
    sigaction(SIGINT, &sa, NULL);
    if (chdir("/home") == 0) setenv("PWD", "/home", 1);
    have_tio = tcgetattr(0, &shell_tio) == 0;

    static char line[SH_LINE];
    int prompt = 1;
    for (;;) {
        if (prompt) {
            char cwd[1024];
            if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
            printf("opaline:%s$ ", cwd);
            fflush(stdout);
        }
        prompt = 1;
        ssize_t n = read(0, line, sizeof line - 1);
        if (n < 0 && errno == EINTR) continue;   /* Ctrl+C: a fresh prompt */
        if (n < 0) {
            /* EIO: the shell is not the terminal's foreground job (a program took the terminal
               and left it). Take it back and read again; only Ctrl+D ends the shell. */
            tcsetpgrp(0, getpgrp());
            usleep(100000);   /* no busy loop if the error stays */
            prompt = 0;
            continue;
        }
        if (n == 0) {
            printf("\n");
            return 0;   /* Ctrl+D */
        }
        line[n] = 0;
        if (line[n - 1] == '\n') line[n - 1] = 0;
        if (run_list(line)) return last_status;
    }
}

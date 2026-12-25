// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// Stands in for defcond and defcon-cli (the name it is started by decides) in test_systemd.py. It is a compiled program because
// the updater looks at which file a process runs. The file "behave" in the data directory says how it acts, for example
//   stop=5         a stop takes five seconds
//   load=3         for three seconds after the start every question is answered with "error code: -28"
//   crash=23.1.2   this version ends right after its start
//   silent=1       questions get no answer
//   answers=23.1.1 it says that it is this version
//   still=1        the height stays the same
//   forbidden=...  this question is refused
//   chain=test     the network it is on
//   state=READY  next_dkg=10  active_dkgs=0  height=1000 (ten blocks more every second)

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef VERSION
#define VERSION "0.0.0"
#endif

static char g_datadir[512] = "";
static volatile sig_atomic_t g_stop = 0;

static void OnStop(int signum) { (void)signum; g_stop = 1; }

static FILE* Open(const char* name, const char* mode)
{
    char path[600];
    snprintf(path, sizeof path, "%s%s%s", name[0] == '/' ? "" : g_datadir, name[0] == '/' ? "" : "/", name);
    return fopen(path, mode);
}

// The value of a key in a file of lines "key=value".
static const char* Get(const char* file, const char* key, const char* otherwise)
{
    static char line[4][256];
    static int slot = 0;
    char* out = line[slot++ % 4];
    FILE* f = Open(file, "r");
    if (!f) return otherwise;
    const size_t length = strlen(key);
    while (fgets(out, 256, f)) {
        if (strncmp(out, key, length) == 0 && out[length] == '=') {
            out[strcspn(out, "\r\n")] = 0;
            fclose(f);
            return out + length + 1;
        }
    }
    fclose(f);
    return otherwise;
}

static long Now() // milliseconds, of a clock that is never set
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void Log(const char* format, ...)
{
    FILE* f = Open("debug.log", "a");
    if (!f) return;
    va_list args;
    va_start(args, format);
    vfprintf(f, format, args);
    va_end(args);
    fputc('\n', f);
    fclose(f);
}

static int Daemon(int background)
{
    if (background) {
        if (fork() > 0) _exit(0);
        setsid();
    }
    signal(SIGTERM, OnStop);
    signal(SIGINT, OnStop);
    FILE* f = Open("running", "w");
    if (!f) return 1;
    fprintf(f, "pid=%d\nversion=%s\nsince=%ld\n", (int)getpid(), VERSION, Now());
    fclose(f);
    if ((f = Open("defcond.pid", "w"))) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }
    Log("start v%s pid %d", VERSION, (int)getpid());
    if (strcmp(Get("behave", "crash", ""), VERSION) == 0) {
        sleep(1);
        Log("Error: Blocks at or above the v23.1 activation height were accepted by an earlier version and have to be validated again.");
        Log("Please restart with -reindex to recover.");
        return 1;
    }
    while (!g_stop) usleep(50000);
    Log("stop begins v%s", VERSION);
    const long begun = Now();
    while (Now() - begun < 1000 * atol(Get("behave", "stop", "0"))) usleep(50000);
    Log("stop is done v%s", VERSION);
    return 0;
}

static int Client(int argc, char** argv, const char* conf, int password)
{
    // The real one reads the settings of the node, writes an empty file if there are none, and creates an address if they say so.
    if (!conf) {
        FILE* f = Open("defcon.conf", "a");
        if (f) fclose(f);
    }
    if (strcmp(Get(conf ? conf : "defcon.conf", "generate", "0"), "0") != 0) {
        FILE* f = Open("addresses", "a");
        if (f) fclose(f);
    }
    char line[256] = "";
    if (password && fgets(line, sizeof line, stdin)) line[strcspn(line, "\n")] = 0;
    if (password && (!line[0] || strcmp(line, Get("defcon.conf", "rpcpassword", "")) != 0)) {
        fprintf(stderr, "error: Authorization failed: Incorrect rpcuser or rpcpassword\n");
        return 1;
    }
    char question[256] = "";
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') continue;
        if (question[0]) strncat(question, " ", sizeof question - strlen(question) - 1);
        strncat(question, argv[i], sizeof question - strlen(question) - 1);
    }
    struct stat info;
    if (geteuid() == 0 && stat(g_datadir, &info) == 0 && info.st_uid != 0) {
        fprintf(stderr, "error: root itself asks the node of somebody else\n");
        return 1;
    }
    const int pid = atoi(Get("running", "pid", "0"));
    if (pid == 0 || kill(pid, 0) != 0 || strcmp(Get("behave", "silent", "0"), "1") == 0) {
        fprintf(stderr, "error: Could not connect to the server 127.0.0.1:9998\n");
        return 1;
    }
    if (strcmp(question, "stop") == 0) {
        kill(pid, SIGTERM);
        printf("DeFCoN Core stopping\n");
        return 0;
    }
    const long up = Now() - atol(Get("running", "since", "0"));
    if (up < 1000 * atol(Get("behave", "load", "0")) || strcmp(Get("behave", "crash", ""), Get("running", "version", "?")) == 0) {
        fprintf(stderr, "error code: -28\nerror message:\nLoading block index %ld\n", up / 1000);
        return 28;
    }
    if (strcmp(question, Get("behave", "forbidden", "")) == 0) {
        fprintf(stderr, "error: server returned HTTP error 403\n");
        return 1;
    }
    if (strcmp(question, "getblockchaininfo") == 0) {
        printf("{\"chain\": \"%s\", \"blocks\": %ld}\n", Get("behave", "chain", "main"), atol(Get("behave", "height", "1000")) + (atol(Get("behave", "still", "0")) ? 0 : up / 100));
    } else if (strcmp(question, "getnetworkinfo") == 0) {
        printf("{\"buildversion\": \"v%s\"}\n", Get("behave", "answers", Get("running", "version", "")));
    } else if (strcmp(question, "mnsync status") == 0) {
        printf("{\"IsSynced\": %s}\n", Get("behave", "synced", "true"));
    } else if (strcmp(question, "quorum dkginfo") == 0) {
        const long next = atol(Get("behave", "next_dkg", "10"));
        printf("{\"active_dkgs\": %s, \"next_dkg\": %ld}\n", Get("behave", "active_dkgs", "0"), next);
    } else if (strcmp(question, "masternode status") == 0 && Get("behave", "state", "")[0]) {
        printf("{\"state\": \"%s\"}\n", Get("behave", "state", ""));
    } else {
        fprintf(stderr, "error code: -32603\nerror message:\nThis node does not run an active masternode.\n");
        return 32603 % 256;
    }
    return 0;
}

int main(int argc, char** argv)
{
    const char* name = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    const char* conf = NULL;
    int background = 0, password = 0;
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "-datadir=", 9) == 0) snprintf(g_datadir, sizeof g_datadir, "%s", argv[i] + 9);
        if (strncmp(argv[i], "-conf=", 6) == 0) conf = argv[i] + 6;
        // Who asks says how to log in, and by that this one finds the data: the cookie is beside them, and the tests give them as the user.
        if (strncmp(argv[i], "-rpccookiefile=", 15) == 0 && strrchr(argv[i], '/')) snprintf(g_datadir, sizeof g_datadir, "%.*s", (int)(strrchr(argv[i], '/') - argv[i] - 15), argv[i] + 15);
        if (strncmp(argv[i], "-rpcuser=", 9) == 0) snprintf(g_datadir, sizeof g_datadir, "%s", argv[i] + 9);
        if (strcmp(argv[i], "-stdinrpcpass") == 0) password = 1;
        if (strncmp(argv[i], "-daemon", 7) == 0) background = 1;
        if (strcmp(argv[i], "-version") == 0) {
            printf("DeFCoN version v%s\nCopyright (C) 2026 The DeFCoN Core developers\n", VERSION);
            return 0;
        }
    }
    if (!g_datadir[0] && conf) snprintf(g_datadir, sizeof g_datadir, "%s", Get(conf, "datadir", ""));
    if (!g_datadir[0]) snprintf(g_datadir, sizeof g_datadir, "%s/.defcon", getenv("HOME") ? getenv("HOME") : "");
    if (strcmp(name, "defcon-cli") == 0) return Client(argc, argv, conf, password);
    return Daemon(background || strcmp(Get("defcon.conf", "daemon", "0"), "1") == 0);
}

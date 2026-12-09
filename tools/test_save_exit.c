// A Commit is handed to the save writer thread (runtime/services/fs.c): a game that quits right after saving must
// still leave that save on the disk. The child process saves, commits and exits at once, with the disk slow to sync.
#include "test_host_fs.h"
#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#endif

int main(int argc, char **argv) {
    assert(argc == 2 || argc == 3);
#ifdef _WIN32
    _set_fmode(_O_BINARY);
#endif
    char path[1200];
    snprintf(path, sizeof path, "%s/slot.bin", argv[1]);
    if (argc == 3) {  // the child
        HostFs fs = {.journaled=true}; strlcpy(fs.root, argv[1], sizeof fs.root);
        Service mount = {.state=&fs};
        IpcResp opened = open_file(&mount, "/slot.bin", 2); assert(!opened.result);
        assert(!write_file(opened.objects[0], "n", 1, 0)); close_file(opened.objects[0]);
        sync_delay_ms = 300;
        IpcReq q = {.cmd=10}; IpcResp r = {0}; filesystem(&mount, &q, &r); assert(!r.result);  // (not commit_mount: no wait)
        exit(0);
    }
    put_file(path, 'o', 32);
#ifdef _WIN32
    char exe[1200], dir[1200];  // (_spawnl passes the arguments unquoted)
    snprintf(exe, sizeof exe, "\"%s\"", argv[0]); snprintf(dir, sizeof dir, "\"%s\"", argv[1]);
    assert(_spawnl(_P_WAIT, argv[0], exe, dir, "child", NULL) == 0);
#else
    pid_t pid = fork(); assert(pid >= 0);
    if (!pid) { execl(argv[0], argv[0], argv[1], "child", (char *)NULL); _exit(127); }
    int status; assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
#endif
    assert(first_byte(path) == 'n');
    puts("Save exit: a save committed just before quitting is on the disk");
}

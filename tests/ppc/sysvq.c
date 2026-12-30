/* sysvq: System V semaphores and message queues - GETALL/SETALL, IPC_STAT/IPC_SET, multi-op semop with
   IPC_NOWAIT, typed msgrcv, msgctl IPC_STAT counts. Deterministic output. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/msg.h>
#include <sys/wait.h>

union semun_q {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

int main(void) {
    int id = semget(IPC_PRIVATE, 3, IPC_CREAT | 0640), r, k;
    union semun_q a;
    unsigned short v[3] = {5, 0, 9}, w[3] = {0};
    struct semid_ds ds;
    struct sembuf ops[2] = {{0, -2, 0}, {2, 1, 0}}, nw = {1, -1, IPC_NOWAIT};
    a.array = v;
    printf("setall %d", semctl(id, 0, SETALL, a));
    a.array = w;
    r = semctl(id, 0, GETALL, a);
    printf(" getall %d: %u %u %u\n", r, w[0], w[1], w[2]);
    printf("semop 2 ops %d", semop(id, ops, 2));
    printf(" vals %d %d %d", semctl(id, 0, GETVAL), semctl(id, 1, GETVAL), semctl(id, 2, GETVAL));
    r = semop(id, &nw, 1);
    printf(" nowait on 0 -> %d %s\n", r, r < 0 && errno == EAGAIN ? "EAGAIN" : "?");
    a.buf = &ds;
    r = semctl(id, 0, IPC_STAT, a);
    printf("ipc_stat %d nsems %d mode %o uid==me %d\n", r, (int)ds.sem_nsems, ds.sem_perm.mode & 0777,
        ds.sem_perm.uid == getuid());
    ds.sem_perm.mode = 0600;
    a.buf = &ds;
    printf("ipc_set %d", semctl(id, 0, IPC_SET, a));
    a.buf = &ds;
    semctl(id, 0, IPC_STAT, a);
    printf(" mode now %o\n", ds.sem_perm.mode & 0777);
    {
        pid_t c = fork();
        struct sembuf wt = {1, -1, 0};
        if (!c) {
            usleep(100000);
            a.val = 1;
            semctl(id, 1, SETVAL, a);
            _exit(0);
        }
        r = semop(id, &wt, 1);
        waitpid(c, 0, 0);
        printf("blocking semop woken by child: %d, GETPID==child %d\n", r, semctl(id, 1, GETPID) == c);
    }
    printf("rmid %d\n", semctl(id, 0, IPC_RMID));
    {
        int q = msgget(IPC_PRIVATE, IPC_CREAT | 0600);

        struct {
            long t;
            char s[32];
        } m;
        struct msqid_ds md;
        for (k = 1; k <= 3; k++) {
            m.t = k;
            snprintf(m.s, sizeof m.s, "msg%d", k);
            msgsnd(q, &m, strlen(m.s) + 1, 0);
        }
        msgctl(q, IPC_STAT, &md);
        printf("queue qnum %lu cbytes %lu\n", (unsigned long)md.msg_qnum, (unsigned long)md.msg_cbytes);
        r = (int)msgrcv(q, &m, sizeof m.s, 3, 0);
        printf("rcv type 3: %d %ld %s", r, m.t, m.s);
        r = (int)msgrcv(q, &m, sizeof m.s, -2, 0);
        printf(" | type<=2: %d %ld %s", r, m.t, m.s);
        r = (int)msgrcv(q, &m, sizeof m.s, 0, 0);
        printf(" | any: %d %ld %s", r, m.t, m.s);
        r = (int)msgrcv(q, &m, sizeof m.s, 0, IPC_NOWAIT);
        printf(" | empty: %d %s\n", r, r < 0 && errno == ENOMSG ? "ENOMSG" : "?");
        m.t = 1;
        strcpy(m.s, "toolongmessage");
        r = msgsnd(q, &m, 15, 0);
        r = (int)msgrcv(q, &m, 4, 0, IPC_NOWAIT);
        printf("too big %d %s", r, r < 0 && errno == E2BIG ? "E2BIG" : "?");
        r = (int)msgrcv(q, &m, 4, 0, IPC_NOWAIT | MSG_NOERROR);
        printf(" noerror %d '%.4s'\n", r, m.s);
        printf("msg rmid %d\n", msgctl(q, IPC_RMID, 0));
    }
    return 0;
}

#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>

#define NUM_PROCESSES 10
#define TIME_QUANTUM 10

typedef enum
{
    READY,
    RUNNING,
    SLEEPING,
    DONE
} State;

typedef struct
{
    pid_t pid;
    int remaining_quantum;
    int cpu_burst;
    int io_wait_time;
    State state;
    int wait_time;
    int ready_enter_tick;
} PCB;

// ================== 부모 전역 ==================
PCB pcb[NUM_PROCESSES];
int ready_queue[NUM_PROCESSES], ready_count = 0;
int current = -1;
int tick = 0;
int done_count = 0;
int time_quantum;
volatile sig_atomic_t io_request_idx = -1;

// ================== 자식 전역 ==================
volatile sig_atomic_t remaining_burst = 0;
volatile sig_atomic_t got_run_signal = 0;
pid_t parent_pid;

// ================== READY QUEUE ==================
void enqueue(int idx)
{
    for (int i = 0; i < ready_count; i++)
        if (ready_queue[i] == idx)
            return;

    ready_queue[ready_count++] = idx;
    pcb[idx].state = READY;
    pcb[idx].ready_enter_tick = tick;
}

int dequeue()
{
    if (ready_count == 0)
        return -1;

    int idx = ready_queue[0];
    for (int i = 0; i < ready_count - 1; i++)
        ready_queue[i] = ready_queue[i + 1];
    ready_count--;
    return idx;
}

// ================== 스케줄링 ==================
void schedule_next()
{
    if (current >= 0 && pcb[current].state == RUNNING)
    {
        kill(pcb[current].pid, SIGSTOP);
        enqueue(current);
    }
    current = -1;

    if (ready_count > 0)
    {
        current = dequeue();
        pcb[current].wait_time += (tick - pcb[current].ready_enter_tick);
        pcb[current].state = RUNNING;
        pcb[current].remaining_quantum = time_quantum;
        kill(pcb[current].pid, SIGCONT);
    }
}

void process_sleep()
{
    for (int i = 0; i < NUM_PROCESSES; i++)
    {
        if (pcb[i].state == SLEEPING)
        {
            pcb[i].io_wait_time--;
            if (pcb[i].io_wait_time <= 0)
                enqueue(i);
        }
    }
}

void check_reset()
{
    int need = 1;
    for (int i = 0; i < NUM_PROCESSES; i++)
    {
        if (pcb[i].state != DONE && pcb[i].state != SLEEPING)
        {
            if (pcb[i].remaining_quantum > 0)
            {
                need = 0;
                break;
            }
        }
    }

    if (need && done_count < NUM_PROCESSES)
    {
        for (int i = 0; i < NUM_PROCESSES; i++)
            if (pcb[i].state != DONE)
                pcb[i].remaining_quantum = time_quantum;
    }
}

// ================== 시그널 ==================
void io_handler(int sig, siginfo_t *info, void *ctx)
{
    for (int i = 0; i < NUM_PROCESSES; i++)
    {
        if (pcb[i].pid == info->si_pid)
        {
            io_request_idx = i;
            break;
        }
    }
}

void chld_handler(int sig)
{
    int st;
    pid_t p;

    while ((p = waitpid(-1, &st, WNOHANG)) > 0)
    {
        for (int i = 0; i < NUM_PROCESSES; i++)
        {
            if (pcb[i].pid == p && pcb[i].state != DONE)
            {
                pcb[i].state = DONE;
                done_count++;
                if (current == i)
                    current = -1;
                break;
            }
        }
    }
}

// ================== 자식 ==================
void child_run_handler(int sig)
{
    got_run_signal = 1;
}

void child_main(int burst, int sync_fd)
{
    remaining_burst = burst;
    parent_pid = getppid();

    struct sigaction sa;
    sa.sa_handler = child_run_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGUSR1, &sa, NULL);

    srand(getpid());

    char c = 'R';
    write(sync_fd, &c, 1);
    close(sync_fd);

    while (remaining_burst > 0)
    {
        got_run_signal = 0;
        pause();

        if (got_run_signal)
        {
            remaining_burst--;

            if (remaining_burst <= 0)
            {
                if (rand() % 2 == 0)
                {
                    remaining_burst = (rand() % 10) + 1;
                    kill(parent_pid, SIGUSR2);
                }
            }
        }
    }
    exit(0);
}

// ================== MAIN ==================
int main(int argc, char *argv[])
{
    time_quantum = (argc > 1) ? atoi(argv[1]) : TIME_QUANTUM;
    if (time_quantum <= 0)
        time_quantum = TIME_QUANTUM;

    setbuf(stdout, NULL);

    printf("    OS 스케줄링 시뮬레이터\n");
    printf("프로세스 수: %d\n", NUM_PROCESSES);
    printf("타임퀀텀: %d\n", time_quantum);

    printf("\n[초기화] 프로세스 생성 중 ...\n");
    printf("\n[프로세스 정보]\n");

    // ===== CPU burst 고정 배열 =====
    int fixed_cpu_burst[NUM_PROCESSES] = {
        5, 7, 1, 1, 8, 8, 10, 5, 10, 4
    };

    struct sigaction sa_io;
    sa_io.sa_sigaction = io_handler;
    sa_io.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa_io.sa_mask);
    sigaction(SIGUSR2, &sa_io, NULL);

    signal(SIGCHLD, chld_handler);

    for (int i = 0; i < NUM_PROCESSES; i++)
    {
        int burst = fixed_cpu_burst[i];

        pcb[i].cpu_burst = burst;
        pcb[i].remaining_quantum = time_quantum;
        pcb[i].io_wait_time = 0;
        pcb[i].state = READY;
        pcb[i].wait_time = 0;
        pcb[i].ready_enter_tick = 0;

        int pfd[2];
        pipe(pfd);

        pid_t pid = fork();
        if (pid == 0)
        {
            close(pfd[0]);
            child_main(burst, pfd[1]);
            exit(0);
        }

        close(pfd[1]);
        char c;
        read(pfd[0], &c, 1);
        close(pfd[0]);

        pcb[i].pid = pid;
        kill(pid, SIGSTOP);

        printf("P%d: PID=%d, 초기 CPU 버스트=%d\n", i, pid, burst);
    }

    for (int i = 0; i < NUM_PROCESSES; i++)
        enqueue(i);

    printf("\n[스케줄링 시작]\n");
    printf("실행 중 ...\n");

    schedule_next();

    while (done_count < NUM_PROCESSES)
    {
        usleep(100000);
        tick++;

        if (io_request_idx >= 0)
        {
            int idx = io_request_idx;
            io_request_idx = -1;
            pcb[idx].io_wait_time = (rand() % 5) + 1;
            pcb[idx].state = SLEEPING;
            kill(pcb[idx].pid, SIGSTOP);

            if (current == idx)
            {
                current = -1;
                schedule_next();
            }
        }

        process_sleep();

        if (current >= 0 && pcb[current].state == RUNNING)
        {
            kill(pcb[current].pid, SIGUSR1);
            pcb[current].remaining_quantum--;

            if (pcb[current].remaining_quantum <= 0)
                schedule_next();
        }
        else
        {
            schedule_next();
        }

        check_reset();
    }

    for (int i = 0; i < NUM_PROCESSES; i++)
        kill(pcb[i].pid, SIGKILL);

    while (wait(NULL) > 0)
        ;

    printf("\n스케줄링 완료!\n");
    printf("\n---------------------------\n");
    printf("        성능 분석\n");
    printf("타임퀀텀: %d\n", time_quantum);
    printf("총 실행 시간: %d tick\n", tick);

    printf("\n프로세스별 정보:\n");
    printf("ID   CPU버스트  대기시간  상태\n\n");

    int total_wait = 0;
    for (int i = 0; i < NUM_PROCESSES; i++)
    {
        printf("P%d   %4d      %4d      완료\n",
               i, pcb[i].cpu_burst, pcb[i].wait_time);
        total_wait += pcb[i].wait_time;
    }

    printf("\n평균 대기 시간: %.2f tick\n",
           (float)total_wait / NUM_PROCESSES);
    printf("완료된 프로세스: %d/%d\n", done_count, NUM_PROCESSES);

    return 0;
}


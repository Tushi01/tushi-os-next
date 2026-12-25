/* Test program modes, shared between user/testprog.c and the kernel
 * self-test. arg = mode | (param << 8). */
#ifndef TUSHI_USER_TESTPROG_H
#define TUSHI_USER_TESTPROG_H

#define TP_HELLO 1       /* write USER-HELLO, exit 42 */
#define TP_IPC_PING 2    /* param = pong pid; 100 round trips */
#define TP_IPC_PONG 3    /* echo 100 messages back to sender */
#define TP_FAULT_KERNEL 4 /* read kernel address -> #PF */
#define TP_FAULT_UNMAPPED 5 /* read unmapped user VA -> #PF */
#define TP_FAULT_DIV0 6  /* divide by zero -> #DE */
#define TP_FAULT_NX 7    /* execute stack bytes -> #PF ifetch */
#define TP_HOSTILE 8     /* hostile syscall args, then HOSTILE-OK */
#define TP_DATA 9        /* param = pattern byte; same-VA isolation */
#define TP_FILE 10       /* M4: write/read file via syscalls */
#define TP_FPU 11        /* param = pattern id; XMM preserved over sleeps */
#define TP_SLEEP_EXIT 12 /* sleep 60 ticks, exit 7 (IPC fill target) */
#define TP_IPC_FILL 13   /* param = pid; fill mailbox, expect ESRCH */

#endif

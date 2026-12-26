# Scheduler, processi e syscall — M3

> Banner post-audit (2026-12-26): le sezioni sotto descrivono il
> disegno M3; lo stato attuale e' M13-M20 (thread/clone/fork,
> segnali, APIC/SMP parziale esistono e sono testati in QEMU:
> vedi "Limiti dichiarati" aggiornati in fondo e
> DEVELOPMENT_STATUS.md).
## Scheduler

Single CPU, preemptive round-robin sul tick PIT (100 Hz, quanto
3 tick), tre priorità (0 idle, 1 normale, 2 alta): vince la
priorità più alta runnable, a parità si ruota. Context switch asm
(`arch/x86_64/switch.S`): registri callee-saved + RFLAGS sullo stack
kernel del task, stato FPU/XMM salvato/ripristinato per task con
FXSAVE/FXRSTOR (CR4.OSFXSR; testato da ring 3 con pattern XMM
distinti su due processi); ogni task ha stack kernel proprio con guard page
nella metà condivisa, così è visibile in ogni address space.
L'idle task fa `hlt`. Sleep su tick, yield volontario, join con
exit code e reap completo (frame utente, page table, stack).

La preemption avviene nel handler IRQ0: EOI prima dello switch
(l'EOI del dispatcher dopo è un no-op), frame IRQ sul vecchio stack
e ripresa trasparente via `iretq`.

## Sincronizzazione

- Spinlock con `cli`/irqsave: atomici, sicuri contro IRQ,
  preemption e contesa tra CPU (audit M11 fase 4). Heap, PMM e
  VMM kernel sono protetti così. Scheduler e processi girano
  ancora solo sul BSP: gli AP eseguono idle/timer/IPI/work/TLB
  shootdown, niente runqueue per-CPU ancora (ADR-012).
- Mutex bloccante con wait queue (owner verificato: unlock di
  non-owner e lock ricorsivo sono panic kernel; niente priority
  inheritance), semaforo contatore. Mai da IRQ.
- IPC: mailbox per processo, ring di 8 messaggi da 64 byte,
  send/recv bloccanti con wakeup.

## Processi ring 3

Address space per processo: PML4 propria, metà kernel condivisa
(entry 256–511 risincronizzate dalla PML4 kernel a ogni switch
verso un processo, così anche regioni kernel nuove diventano
visibili), metà utente privata.
Loader ELF64 minimale per programmi embedded: segmenti PT_LOAD con
W^X imposto (W+X rifiutato), entry in segmento eseguibile, stack
utente 4 pagine NX con guard page. Ingresso via `iretq`, registri
azzerati tranne l'argomento in RDI. TSS.RSP0 aggiornato a ogni
switch.

Un fault da ring 3 (page fault, div0, exec NX) termina solo il
processo (exit code 100+vector) con log; kernel e altri processi
continuano. Uscita e fault liberano tutti i frame posseduti:
l'accounting PMM prima/dopo è identico nei test.

## Syscall

ABI in ADR-007 e `common/include/tushi/syscall.h`: write, exit,
getpid, yield, sleep, ipc_send, ipc_recv; open/read/close/seek/
stat/listdir cablate al VFS in M4. Il dispatch syscall gira con
interrupt abilitati (sti dopo il cambio stack, cli prima di
SYSRET): scritture lunghe non mascherano il timer.
Argomenti ostili (puntatori kernel, non mappati, wrap, lunghezze
assurde, numeri invalidi, pid inesistenti) ritornano errori e il
processo sopravvive: testato da ring 3.

## Limiti dichiarati

Stato attuale (M20, post-audit 2026-12-26): thread multipli per
processo (clone), fork eager senza COW, segnali 1-31 con
handler/altstack/signalfd (RT 32-64 assenti, niente SA_RESTART:
syscall interrotte ritornano EINTR), pgid/sid + job control,
APIC (LAPIC+IOAPIC) e SMP AP bring-up testati in QEMU ma
scheduler/processi solo sul BSP (single-core effettivo, AP
idle/timer/IPI/work-queue/TLB shootdown). Restano: heap kernel
arena fissa 1 MiB, priorita' senza aging (starvation possibile
per design), TASK_MAX 32 task totali thread inclusi, 32
fd/processo, wakeup senza reschedule immediato (latenza max un
quanto), futex wake-all con polling a tick 100 Hz. I programmi
embedded restano solo come fixture self-test.

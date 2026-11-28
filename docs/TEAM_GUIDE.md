# PRISM: Team Guide

This guide explains how PRISM works, from the outside in. Read it once from top to bottom. After that, use it to look things up. For the questions the teacher asks in the viva ("how did you implement X, what did you use?"), see [`VIVA_QA.md`](VIVA_QA.md). It has short answers you can say out loud.

**Reading order if you have one hour:** sections 1–4 (what it is, how one tick works), then 5 and 6 (scheduling and memory, the graded part), then skim the rest.

---

## 1. What PRISM is, in one minute

PRISM (Process, Resource & Interprocess Simulation Model) is an **operating-system simulator written in pure C11**. It does not run real programs. It runs *scripted* processes on a *virtual* machine with a virtual clock:

- Every process is a script: a list of **bursts** (`C5` = use the CPU for 5 ticks, `I3` = do I/O for 3 ticks) plus a list of **page references** (which virtual pages it touches while it uses the CPU).
- The simulator advances one **tick** at a time. In every tick it admits arrivals, finishes I/O, services page faults, lets the **scheduler** pick who runs on each free core, runs one tick of work on every core, and records every event in a trace.
- **CPU scheduling** and **virtual memory** are linked. When a running process touches a page that is not in RAM, it gets a **page fault**: it blocks for `disk_latency` ticks while the page is loaded, and the scheduler gives the CPU to somebody else. That interaction is the core idea of the project.

**Graded scope:** CPU scheduling + virtual memory management. Everything else (semaphores, deadlocks, IPC, checkpoints, fault injection, process tree, real-time, multi-core, labs, GUI) is an extension built on the same engine.

**Three programs use one library:**

| Program | What it is | Library it needs |
|---|---|---|
| `prism-cli` | Command line: run a workload, print a report / Gantt chart / CSV, run experiments, interactive shell | none (libc + libm) |
| `prism-tui` | Terminal dashboard (like `htop`) with live panels, rewind, live policy switching | ncurses |
| `prism-gui` | Graphical "Packet Tracer for processes": build a scenario on a canvas, run it, watch processes move, compare algorithms, labs | raylib |

All three link the same core library `build/libprism.a`, which has **no UI code and no dependencies**.

---

## 2. Build, run, test

```bash
make                    # build/libprism.a + prism-cli + prism-tui
make test               # build and run every tests/test_*.c
make debug              # clean rebuild with AddressSanitizer + UBSan, run all tests
make gui                # prism-gui (needs raylib 5.x)

./prism-cli --workload workloads/textbook_rr.txt          # report + Gantt chart
./prism-cli --workload workloads/textbook_rr.txt --sched sjf
./prism-cli --workload workloads/classic_vm.txt --repl lru
./prism-cli --exp1      # all schedulers on one workload
./prism-cli --exp2      # all replacement policies + Belady's anomaly
./prism-cli --workload workloads/mixed_demo.txt -i         # interactive shell (step, back, kill...)
./prism-tui workloads/interactive_mix.txt
./prism-gui workloads/mixed_demo.txt
```

Flags on the command line override the lines in the workload file (`--sched`, `--repl`, `--frames`, `--cores`, `--latency`, `--seed`).

---

## 3. The big picture

```
                 +--------------------------------------------------+
  workloads/ --> |  CORE LIBRARY  (libprism.a, pure C, no UI)       |
  *.txt          |                                                  |
                 |  src/engine/   sim.c  tick loop, PCBs, frames    |
                 |                ready_queue.c, workload.c, ...    |
                 |  src/sched/    schedulers.c  (ops tables)        |
                 |  src/vm/       replacement.c (ops tables)        |
                 |  src/labs/     standalone lab algorithms         |
                 +-----------------------+--------------------------+
                                         |  include/prism/sim_api.h
                                         |  (spawn, reset, set policy,
                                         |   step, observer callback)
                 +-----------+-----------+------------+
                 | prism-cli |  prism-tui  |  prism-gui  |
                 | src/cli/  |  src/ui/    |  gui/       |
                 +-----------+-------------+-------------+
```

Four rules shape every design decision:

1. **Pure C11, core is library-free.** Only the frontends link ncurses or raylib.
2. **Deterministic.** Time is a counter (`tick_t`), never the wall clock. Randomness comes from our own seeded PRNG. Same workload + same seed + same policies → byte-identical trace, checked by a hash.
3. **The core has zero UI dependency.** Frontends never poke `sim_t` directly. They call `sim_api.h` functions and *listen* to events through an observer callback.
4. **Plug-in policies.** Every scheduler and every page-replacement policy is a table of function pointers (an "ops table"), like a Linux kernel driver. Adding a policy = one struct + one line in a registry. No `switch` on policy names in the engine.

---

## 4. Inside the core

### 4.1 The machine state: `sim_t` (`include/prism/sim.h`)

The whole simulated computer is **one C struct with fixed-size arrays and no pointers** (about 480 KB):

| Field(s) | Meaning |
|---|---|
| `tick` | the virtual clock |
| `procs[64]` | process table (array of PCBs) |
| `running_pid[4]` | which process runs on each core (`-1` = idle) |
| `ready_head/tail/count[]` | the ready queue(s), see 4.7 |
| `sched_policy`, `repl_policy`, `default_quantum` | which algorithms are active |
| `frames[128]`, `total_frames`, `clock_hand` | physical memory (frame table) |
| `disk_latency` | how many ticks a page fault takes |
| `semaphores[]`, `resources[]`, `ipc_messages[]`, `checkpoints[]` | extensions |
| `event_log[8192]`, `log_hash` | the trace and its running FNV-1a hash |
| `gantt_history[512][4]` | who ran on each core in the last 512 ticks |
| `observer`, `observer_user` | callback the frontends use to watch events |

**Why one flat struct?**
- **Snapshot = one struct copy** (`sim_snapshot` is `*dst = *src`). That makes rewind, "what-if" comparisons and checkpoints trivial.
- No `malloc` inside the engine, so no leaks and no dangling pointers.
- Links between objects are **array indices** (`int16_t`), not pointers, so a copy is still valid.

Because it is ~0.5 MB, never put a `sim_t` on the stack in new code. Allocate it with `malloc` or make it `static`.

### 4.2 The process control block: `pcb_t` (`include/prism/pcb.h`)

| Group | Fields |
|---|---|
| Identity | `pid`, `name`, `state` |
| Times | `arrival_tick`, `start_tick` (first dispatch), `finish_tick` |
| Scheduling | `priority`, `base_priority`, `quantum_remaining`, `assigned_core`, `vruntime` (CFS), `virtual_deadline` (BFS) |
| Statistics | `total_cpu_time`, `total_wait_time`, `total_io_time`, `total_fault_time`, `num_context_switches`, `num_page_faults` |
| Script | `bursts[64]` + `curr_burst_idx`; `page_refs[256]` + `curr_page_ref_idx` |
| Memory | `pt[64]`: the page table (one entry per virtual page) |
| Blocking info | `io_remaining`, `fault_remaining`, `fault_vpage`, `waiting_semaphore`, `waiting_resource`, `waiting_ipc_pid` |
| Extensions | `sem_held[]`, `held_resources_mask`, period/deadline fields, `affinity_mask`, `parent_pid`, `zombie`, `orphaned` |
| Queue link | `next_proc`: index of the next process in the same ready queue |

### 4.3 Processes are scripts: the workload format (`src/engine/workload.c`)

```text
# comment
cores 1
frames 3
disk_latency 2
sched rr
quantum 4
repl lru
seed 42

proc P1 arrival=0 priority=0 bursts=C8,I3,C4 pages=loop:0:3:2
proc P2 arrival=1 bursts=C4 pages=7,0,1,2,0,3
```

- **Bursts:** `C<n>` CPU, `I<n>` I/O. Control bursts take no time: `wait:S` / `signal:S` (semaphores, also `P:S` / `V:S`), `A<r>` / `R<r>` (acquire/release resource r), `S<pid>` / `W<pid>` (IPC send/receive), `K` (checkpoint), `fork`, `wait` (wait for a child). The first burst must be a CPU burst.
- **Pages:** an explicit list `7,0,1,2`, or a pattern: `loop:FIRST:LAST:TIMES`, `seq:FIRST:LAST`, `random:LOW:HIGH:COUNT` (seeded, so it is the same every run).
- The parser reads one line at a time and calls one small function per keyword (`parse_cores`, `parse_proc`, ...). Unknown keywords are ignored, so GUI layout lines (`layout node=cpu x=.. y=..`) do not break `prism-cli`.

### 4.4 Process states

```mermaid
stateDiagram-v2
    [*] --> NEW
    NEW --> READY: arrival tick reached
    READY --> RUNNING: scheduler picks it (dispatch)
    RUNNING --> READY: preempted (quantum over / better process)
    RUNNING --> BLOCKED_IO: starts an I/O burst
    RUNNING --> BLOCKED_FAULT: touches a page not in RAM
    RUNNING --> BLOCKED_SEM: wait() on a semaphore at 0
    RUNNING --> BLOCKED_RESOURCE: resource busy
    RUNNING --> BLOCKED_IPC: receive with no message
    RUNNING --> BLOCKED_WAIT: wait() for a child
    BLOCKED_IO --> READY: I/O done
    BLOCKED_FAULT --> READY: page loaded
    BLOCKED_SEM --> READY: someone signals
    BLOCKED_RESOURCE --> READY: resource released
    BLOCKED_IPC --> READY: message arrives
    BLOCKED_WAIT --> READY: a child exits
    RUNNING --> TERMINATED: last burst done
    TERMINATED --> [*]
```

(`PROC_SLEEPING` is used only by periodic real-time tasks between jobs, see 9.6.)

### 4.5 One tick: `sim_step()` (`src/engine/sim.c`)

`sim_step` is the heart of the project. Every phase is a small named function, and they always run in this order:

| # | Function | What happens |
|---|---|---|
| 1 | `admit_arrivals` | every `NEW` process whose `arrival_tick <= tick` becomes `READY` (event `ARRIVE`) |
| 2 | `release_periodic_jobs` | periodic tasks whose next period started wake up (real-time only) |
| 3 | `advance_io` | every `BLOCKED_IO` process: `io_remaining--`; at 0 it moves to the next burst and becomes `READY` (`WAKE_IO`) |
| 4 | `advance_fault_service` | every `BLOCKED_FAULT` process: `fault_remaining--`; at 0 the page is loaded into a frame (evicting a victim if RAM is full) and the process becomes `READY` (`WAKE_FAULT`) |
| 5 | `check_deadlines` | real-time only: log `DEADLINE_MISS` for late jobs |
| 6 | `dispatch_idle_cores` | for every idle core, ask the scheduler `pick_next(core)`; mark that process `RUNNING`, count a context switch, record `start_tick` the first time (`DISPATCH`) |
| 7 | `account_waiting` | every process still `READY` gets `total_wait_time++` |
| 8 | `execute_core` (per core) | run one tick of the process on that core (see 4.6) |
| 9 | `sim_resolve_deadlocks` | if a deadlock exists and automatic recovery is on, recover |
| 10 | `tick++` | then, if every remaining process is blocked forever, log `STALLED` once |

`sim_run` just calls `sim_step` until `sim_is_done` is true (everyone finished, or the system is stalled).

**Timing detail you should know:** I/O and fault counters are decremented at the *start* of a tick, and a process that wakes can be dispatched in that same tick. So an `I3` burst keeps the process off the CPU for 2 full ticks (its third I/O tick overlaps the tick it runs again), and a fault with `disk_latency L` costs `L − 1` idle ticks. `total_io_time` still counts 3. See `VIVA_QA.md` → "Known quirks".

### 4.6 One CPU tick: `execute_core()`

For the process on core `c`:

1. Write its pid into the Gantt history.
2. If it is not at a CPU burst, run its **control bursts** back to back (`run_control_bursts`): semaphore wait/signal, acquire/release, send/receive, checkpoint, fork, wait. These take no time. If one of them blocks, the core is freed and we stop.
3. Count the tick as CPU time (`total_cpu_time++`, `core_busy_ticks[c]++`).
4. **Touch the next page** (`touch_next_page`). Each CPU tick consumes one page reference while references remain:
   - page **valid** (in RAM) → hit: update `last_access_tick` and reference bit, tell the replacement policy (`on_access`), log `PAGE_ACCESS`, move to the next reference.
   - page **not valid** → **page fault**: `block_on_page_fault` sets `BLOCKED_FAULT`, `fault_remaining = disk_latency`, frees the core, logs `PAGE_FAULT` + `BLOCK_FAULT`. The burst does **not** advance. The same reference is retried when the process runs again (like a CPU restarting the faulting instruction).
5. If no fault: `burst.remaining--`. When the CPU burst ends, move to the next burst, run any control bursts, and if the next one is I/O, block on I/O; if there are no bursts left, the process **terminates** (frees its frames, gives back resources, notifies its parent).
6. If the process is still on the core, call the scheduler's `on_tick` hook (quantum accounting and preemption).

### 4.7 The ready queue (`src/engine/ready_queue.c`)

The ready queue is an **intrusive singly linked list built from array indices**:

- `ready_head[q]`, `ready_tail[q]`, `ready_count[q]` per queue.
- Each PCB has `next_proc` = pid of the next process in the same queue (`-1` = end).
- `sim_queue_push` (append at tail, O(1)), `sim_queue_pop` (take head, O(1)), `sim_queue_remove` (unlink one pid, O(n)).

"Intrusive" means the link lives inside the PCB itself, so no extra memory is allocated and a `sim_t` copy keeps the queues intact. There are several queues: MLFQ uses them as its levels, the SMP scheduler as one queue per core, and every other policy only uses queue 0.

---

## 5. CPU scheduling (`src/sched/`)

### 5.1 The plug-in interface: `sched_ops_t` (`include/prism/sched.h`)

```c
typedef struct sched_ops {
    sched_policy_t policy;  const char *name;  const char *key;
    void      (*init)(struct sim *s);                       /* policy selected            */
    void      (*on_ready)(struct sim *s, sim_pid_t pid);    /* a process became READY     */
    sim_pid_t (*pick_next)(struct sim *s, int core_id);     /* a core is idle: who runs?  */
    void      (*on_tick)(struct sim *s, int core, sim_pid_t running); /* after each tick run */
    void      (*on_block)(struct sim *s, sim_pid_t pid);    /* running process blocked    */
} sched_ops_t;
```

- The engine only calls these hooks. It never knows which algorithm is active.
- All schedulers sit in one array `SCHEDULERS[]` in `schedulers.c`. `sched_get_ops(policy)` indexes it. `sched_lookup("rr")` finds one by key or name (case-insensitive).
- **Preemption** is done by the policy: `sched_preempt(s, core, pid, ...)` marks the process `READY`, frees the core and logs `PREEMPT`; the policy then puts the process back in its queue. The engine dispatches a new process on the free core in the next tick.
- Helper `sched_take_best_ready(s, runs_before)`: one linear scan of queue 0 that removes the process that "runs before" all others. SJF, SRTF, CFS, BFS, RM and EDF use it with different comparison functions.

### 5.2 The schedulers

| Key | Name | Rule | Preemptive? | Uses `priority`? |
|---|---|---|---|---|
| `fcfs` | FCFS | FIFO queue; runs until it blocks or ends | no | no |
| `sjf` | SJF | shortest **next CPU burst** first; ties → earlier arrival | no | no |
| `srtf` | SRTF | shortest **remaining** CPU burst; a newcomer that is strictly shorter preempts | yes | no |
| `rr` | Round Robin | FIFO + time quantum (`quantum`, default 2) | yes (quantum) | no |
| `mlfq` | MLFQ | 3 levels, quanta 2/4/8; using the whole quantum → demote; boost all to top every 50 ticks | yes | starting level |
| `adaptive` | Adaptive | 2 levels: normal (slice 3) and "thrashing" (slice 1); aging moves a thrasher back | yes | no (computed) |
| `cfs` | CFS | smallest virtual runtime first; vruntime grows slower for higher priority; 2-tick slices | yes | weight |
| `bfs` | BFS | earliest virtual deadline first; deadline = now + 10 × (priority + 1); 2-tick slices | yes | deadline offset |
| `rm` | Rate Monotonic | periodic tasks: shorter period = higher fixed priority | yes | no |
| `edf` | EDF | periodic tasks: earliest absolute deadline first | yes | no |
| `smp` | SMP | one Round Robin queue per core, cache-warm placement, stealing, balancing | yes (quantum) | no |

How each one is built (all in `src/sched/schedulers.c` unless noted):

- **FCFS:** `on_ready` = push at tail; `pick_next` = pop head. No `on_tick`.
- **Round Robin:** `on_ready` resets `quantum_remaining`; `on_tick` decrements it; at 0, if anybody is waiting, `sched_preempt` + push to the tail, otherwise the running process simply gets a new quantum (no useless context switch).
- **SJF:** same queue as FCFS, but `pick_next` scans for the smallest `bursts[curr].duration` of the current CPU burst (`shorter_burst`). Non-preemptive: no `on_tick`. Note: SJF *knows* burst lengths because they are in the script. A real OS has to predict them (exponential averaging), which we do not model.
- **SRTF:** `pick_next` picks the smallest `remaining`. `on_ready` checks every core: if the newcomer's remaining time is **strictly** smaller than a running process's, that one is preempted (`srtf_preempt_for`). `on_tick` repeats the check against the queue.
- **MLFQ:** queues 0, 1, 2 = levels with quanta {2, 4, 8} (`MLFQ_QUANTA`). A process enters at level `priority` (from the workload, clamped to 2). `on_tick`: when the quantum runs out, the process moves down one level and is preempted. A process that blocks for I/O *before* its quantum ends keeps its level, so interactive processes stay on top. Every 50 ticks (`MLFQ_BOOST_PERIOD`) all processes go back to level 0 (prevents starvation). `pick_next` takes from the highest non-empty level.
- **Adaptive:** our own policy. A process is "thrashing" when it has more than 5 faults and has spent more than twice as long waiting for pages as running (`is_thrashing`). Thrashing processes go to queue 1 with a 1-tick slice; normal ones to queue 0 with a 3-tick slice. Queue 0 is served first. **Aging:** before each pick, one thrasher that has waited more than 15 ticks in total is moved back to queue 0, so nobody starves.
- **CFS (simplified Linux CFS):** each process has a `vruntime`. Each tick it runs, `vruntime += 1024 × 100 / weight`, with weights {1024, 820, 640, 480, 320} for priority 0–4 (higher priority = heavier = vruntime grows slower = more CPU). `pick_next` = smallest `vruntime` (linear scan instead of the kernel's red-black tree). Slices are 2 ticks. `min_vruntime` is the minimum over runnable tasks and never goes down; a newly arrived task starts at `min_vruntime`, a task waking from I/O gets one slice of credit (`min_vruntime − 200`), like Linux's "fair sleepers".
- **BFS (simplified Brain Fuck Scheduler):** when a process becomes ready (or its 2-tick slice ends) it gets `virtual_deadline = now + 10 × (priority + 1)`. `pick_next` = earliest deadline. With equal priorities it behaves like Round Robin with quantum 2.
- **RM / EDF** (`src/sched/realtime.c`): see 9.6.
- **SMP** (`src/sched/smp.c`): see 9.7.

### 5.3 Switching the scheduler while running

`sim_set_sched(s, "cfs", quantum)` (in `sim_api.c`) **drains every ready queue**, switches the policy, calls its `init`, resets each process's `priority` to its `base_priority`, and calls the new `on_ready` for each drained process. So nobody gets stuck in an MLFQ level that the new policy does not look at. Replacement policies can be switched at any time (`sim_set_repl`) because all of them read the same frame table.

---

## 6. Virtual memory (`src/engine/sim.c` + `src/vm/replacement.c`)

### 6.1 Page tables and frames

- Each process has a **page table** `pt[64]` (`page_table_entry_t`): `valid`, `frame_idx`, `referenced`, `load_tick`, `last_access_tick`.
- Physical memory is a **frame table** `frames[total_frames]` (`frame_entry_t`): `occupied`, `owner_pid`, `vpage`, `load_tick`, `last_access_tick`, `ref_bit`.
- Pure **demand paging**: nothing is loaded in advance; the first touch of every page is a fault.
- **Global replacement**: the victim can be any frame, owned by any process.

### 6.2 The page fault path, step by step

```
running process P touches vpage v
  └─ pt[v].valid == false  → PAGE FAULT
       P.state = BLOCKED_FAULT, fault_remaining = disk_latency, core freed
       scheduler on_block; next tick another process is dispatched
  ...disk_latency ticks pass (advance_fault_service)...
  └─ service_page_fault:
       frame = first free frame
       if none: frame = repl->pick_victim()      (FIFO / LRU / Clock / OPT)
                evict_frame: owner's pt[vpage].valid = false, log PAGE_EVICT
       load_page_into_frame: frame.owner = P, frame.vpage = v, pt[v].valid = true
       repl->on_load()
       P.state = READY (WAKE_FAULT), scheduler on_ready
  └─ P runs again and retries the same reference → now a hit
```

### 6.3 Replacement policies: `repl_ops_t`

Same plug-in idea as the schedulers: `init`, `on_load`, `on_access`, `pick_victim`, plus a registry `REPLACERS[]` and `repl_lookup`.

| Policy | How the victim is chosen | Data it uses |
|---|---|---|
| **FIFO** | the frame with the smallest `load_tick` (loaded earliest) | `load_tick` |
| **LRU** | the frame with the smallest `last_access_tick` (counter/timestamp implementation of LRU) | `last_access_tick`, updated on every hit |
| **Clock** (second chance) | a hand moves round the frames; a frame with `ref_bit = 1` gets its bit cleared and is skipped; the first frame with `ref_bit = 0` is the victim | `ref_bit` (set on load and every hit), `clock_hand` |
| **OPT** (Belady) | the frame whose page is used again furthest in the future (or never) | looks ahead in the owner's `page_refs` from `curr_page_ref_idx` |

OPT is possible only because the simulator knows each process's future references. A real OS cannot do that; OPT is the yardstick the others are measured against.

### 6.4 Where scheduling and memory meet

- A fault blocks the process, so **the scheduler runs someone else** while the disk works. CPU utilisation stays high as long as other processes have work and their pages fit.
- **Thrashing:** if the working sets of all processes do not fit in RAM, nearly every reference faults, everyone is blocked on the disk, and CPU utilisation drops while the run takes much longer (`workloads/thrashing.txt`, `./prism-cli --exp3`). The GUI's metrics panel raises a thrashing flag when the fault rate is at least 40 % after 20 or more references.
- **Belady's anomaly:** with FIFO, more frames can give *more* faults. On `1,2,3,4,1,2,5,1,2,3,4,5`: 3 frames → 9 faults, 4 frames → 10 faults (`workloads/belady.txt`, `./prism-cli --exp2`, checked by a test). LRU and OPT are stack algorithms and never show it.

---

## 7. Metrics (`src/engine/metrics.c`)

One function, `sim_metrics_compute`, defines every number, so the CLI, TUI, GUI and tests all agree. Averages are over *completed* processes.

| Metric | Formula |
|---|---|
| Turnaround | `finish_tick − arrival_tick` |
| Waiting | number of ticks spent in `READY` (counted each tick by `account_waiting`) |
| Response | `start_tick − arrival_tick` (first dispatch) |
| CPU utilisation | busy core-ticks / (elapsed ticks × cores) × 100 |
| Throughput | completed processes per 100 ticks |
| Context switches | number of dispatches |
| Page fault rate | faults / page accesses × 100 (accesses include the retried access after each fault) |
| Makespan | tick at which the run ended |

Waiting = turnaround − CPU time only when a process does no I/O and has no faults. With I/O, the I/O time is not waiting.

---

## 8. Determinism, the trace hash, snapshots and rewind

- **Virtual clock:** `tick_t` is a 64-bit counter. Nothing in the engine reads the real time.
- **PRNG:** `include/prism/prng.h`, xorshift64*. Seeded from the workload's `seed` line (default 42). Used for `random:` page patterns and random workload generation. We never call `rand()`.
- **Tie-breaking is fixed:** when two processes are equally good, the one that arrived earlier (then lower pid) wins, or queue order decides.
- **Trace hash:** `sim_log_event` feeds every event struct into a running 64-bit **FNV-1a** hash (`include/prism/hash.h`). Two runs are identical exactly when their hashes match. The tests check this, and the GUI shows it.
- **Snapshot:** `sim_snapshot` / `sim_restore` = struct copy. Rewind in `prism-cli -i` and `prism-tui` keeps a ring of the last 500 snapshots.
- **GUI rewind** does not store snapshots: Back / click on a timeline = `sim_reset` + replay to the target tick. That is exact because the engine is deterministic.

---

## 9. Extensions

### 9.1 Semaphores and classic sync problems (`src/engine/semaphore.c`)

- `semaphore NAME VALUE` in a workload; bursts `wait:NAME` / `signal:NAME` (or `P:` / `V:`).
- `sim_sem_wait`: if `value > 0`, decrement and continue; otherwise the process becomes `BLOCKED_SEM` and is appended to the semaphore's **FIFO waiter list**.
- `sim_sem_signal`: if somebody waits, the permit goes **directly to the first waiter** (value stays the same, the waiter becomes `READY`); otherwise `value++`. This guarantees FIFO order and no lost wake-ups.
- Each process counts the permits it holds (`sem_held[]`), used only for deadlock recovery.
- Presets: `producer_consumer.txt`, `readers_writers.txt`, `dining_philosophers.txt` (deadlocks), `dining_philosophers_fixed.txt` (ordered forks, no deadlock), `dining_philosophers_recovery.txt`.

### 9.2 Resources, deadlock detection and recovery (`src/engine/extensions.c`, `src/engine/deadlock.c`)

- Resources: `resource NAME COUNT`, bursts `A<id>` / `R<id>`. A process that cannot get one becomes `BLOCKED_RESOURCE`.
- **Detection runs every time somebody blocks** on a resource or semaphore:
  1. **Wait-for graph** for resources: an edge P → Q when P waits for a resource Q holds. Follow the edges from every node; coming back to the start = a cycle.
  2. **Stuck-set analysis** for semaphores: start with every blocked process in the "stuck" set. Repeatedly remove a process if it could still be woken: its semaphore has a permit, or a process *outside* the set still has a `signal:` for that semaphore in its remaining script (or holds the resource it wants). Whatever is left can never wake. A cycle among them is a real deadlock (no false alarms).
- The cycle is stored in `deadlock_cycle[]` and logged once (`DEADLOCK_DETECTED`). The **victim** is the last process in the cycle.
- **Recovery** (`deadlock_recovery none|kill|rollback`):
  - **kill:** terminate the victim; its resources and semaphore permits are given back (like System V `SEM_UNDO`), so the others can continue.
  - **rollback:** restore the victim to its saved checkpoint (`K` burst), giving back only the permits taken after it. No checkpoint, or already rolled back 3 times → kill instead (prevents starvation).
  - **none** (default): the run stops at the deadlock so you can see it.
- A run where everyone is blocked but there is no cycle (for example, waiting for a signal nobody will send) is a **stall**, not a deadlock (`sim_is_stalled`, `STALLED` event).

### 9.3 IPC and checkpoints (`src/engine/extensions.c`)

- **IPC:** a global mailbox array. `S<pid>` sends a message; `W<pid>` receives one from that sender. No message → `BLOCKED_IPC`; the next send to it wakes the receiver.
- **Checkpoint:** the `K` burst copies the whole PCB into a checkpoint slot. Restore puts back the burst index, the remaining times and the page-reference position.

### 9.4 Fault injection

- `sim_inject_kill(pid)`: kill a process now; it leaves every queue and gives back its frames, resources and permits.
- `sim_inject_shrink_ram(n)`: remove frames above `n` (their pages are evicted). Used to show thrashing live (TUI key `D`, shell `d N`).

### 9.5 Process tree: fork, wait, zombies, orphans (`src/engine/proctree.c`)

- A child is declared with `parent=NAME` and only **exists** after the parent runs a `fork` burst (the N-th fork creates the N-th declared child).
- `wait` reaps a zombie child at once; otherwise the parent blocks (`BLOCKED_WAIT`) until a child exits. With no children it returns immediately (like `ECHILD`).
- A child that exits while the parent is not waiting becomes a **zombie** (its memory is already freed, only the entry remains). If the parent exits first, its children become **orphans**, adopted and later reaped by *init*.
- Why declared children instead of copying the parent like real `fork()`? So every script is fixed in advance, and save/load and replay stay exact.

### 9.6 Real-time scheduling: periodic tasks, RM and EDF (`src/sched/realtime.c`)

- A periodic task: `proc T1 period=5 deadline=5 jobs=4 bursts=C2`. Its bursts are one **job**. After a job completes, the bursts rewind and the task sleeps (`PROC_SLEEPING`) until the next release (`release + period`).
- Deadline = `release + relative deadline` (default = period). If a job is still unfinished at its deadline tick, `DEADLINE_MISS` is logged once (soft deadlines: the job keeps running).
- **Rate Monotonic:** fixed priority, shorter period = higher priority. **EDF:** dynamic, earliest absolute deadline first. Both are preemptive; ties go to earlier arrival then lower pid. Aperiodic processes run in the background (lowest priority).
- **Schedulability analysis** (`rt_analyze`): utilisation U = Σ Cᵢ / Tᵢ; RM is guaranteed if U ≤ n(2^(1/n) − 1) (Liu & Layland); EDF is feasible if U ≤ 1 (with deadlines = periods); hyperperiod = LCM of the periods.
- Presets: `rt_rate_monotonic.txt`, `rt_deadline_miss.txt`. GUI: Real-time tab.

### 9.7 Multi-core: SMP scheduler and affinity (`src/sched/smp.c`)

- `cores N` (up to 4). With every policy except SMP, all cores share **one global ready queue**: each idle core calls `pick_next`.
- **SMP** gives each core its own Round Robin queue (queue index = core number):
  - **Placement** (`on_ready`): go back to the core the process last ran on (its cache is "warm"), else to the least-loaded core it is allowed on.
  - **Stealing** (`pick_next`): an idle core with an empty queue takes a waiting process from the busiest core (`MIGRATE` event).
  - **Balancing** (`on_tick`): every 4 ticks, if the busiest and idlest core differ by 2 or more, move one process.
- **Affinity:** `affinity=0,2` = may run only on cores 0 and 2 (a bitmask). Only SMP honours it.
- **Core changes** (a process running on a different core than last time) are counted for every policy and shown in Compare.
- Preset: `smp_affinity.txt`.

---

## 10. The interactive API and the observer (`include/prism/sim_api.h`)

Frontends use these instead of touching `sim_t`:

| Function | What it does |
|---|---|
| `proc_spec_t` + `proc_spec_validate` | describe a process (name, arrival, priority, bursts, pages) and check it |
| `sim_spawn_process` | add a process; during a run it **arrives now** (`arrival = max(spec.arrival, tick)`) |
| `sim_remove_process` / `sim_update_process` | only before it starts or after it ends; pids are never reused |
| `sim_reset` | back to tick 0 with the same scenario (rebuilds a fresh `sim_t` and re-adds every process) |
| `sim_set_sched` / `sim_set_repl` | switch policy live |
| `sim_set_frames` / `sim_set_cores` | change hardware (resets the run) |
| `sim_set_disk_latency`, `sim_set_deadlock_recovery` | live settings |
| `sim_step_event` | run until the next *notable* event (anything except a page hit) |
| `sim_set_observer(fn, user)` | `fn` is called for **every event**, in trace order |

The **observer** is how the GUI animates: each event (ARRIVE, DISPATCH, PAGE_FAULT, ...) becomes a token moving between nodes, and a sentence in the Explain panel. It only reads; it never changes the simulation, so it cannot change the hash.

Scenario files (`src/engine/scenario.c`) = the workload format + `layout node=KEY x= y=` lines for the GUI canvas.

---

## 11. Frontends

### `prism-cli` (`src/cli/`)
- `main.c`: option parsing and the interactive shell (`-i`: Enter = step, `b` = back, `r` = run to end, `k PID` = kill, `d N` = shrink RAM, `x` / `x rollback` = recover from a deadlock, `q` = quit).
- `report.c`: the text report (process table, cores, queues, frames, events) and the ASCII Gantt chart.
- `experiments.c`: `--exp1` (all schedulers on one workload), `--exp2` (replacement policies vs frame count, Belady), `--exp3` (thrashing), `--compare-sched`, `--compare-vm`, `--deadlock-demo`, `--rewind-demo`.

### `prism-tui` (`src/ui/tui.c`, ncurses)
Live panels: cores, Gantt strip, process table, frame grid, metrics. Keys: Space run/pause, `S` step, `B` back, `M` next scheduler (live), `P` next replacement policy (live), `C` comparison table, `K` kill, `D` shrink RAM, `X` / `A` deadlock recovery, `R` reset, `Q` quit.

### `prism-gui` (`gui/`, raylib)
- **Immediate-mode UI:** every frame (60 per second) the whole screen is redrawn from the current state. We wrote our own small widget set (`widgets.c`: buttons, dropdowns, text fields) so raylib is the only dependency.
- **Canvas** (`canvas.c`, `nodes.c`): nodes for Ready Queue, Scheduler, CPU, Memory, Disk and one per process; pan, zoom, drag; links follow a fixed topology.
- **Animation** (`anim.c`): `anim_observer` turns each event into a token travelling along the links (e.g. `BLOCK_FAULT` = CPU → Memory → Disk, drawn with a red ring).
- **Explain** (`explain.c`): narration written *inside the observer*, while the state that justified the decision is still visible ("SJF picks P2: shortest next CPU burst (4). Still waiting: P3=9, P4=5"), plus an algorithm card for each policy.
- **Gantt / states / results** (`gantt.c`), **inspector** (`inspector.c`), **process builder** (`builder.c`).
- **Compare view** (`compare*.c`): runs the same scenario under several algorithms on scratch copies (`sim_prepare_variant` = copy + detach observer + reset + set policy), then draws bar charts, a results table and one Gantt chart per algorithm. Page-replacement mode draws faults vs. frames (Belady detection) and textbook frame tables.
- **Tabs:** Sync (semaphores, deadlock banner, Kill / Roll back buttons), Real-time, Tree.
- **Labs view** (see 12).
- Headless screenshot: `./prism-gui FILE --ticks 20 --shot out.png`.

---

## 12. Labs (`src/labs/`, GUI Labs view)

Standalone algorithm cores with no simulation state. Each one turns an input into a fully recorded result, and the GUI moves a cursor over it.

| Lab | File | Algorithms |
|---|---|---|
| Reference string | `refstring.c` | FIFO / LRU / Clock / OPT frame tables (drives the real engine); imports valgrind traces |
| Disk scheduling | `disk.c` | FCFS, SSTF, SCAN, C-SCAN, LOOK, C-LOOK (textbook totals 640 / 236 / 236 / 382 / 299 / 322) |
| Contiguous allocation | `contig.c` | first / best / worst / next fit, free with hole merging, compaction, external fragmentation |
| Address translation | `paging.c` | split an address into page number + offset, multi-level page tables, TLB with LRU, effective access time |

---

## 13. Tests and quality (`tests/`)

- Our own tiny test harness, `tests/test_harness.h` (`TEST_CASE`, `ASSERT_EQ`, ...). Every `tests/test_*.c` is its own program; `make test` builds and runs them all.
- Tests check **textbook answers**, not just "it doesn't crash":
  - avg waiting on `textbook_rr`: FCFS 8.75, SJF 7.75, SRTF 6.5, RR(q=4) 11.75
  - classic 20-reference string, 3 frames: FIFO 15, LRU 12, OPT 9 faults (Clock 14)
  - Belady: FIFO 3 frames = 9 faults, 4 frames = 10
  - determinism: same input → same hash; snapshot/restore → same hash; reset + rerun → same hash
  - semaphores (FIFO wake-up, producer-consumer bounds), deadlock detection/recovery, process tree, real-time, SMP, labs
- `make debug`: AddressSanitizer + UndefinedBehaviorSanitizer, leak check on. Must be clean.
- `-Wall -Wextra -Wpedantic` with zero warnings.

---

## 14. Where to find things

| I want to understand... | Open |
|---|---|
| the tick loop | `src/engine/sim.c` → `sim_step`, `execute_core` |
| a scheduler | `src/sched/schedulers.c` (search for its key, e.g. `mlfq_`) |
| page replacement | `src/vm/replacement.c` |
| a page fault | `src/engine/sim.c` → `touch_next_page`, `block_on_page_fault`, `service_page_fault` |
| the PCB / state | `include/prism/pcb.h`, `include/prism/sim.h`, `include/prism/types.h` |
| workload syntax | `src/engine/workload.c` → `parse_proc`, `parse_one_burst` |
| metrics | `src/engine/metrics.c` |
| semaphores / deadlocks | `src/engine/semaphore.c`, `src/engine/deadlock.c` |
| GUI narration | `gui/explain.c` |
| design decisions and their reasons | the decision log at the end of `CLAUDE.md` |

---

## 15. Demo script (6–8 minutes)

1. `./prism-gui workloads/textbook_rr.txt`. Press Run. Show processes moving Ready → CPU → Ready, and the Explain panel saying *why* each one was picked.
2. Open the **Compare** view (Tab): FCFS vs SJF vs SRTF vs RR on the same input. Point at average waiting time: SJF/SRTF lowest. Show the Gantt charts stacked.
3. Load `classic_vm.txt`. Compare → page replacement: FIFO 15, LRU 12, OPT 9. Then `belady.txt`: FIFO gets worse with 4 frames.
4. Load `mixed_demo.txt`. Step (T) until a page fault: the token goes CPU → Memory → Disk, the scheduler runs someone else, then the page is loaded and the process comes back.
5. Load `thrashing.txt`: CPU utilisation drops, faults explode.
6. Inject a process while running, switch the scheduler live, press Back to rewind.
7. (Extension) `dining_philosophers.txt`: deadlock detected, then Kill / Roll back in the Sync tab.
8. Terminal: `make test` (all green) and `./prism-cli --exp2`.

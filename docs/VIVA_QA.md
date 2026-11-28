# Viva prep: "How did you implement it? What did you use?"

These are the questions the teacher keeps asking, with short answers you can say out loud. Each answer follows the same pattern:

> **what it does → which data structure → which algorithm → where it is in the code → how we proved it works**

If you remember only that pattern, you can answer almost anything about the project. The long explanation of every part is in [`TEAM_GUIDE.md`](TEAM_GUIDE.md).

---

## A. Tools and technologies

**Q: What language and tools did you use?**
C11 only, compiled with `gcc` (or `clang`) using `-std=c11 -Wall -Wextra -Wpedantic`, with zero warnings. We build with `make`, use `git` for version control, and catch memory errors with AddressSanitizer + UndefinedBehaviorSanitizer (`make debug`) and valgrind (`make valgrind`).

**Q: Which libraries?**
The simulator core uses **only the C standard library and libm**. The terminal dashboard uses **ncurses**. The graphical version uses **raylib** (a small C library for windows, 2D drawing and input). We wrote our own buttons, dropdowns and text fields (`gui/widgets.c`) instead of using a UI toolkit, so raylib is the only GUI dependency.

**Q: Why C?**
It is the language operating systems are written in. It makes us manage memory, structs and function pointers ourselves, the same way a kernel does: PCBs are structs, ready queues are linked lists, and policies are function-pointer tables like Linux's `sched_class`.

**Q: Did you use threads, `fork()`, or real OS scheduling?**
No. PRISM is a **simulator**: it is a single-threaded program that models processes as data (PCBs) and models time as a counter. That is on purpose: the result is **deterministic** (same input → same output every time), so we can test against textbook answers and rewind.

**Q: How did you test it?**
We wrote a small test harness (`tests/test_harness.h`, macros like `TEST_CASE`, `ASSERT_EQ`). There are nine test programs and `make test` runs all of them. They check **textbook answers**: for example, the average waiting time of FCFS / SJF / SRTF / RR on the textbook example is 8.75 / 7.75 / 6.5 / 11.75; the classic reference string with 3 frames gives FIFO 15, LRU 12, OPT 9 faults; Belady's anomaly gives 9 → 10 faults.

**Q: How do you know there are no memory leaks?**
`make debug` rebuilds everything with `-fsanitize=address,undefined` and runs every test with leak detection on. It has to finish with no reports. The simulation loop never allocates memory: the whole machine state is one fixed-size struct, and a frontend allocates it once.

---

## B. Overall design

**Q: How does the simulator work, in one sentence?**
A loop that advances a virtual clock one tick at a time. In each tick it admits arriving processes, finishes I/O and page faults, asks the scheduler who should run on each free core, runs one tick of work on every core, and logs every event (`sim_step` in `src/engine/sim.c`).

**Q: Why tick-based and not event-based (a priority queue of future events)?**
Ticks are simpler to reason about and to show: the Gantt chart, the per-tick state timeline and stepping in the GUI all follow from them. Our workloads are small (hundreds of ticks), so the cost of visiting idle ticks does not matter. The original design (`architecture.md`) used an event heap; we changed it and wrote down why in the decision log.

**Q: How do you represent a process?**
A **PCB struct** `pcb_t` (`include/prism/pcb.h`): pid, name, state, arrival/start/finish times, priority, quantum left, statistics (CPU, wait, I/O and fault time, context switches, faults), its script (array of bursts + index of the current one), its page references, and its **page table**.

**Q: How do you store all processes and the machine?**
In one struct `sim_t` (`include/prism/sim.h`) with fixed arrays: `procs[64]`, `frames[128]`, ready queues, semaphores, the event log... **No pointers inside**: links are array indices. So a snapshot of the whole machine is a single struct copy, which gives us rewind and "what if" comparisons for free.

**Q: What is a burst?**
A step in a process's script: `C5` = 5 ticks of CPU, `I3` = 3 ticks of I/O. There are also instant "control" bursts: `wait:S` / `signal:S` for semaphores, `A`/`R` acquire/release a resource, `S`/`W` send/receive a message, `K` checkpoint, `fork`, `wait`.

**Q: How does input work?**
A text workload file (`workloads/*.txt`) is parsed line by line (`src/engine/workload.c`): settings like `cores 2`, `frames 4`, `sched rr`, `quantum 4`, `repl lru`, then one `proc` line per process: `proc P1 arrival=0 priority=1 bursts=C8,I3,C4 pages=0,1,2,0`.

**Q: How do you make the results reproducible?**
Three things: (1) time is a counter, never the real clock; (2) the only randomness is our own seeded PRNG (xorshift64*, `include/prism/prng.h`), never `rand()`; (3) ties are always broken the same way (earlier arrival, then lower pid). We prove it with a **trace hash**: every event is fed into a 64-bit FNV-1a hash, and the tests check that two runs, or a run before and after a snapshot/restore, produce the same hash.

**Q: How would you add a new scheduling algorithm?**
Write its hook functions (`on_ready`, `pick_next`, `on_tick`...), put them in one `sched_ops_t` struct with a key like `"prio"`, and add one line to the `SCHEDULERS[]` registry. The engine, the CLI `--sched` flag, the GUI dropdowns and the Compare view pick it up automatically, because they all go through `sched_lookup` / `sched_get_ops`. No `switch` statement needs to change.

---

## C. CPU scheduling

**Q: How did you implement the schedulers?**
Each scheduler is an **ops table** of function pointers (`sched_ops_t`, `include/prism/sched.h`), like Linux's `sched_class`:
- `on_ready(pid)`: a process became READY. Put it in a queue, maybe preempt someone.
- `pick_next(core)`: a core is free. Return who runs.
- `on_tick(core, pid)`: called after the running process used one tick. Count the quantum, maybe preempt.
- `init`, `on_block`.
The engine only calls these hooks (`dispatch_idle_cores`, `execute_core`), so it never knows which algorithm is active.

**Q: What data structure is the ready queue?**
A **linked-list queue made of array indices**: `ready_head[q]`, `ready_tail[q]`, `ready_count[q]`, and each PCB has a `next_proc` field pointing to the next pid. Push at the tail and pop at the head are O(1); removing one specific process is O(n) (`src/engine/ready_queue.c`). The link is stored inside the PCB ("intrusive list"), so no memory is allocated.

**Q: FCFS?**
`on_ready` pushes at the tail, `pick_next` pops the head, no preemption. Shows the **convoy effect** (`workloads/convoy.txt`).

**Q: Round Robin? How does the quantum work?**
Each PCB has `quantum_remaining`. It is set when the process is dispatched. `rr_on_tick` decrements it; at zero, **if another process is waiting**, we call `sched_preempt` (process goes back to READY, core freed, `PREEMPT` event) and push it to the **tail**. If nobody is waiting, it just gets a fresh quantum, so we avoid a useless context switch. The quantum comes from the `quantum N` line of the workload or the Scheduler inspector in the GUI (default 2).

**Q: SJF? How does it know the burst length?**
`pick_next` scans the ready queue and takes the process whose **current CPU burst** is shortest (ties: earlier arrival). It is non-preemptive. It knows the length because it is written in the script. A real OS cannot know it and **predicts** it with exponential averaging (τₙ₊₁ = α·tₙ + (1 − α)·τₙ). We did not model the prediction; that is a good "future work" answer.

**Q: SRTF? When does it preempt?**
Same as SJF, but it compares *remaining* time and is preemptive. When a process becomes ready (`srtf_on_ready`), we compare its remaining time with each running process; if it is **strictly** shorter, the running one is preempted. `srtf_on_tick` also re-checks the queue every tick. Strictly shorter means a tie does not cause a context switch.

**Q: MLFQ? How many levels, how does demotion work?**
3 queues (levels 0, 1, 2) with quanta 2, 4 and 8 ticks. A process starts at the level given by its `priority`. If it uses up its whole quantum, it is CPU-bound, so it moves down one level. If it blocks for I/O before the quantum ends, it keeps its level, so interactive processes stay on top. To prevent starvation, every 50 ticks **all processes are boosted back to level 0**. `pick_next` takes from the highest non-empty level. The three levels reuse the ready-queue array (queue index = level).

**Q: What is your Adaptive scheduler?**
Our own policy that connects scheduling and memory. A process counts as **thrashing** if it has more than 5 page faults and has spent more than twice as long waiting for pages as running. Thrashing processes go to a lower queue with a 1-tick slice; normal ones get a 3-tick slice and are served first. **Aging:** a thrashing process that has waited more than 15 ticks is moved back up, so it does not starve. Honest result: on our thrashing workload it does not help, because all processes thrash equally (`./prism-cli --exp3` prints this).

**Q: What is CFS and how did you simplify it?**
Linux's Completely Fair Scheduler. Each process has a **virtual runtime**. Each tick it runs, `vruntime` grows by `1024 × 100 / weight`, where the weight depends on priority (1024, 820, 640, 480, 320 for priority 0–4), so a high-priority process's vruntime grows more slowly and it gets more CPU. We always run the process with the **smallest vruntime**, in 2-tick slices. Simplifications: a linear scan instead of a red-black tree, a fixed slice, and only 5 weights. A new process starts at `min_vruntime` so it cannot hog the CPU. A process waking from I/O gets one slice of credit, like Linux's "fair sleepers".

**Q: What is BFS?**
A simplified version of Con Kolivas's Brain Fuck Scheduler: one queue, **earliest virtual deadline first**. When a process becomes ready or its 2-tick slice ends, its deadline is `now + 10 × (priority + 1)`. With equal priorities it behaves like Round Robin with quantum 2 (`--exp1` shows identical numbers).

**Q: Do you have plain priority scheduling?**
Not as a separate policy. Priority is used by MLFQ (starting level), CFS (weight) and BFS (deadline offset). Adding a "priority" policy would be one comparison function + one ops struct, the same way SJF is written.

**Q: How do you count context switches?**
Every dispatch (`dispatch_idle_cores`) increments `num_context_switches` for the process and `total_context_switches` globally. We count switches but do not charge a time cost for them (documented simplification).

**Q: Can you change the algorithm while it is running?**
Yes, `sim_set_sched`. It empties all ready queues, switches the policy, resets each process's priority to its base value and re-inserts every ready process through the new policy's `on_ready`. Without that, a process sitting in MLFQ level 2 would be invisible to RR, which only looks at queue 0.

---

## D. Virtual memory

**Q: How did you implement virtual memory?**
Every process has its own **page table**, an array `pt[64]` of entries with `valid`, `frame_idx`, `referenced`, `load_tick` and `last_access_tick`. Physical memory is a **frame table** `frames[N]`, where each frame records its owner pid, which virtual page it holds, when it was loaded, when it was last used, and a reference bit. It is **demand paging** with **global replacement**: nothing is loaded in advance, and the victim can belong to any process.

**Q: How are memory accesses generated?**
Each process has a list of page references (from the workload: explicit list, `loop:`, `seq:` or seeded `random:`). Every tick a process runs on the CPU, it touches the **next** page in that list (`touch_next_page`).

**Q: Walk me through a page fault.**
1. The running process touches a page whose page-table entry is not valid.
2. `block_on_page_fault`: fault counters go up, the state becomes `BLOCKED_FAULT`, `fault_remaining = disk_latency`, and the core is freed. The scheduler gives the CPU to someone else.
3. Each tick, `advance_fault_service` counts the disk time down.
4. At 0, `service_page_fault`: take a free frame; if there is none, ask the replacement policy for a victim (`pick_victim`), invalidate the victim's page-table entry (`PAGE_EVICT`), load the new page, mark it valid.
5. The process becomes READY. When it runs again, it **retries the same access**, which is now a hit. That is like the CPU restarting the faulting instruction.

**Q: How did you implement FIFO / LRU / Clock / OPT?**
Same plug-in idea: `repl_ops_t` with `pick_victim`, `on_access`, `on_load`, `init` (`src/vm/replacement.c`).
- **FIFO:** victim = frame with the smallest `load_tick` (loaded first).
- **LRU:** we stamp `last_access_tick` on every hit; victim = smallest stamp. This is the "counter" implementation of LRU from the textbook (not the stack one). Finding the victim is O(frames).
- **Clock (second chance):** a circular `clock_hand` over the frames. The reference bit is set on load and on every hit. The hand skips frames with bit = 1 (clearing the bit) and evicts the first one with bit = 0.
- **OPT:** for each frame, look ahead in the owner's remaining reference list for the next use of that page; evict the one used furthest in the future, or never again. Only a simulator can do this because it knows the future. It is the lower bound the others are compared with.

**Q: Show Belady's anomaly.**
`./prism-cli --exp2` or `workloads/belady.txt`: reference string 1,2,3,4,1,2,5,1,2,3,4,5 under FIFO gives 9 faults with 3 frames but 10 with 4 frames. LRU and OPT never do that (they are "stack algorithms"). It is also a unit test.

**Q: What is thrashing and how do you show it?**
When the processes' working sets do not fit in RAM, almost every access faults. Everyone waits for the disk, CPU utilisation falls and the run takes much longer. `workloads/thrashing.txt` and `--exp3` show it: with 12 frames there are only the 12 first-touch faults and the run takes 138 ticks; with 6 frames all 100 references fault and it takes 248 ticks. In the TUI, `D` removes frames live to make it happen.

**Q: How do scheduling and memory interact? (the main point of the project)**
A page fault **blocks** the process for `disk_latency` ticks, so the scheduler must choose someone else. That changes the Gantt chart, waiting times and CPU utilisation. With good locality and enough frames, faults are hidden behind other processes' work. Under memory pressure, faults dominate and no scheduler can help much.

**Q: Is there a TLB / multi-level page table?**
Not in the main simulator: its page table is one level, indexed directly by page number. The **Address translation lab** (`src/labs/paging.c`, GUI Labs view) covers splitting an address into page number and offset, multi-level page tables, and a TLB with LRU and effective access time.

---

## E. Metrics

**Q: How do you calculate waiting, turnaround and response time?**
In one place, `sim_metrics_compute` (`src/engine/metrics.c`), shared by every frontend and the tests:
- turnaround = finish tick − arrival tick
- waiting = ticks spent in READY (we add 1 every tick a process is ready, in `account_waiting`)
- response = first time on the CPU − arrival tick
- CPU utilisation = busy core-ticks / (total ticks × cores)
- throughput = completed processes per 100 ticks
- fault rate = page faults / page accesses
Averages are over completed processes.

**Q: Why is waiting not just turnaround − burst time?**
That formula only holds when a process never does I/O and never faults. We count waiting directly (ticks in the ready queue), so it is correct with I/O and faults too.

**Q: How does the Compare view run all algorithms fairly?**
`sim_prepare_variant` copies the current machine into a scratch `sim_t`, detaches the GUI observer, resets it to tick 0 and sets the other policy. So every algorithm gets exactly the same processes, seed and settings. Then it runs to the end and we compute the metrics. It takes a few milliseconds.

---

## F. Synchronisation and deadlocks (extensions)

**Q: How did you implement semaphores?**
A struct per semaphore: name, value, and a **FIFO array of waiting pids** (`src/engine/semaphore.c`).
- `wait`: if value > 0, decrement and continue. Otherwise the process becomes `BLOCKED_SEM` and joins the end of the waiter list.
- `signal`: if somebody is waiting, the permit is handed **directly to the first waiter** (it becomes READY and the value stays the same). Otherwise value++.
Handing over directly means FIFO order and no lost wake-ups. We tested it on producer-consumer, readers-writers and dining philosophers.

**Q: How do you detect deadlock?**
Detection runs each time a process blocks on a resource or semaphore (`src/engine/deadlock.c`):
1. **Resources:** build a **wait-for graph** (an edge P → Q if P waits for a resource Q holds) and follow the edges from each process; returning to the start is a cycle.
2. **Semaphores:** a semaphore has no owner, so a plain graph does not work. We start with all blocked processes in a "stuck" set and repeatedly remove any process that could still be woken: its semaphore has a permit, or a process **outside** the set still has a `signal` for that semaphore in its remaining script. Whoever remains can never wake up, and a cycle among them is a real deadlock, never a false alarm.

**Q: How do you recover?**
`deadlock_recovery none|kill|rollback`. The victim is the last process in the cycle. **Kill** terminates it and gives back everything it holds: resources and semaphore permits (like System V `SEM_UNDO`). **Rollback** restores it to its saved checkpoint (the `K` burst) and gives back only the permits it took after that. A victim with no checkpoint, or already rolled back 3 times, is killed instead, so the run always ends. The default `none` stops at the deadlock so you can see it.

**Q: What is the difference between a deadlock and a stall?**
Stall = everybody left is blocked, but there is no cycle (for example, waiting for a signal that no process will ever send). We report it as `STALLED` and stop the run instead of looping forever.

**Q: IPC and checkpoints?**
IPC is a mailbox array: `S<pid>` sends, `W<pid>` receives (blocks as `BLOCKED_IPC` until a message from that sender arrives). A checkpoint (`K`) copies the PCB into a slot; restoring puts back the burst position, remaining times and page-reference position.

**Q: Fork and wait?**
Children are declared in the workload with `parent=NAME` and come to life when the parent runs a `fork` burst. `wait` reaps a zombie child immediately or blocks until a child exits. A child that exits before its parent waits is a **zombie**. Children of a parent that exits are **orphans**, adopted and reaped by init (`src/engine/proctree.c`). We declare children in advance instead of copying the parent so every run can be saved, reset and replayed exactly.

---

## G. Real-time and multi-core (extensions)

**Q: How do periodic tasks work?**
A process with `period=P` runs its bursts once per period (one "job"). When a job finishes, the bursts rewind and the process sleeps (`PROC_SLEEPING`) until the next release. Its deadline is release + relative deadline (default: the period). If the job is not finished at that tick, we log a `DEADLINE_MISS`.

**Q: Rate Monotonic vs EDF?**
Both are preemptive and implemented with the same comparison helper (`src/sched/realtime.c`). RM uses a **fixed** priority: a shorter period means a higher priority. EDF uses a **dynamic** one: the job with the earliest absolute deadline runs. We also compute schedulability (`rt_analyze`): utilisation U = Σ Cᵢ/Tᵢ, the RM bound n(2^(1/n) − 1), the EDF test U ≤ 1, and the hyperperiod (LCM of the periods). `rt_deadline_miss.txt` shows a set that misses under RM but not under EDF.

**Q: How do you simulate multiple cores?**
`cores N` (up to 4) gives `running_pid[N]`, and every tick `dispatch_idle_cores` asks the scheduler to fill each idle core. With normal policies all cores share one ready queue. The **SMP** scheduler gives each core its own queue: a process goes back to the core it last used (warm cache), otherwise to the least-loaded core. An idle core **steals** from the busiest core, and every 4 ticks a balancer moves one process if the loads differ by 2 or more. **Affinity** (`affinity=0,2`) is a bitmask of allowed cores that SMP respects.

---

## H. Frontends

**Q: How does the GUI work?**
raylib, **immediate mode**: 60 times a second we redraw the whole screen from the current state. Nodes (Ready Queue, Scheduler, CPU, Memory, Disk, processes) sit on a canvas you can pan and zoom. The GUI never changes the simulation directly; it calls `sim_api.h` (spawn, reset, set policy, step).

**Q: How does the animation know what happened?**
Through an **observer callback** (`sim_set_observer`). The engine calls it for every event it logs, in order. `gui/anim.c` turns each event into a token moving between nodes (DISPATCH: Ready → Scheduler → CPU; page fault: CPU → Memory → Disk), and `gui/explain.c` writes a sentence explaining why it happened. The observer only reads, so watching the run cannot change it (the trace hash is the same with and without the GUI).

**Q: How does "step back" work?**
In the GUI: reset to tick 0 and replay up to the target tick. That is exact because the engine is deterministic, and it is cheap because runs are short. In the CLI shell and the TUI we keep the last 500 full snapshots (struct copies) in a ring buffer.

**Q: How does the TUI work?**
ncurses: one function per panel (cores, Gantt strip, process table, frame grid, metrics), redrawn every tick. Keys switch the scheduler or replacement policy live (`M`, `P`), step back (`B`), inject faults (`K` kill, `D` remove RAM) and show a scheduler comparison (`C`).

---

## I. Labs (extensions)

**Q: What are the Labs?**
Four standalone algorithm modules with a GUI tab each. They do not touch the main simulation, so they cannot change its results:
- **Reference string:** FIFO/LRU/Clock/OPT frame tables step by step. It runs through the real engine, so its answers match `prism-cli`. It can import a memory trace from valgrind.
- **Disk scheduling:** FCFS, SSTF, SCAN, C-SCAN, LOOK, C-LOOK with the seek diagram. Textbook queue 98, 183, 37, 122, 14, 124, 65, 67 with the head at 53 gives total head movement 640 / 236 / 236 / 382 / 299 / 322.
- **Contiguous allocation:** first / best / worst / next fit, merging free holes, compaction, external fragmentation.
- **Address translation:** page number / offset split, multi-level tables, TLB hit ratio and effective access time.

---

## J. Hard questions, limitations, honest answers

**Q: What is not realistic?**
- Context switches are counted but cost no time.
- SJF/SRTF know exact burst lengths (a real OS predicts them).
- OPT knows the future (that is the point: it is the yardstick).
- No dirty pages / write-back cost: every fault costs the same `disk_latency`.
- One-level page table in the main simulator (multi-level is in the lab).
- CFS and BFS model the *selection rule* of the Linux schedulers, not the kernel code (no red-black tree).

**Q: Known quirks (be ready if the teacher spots them)**
- **I/O and fault timing:** I/O and fault counters are decremented at the start of a tick, and a process that wakes can be dispatched in that same tick. So `C2,I3,C2` alone gives the Gantt chart `AA..AA` (2 idle ticks, not 3), and a fault with `disk_latency 2` leaves the CPU idle for 1 tick. `total_io_time` still reports 3. Explanation: the last I/O tick and the first tick back on the CPU are the same tick in our model.
- **Fault rate:** the access that faulted is retried after the page arrives (instruction restart), and the retry counts as another access. The classic 20-reference string with FIFO has 15 faults over **35** accesses (42.9 %), not 15/20 (75 %). The fault *count* matches the textbook. Only the rate's denominator differs.
- **CPU time with faults:** the tick in which a fault happens counts as CPU time (the faulting access used the CPU), but the burst does not advance. A `C20` process with 15 faults shows 35 CPU ticks.

**Q: What is the time complexity of a scheduling decision?**
FCFS / RR / MLFQ: O(1) push and pop. SJF / SRTF / CFS / BFS: O(n) linear scan of the ready queue (n ≤ 64; a heap or red-black tree would give O(log n) but is not worth it at this size). Victim selection: O(frames) for FIFO/LRU/Clock, O(frames × references) for OPT.

**Q: What are the limits?**
64 processes, 64 bursts each, 256 page references each, 64 virtual pages per process, 128 frames, 4 cores, 16 semaphores, 16 resources, 8192 events in the log (the hash keeps counting after that). All of them are constants in `include/prism/types.h`.

**Q: What would you improve next?**
Burst-length prediction for SJF, a context-switch cost, dirty-page write-back, a working-set or page-fault-frequency policy to fix thrashing automatically, and a priority scheduler with aging.

**Q: Which part was the hardest?**
Pick one you can explain well. Good candidates: keeping everything deterministic (so the hash matches across reset, rewind and the GUI); live scheduler switching without losing processes; semaphore deadlock detection without false alarms.

---

## K. Numbers to remember

| What | Answer |
|---|---|
| Textbook processes (P1 0/8, P2 1/4, P3 2/9, P4 3/5) avg waiting | FCFS 8.75, SJF 7.75, SRTF 6.5, RR q=4 11.75 |
| Classic string `7,0,1,2,0,3,0,4,2,3,0,3,2,1,2,0,1,7,0,1`, 3 frames | FIFO 15, LRU 12, Clock 14, OPT 9 faults |
| Belady string `1,2,3,4,1,2,5,1,2,3,4,5`, FIFO | 3 frames → 9 faults, 4 frames → 10 |
| MLFQ | 3 levels, quanta 2 / 4 / 8, boost every 50 ticks |
| RR default quantum | 2 (set with `quantum N`) |
| CFS weights (priority 0–4) | 1024, 820, 640, 480, 320; slice 2 ticks |
| Disk lab (head 53) | FCFS 640, SSTF 236, SCAN 236, C-SCAN 382, LOOK 299, C-LOOK 322 |
| Tests | 9 suites, 72 tests, all green under `make debug` |

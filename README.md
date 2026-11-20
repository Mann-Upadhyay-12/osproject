# PRISM: Process, Resource & Interprocess Simulation Model

A deterministic operating-system simulator in pure C11: 9 CPU schedulers, 4 page-replacement policies, semaphores, deadlock detection, a process tree, a headless CLI and a raylib GUI. PRISM models the interaction between **CPU scheduling** and **virtual memory**: a page fault blocks a process, which changes what the scheduler does next.

![prism-gui running a scenario](docs/prism-gui-demo.gif)

*`prism-gui`: processes travel between the ready queue, CPU and disk while every scheduling decision is explained.*

---

## Syllabus Coverage

| Unit | Topic | Where in PRISM |
|---|---|---|
| 2 | Process states, transitions, PCB, context switching | `pcb_t` (`include/prism/pcb.h`), state colours + state timeline in the GUI, context-switch counter |
| 2 | Process relationship | `fork` / `wait` bursts, zombies, orphans adopted by init (`src/engine/proctree.c`, GUI Tree tab) |
| 3 | Scheduling criteria | Utilisation, throughput, turnaround, waiting, response (`src/engine/metrics.c`, results table) |
| 3 | FCFS, SJF, SRTF (preemptive SJF), Round Robin | `src/sched/schedulers.c`; priorities are used by MLFQ levels and CFS/BFS weights (extras: MLFQ, CFS, BFS, Adaptive) |
| 3 | Multiple-processor scheduling | Up to 4 cores, per-core run queues, affinity, load balancing (`src/sched/smp.c`) |
| 4 | Semaphores, producer/consumer, readers-writers, dining philosophers | `src/engine/semaphore.c`, presets in `workloads/`, GUI Sync tab |
| 4 | IPC | Message send/receive between processes (`src/engine/extensions.c`) |
| 5 | Deadlock detection and recovery | Wait-for graph cycle detection, recovery by termination or checkpoint rollback |
| 6 / 7 | Paging, page faults, page replacement | Per-process page tables, frame table, FIFO / LRU / Clock / OPT, Belady's anomaly, thrashing |

---

## Key Highlights & Architectural Decisions

1. **Flat, Pointer-Free State (`sim_t`)**:
   - The entire simulation machine state lives in a single, contiguous struct with fixed-capacity arrays.
   - Ready queues and page tables use 16-bit indices instead of pointers.
   - **Snapshot & Rewind**: Taking a snapshot of the entire machine is a single `memcpy` (`sim_snapshot`), enabling interactive rewind and replay during demos.

2. **Guaranteed Determinism**:
   - Uses an internal 64-bit `xorshift64*` PRNG rather than `rand()` from host libc.
   - Produces byte-identical event logs verified via 64-bit **FNV-1a log hashing**.
   - `Same workload + same seed + same policies = byte-identical event log hash`.

3. **Pluggable Policy Ops Tables**:
   - **Schedulers (`sched_ops_t`)**: 9 deterministic policies supported:
     - `FCFS`: First-Come First-Served.
     - `SJF`: Shortest Job First (non-preemptive).
     - `SRTF`: Shortest Remaining Time First (preemptive on arrival and wake).
     - `Round Robin`: Quantum-based timeslicing.
     - `MLFQ`: 3-level Multi-Level Feedback Queue with priority boosting.
     - `Adaptive`: Starvation aging + page-fault thrashing awareness.
     - `CFS`: a simplified Completely Fair Scheduler: per-process virtual runtime (`vruntime`) weighted by priority, 2-tick slices, and waking processes placed at `min_vruntime` with one slice of credit.
     - `BFS`: a simplified Brainfuck Scheduler: single run queue, earliest virtual deadline first (`virtual_deadline`), deadline pushed out by priority.
     - `SMP`: one Round Robin queue per core, cache-warm placement, idle cores steal work, CPU affinity respected.
   - CFS and BFS model the selection rule of their Linux namesakes, not the kernel implementations (no red-black tree, no per-CPU queues). With equal priorities BFS behaves like Round Robin with a 2-tick quantum.
   - **Page Replacement (`repl_ops_t`)**: FIFO, LRU, Clock (second chance), and Optimal (Belady's OPT). Switchable at runtime.

4. **The Integration Loop**:
   - CPU burst accesses virtual page $\to$ page fault blocks process $\to$ disk services after $N$ ticks $\to$ frame allocated/evicted $\to$ process restored to `READY`.

5. **Frontends**:
   - `libprism.a`: Standalone C library with zero I/O or GUI dependencies.
   - `prism-cli`: Headless batch experiment runner, text Gantt chart generator, and CSV exporter.
   - `prism-gui`: raylib "Packet Tracer for processes" (see below).

---

## Architecture Diagram

```mermaid
flowchart TD
    subgraph CoreEngine ["libprism Engine (src/engine/)"]
        Clock["Deterministic Clock (tick_t)"]
        State["Flat Pointer-Free Machine State (sim_t)"]
        PRNG["xorshift64* PRNG & FNV-1a Hasher"]
        EventLog["Byte-Identical Event Log"]
    end

    subgraph CPU ["CPU Subsystem (src/sched/)"]
        Cores["Cores 1..4 Dispatcher"]
        SchedOps["struct sched_ops"]
        FCFS["FCFS"]
        SJF["SJF"]
        SRTF["SRTF"]
        RR["Round Robin"]
        MLFQ["MLFQ"]
        Adaptive["Adaptive"]
        CFS["CFS"]
        BFS["BFS"]
        SMP["SMP"]
        SchedOps --> FCFS
        SchedOps --> SJF
        SchedOps --> SRTF
        SchedOps --> RR
        SchedOps --> MLFQ
        SchedOps --> Adaptive
        SchedOps --> CFS
        SchedOps --> BFS
        SchedOps --> SMP
    end

    subgraph Memory ["Virtual Memory Subsystem (src/vm/)"]
        Frames["Physical Frame Table"]
        PageTable["Per-Process Page Tables"]
        ReplOps["struct repl_ops"]
        FIFO["FIFO"]
        LRU["LRU"]
        ClockPol["Clock (Second-Chance)"]
        OPT["Optimal (Belady Yardstick)"]
        ReplOps --> FIFO
        ReplOps --> LRU
        ReplOps --> ClockPol
        ReplOps --> OPT
    end

    subgraph Frontends ["Front-Ends"]
        CLI["prism-cli (Headless / CSV / Experiments)"]
        GUI["prism-gui (raylib canvas, Compare, Explain)"]
    end

    API["sim_api.h: spawn / reset / live policy switch / observer"]

    Clock --> State
    State <--> CPU
    State <--> Memory
    Memory -- "Page Fault & Eviction" --> Cores
    State --> EventLog
    State --> API
    API --> CLI
    API --> GUI
```

---

## Directory Layout

```
.
├── Makefile                     # Release, ASan/UBSan, valgrind, gui targets
├── include/prism/
│   ├── types.h  pcb.h  sim.h    # Flat sim_t machine state, PCB, events, limits
│   ├── prng.h   hash.h          # xorshift64* generator, FNV-1a trace hash
│   ├── sched.h  vm.h            # sched_ops_t / repl_ops_t policy interfaces
│   ├── sim_api.h                # Interactive API used by every frontend
│   ├── scenario.h               # Scenario save/load (workload + GUI layout)
│   ├── metrics.h                # Metrics and same-seed algorithm comparison
│   └── workload.h               # Workload parser and generators
├── src/
│   ├── engine/                  # sim.c (tick loop), sim_api.c, scenario.c, metrics.c, workload.c,
│   │                            # semaphore.c, proctree.c, extensions.c (deadlock, IPC, checkpoints)
│   ├── sched/                   # schedulers.c (FCFS, RR, SJF, SRTF, MLFQ, Adaptive, CFS, BFS), smp.c
│   ├── vm/replacement.c         # FIFO, LRU, Clock, Optimal
│   └── cli/                     # prism-cli: main.c, report.c, experiments.c
├── gui/                         # prism-gui (raylib): canvas, animation, explain, Gantt, compare, sync, tree
├── tests/                       # 6 suites: core, API, metrics, SMP, sync, process tree
└── workloads/                   # 15 scenarios, each with a comment on what to look for
```

---

## Quickstart & Build Targets

Needs a C11 compiler and `make`. `prism-gui` needs raylib 5.x. The core library and `prism-cli` need only libc and libm.

```bash
make              # build/libprism.a, prism-cli  (-O2 -Wall -Wextra -Wpedantic, warning-free)
make test         # build and run every tests/test_*.c
make sanitize     # clean rebuild + tests under AddressSanitizer and UBSan (leak check on)
make valgrind     # tests under valgrind (needs glibc debug symbols installed)
make gui          # prism-gui
make experiments  # ./prism-cli --all-exp
./prism-cli --help
```

### Test output

`make test` runs 45 tests in six suites, most of them checking textbook answers:

| Suite | Tests | Checks |
|---|---|---|
| `test_prism.c` | 10 | Determinism, snapshot/rewind, FIFO 15 / LRU 12 / OPT 9, Belady's anomaly, SJF/SRTF, CFS/BFS, deadlock detection + rollback, IPC |
| `test_api.c` | 12 | Spawn, remove, reset, live policy switch, observer, scenario save/load |
| `test_metrics.c` | 6 | Average waiting time per scheduler on the textbook RR workload, utilisation, throughput |
| `test_smp.c` | 4 | Per-core queues, work stealing, affinity |
| `test_sync.c` | 7 | Semaphores, producer/consumer, dining philosophers (deadlock and fix), readers-writers |
| `test_tree.c` | 6 | fork/wait, zombies, orphans adopted by init |

All of them also pass under `make sanitize` with no ASan, UBSan or leak reports.

---

## Experiments

### Experiment 1: Scheduler comparison on a mixed workload
Six processes (CPU-bound, interactive, I/O-bound) under all 8 schedulers, same seed:
```bash
./prism-cli --exp1
```
```
Scheduler    Avg Wait   Avg Turn   Avg Resp   Ctx Switches CPU Util %
----------------------------------------------------------------------
FCFS         64.50      119.50     1.67       88           98.1     %
SJF          28.00      62.50      9.50       47           95.8     %
SRTF         27.83      61.33      10.17      51           93.3     %
Round Robin  68.50      125.50     1.67       112          99.4     %
MLFQ         58.67      104.17     1.67       81           99.3     %
Adaptive     69.50      124.50     1.67       103          96.9     %
CFS          55.17      97.17      2.00       83           98.5     %
BFS          68.50      125.50     1.67       112          99.4     %
```
SJF and SRTF minimise waiting time at the cost of response time. BFS equals Round Robin here because every process has the same priority.

### Experiment 2: Replacement policy vs. frame count, and Belady's anomaly
FIFO, LRU, Clock and Optimal on Belady's reference string `[1, 2, 3, 4, 1, 2, 5, 1, 2, 3, 4, 5]` and the classic 20-reference string:
```bash
./prism-cli --exp2
```
```
Frames   FIFO       LRU        Clock      OPT
3        9          10         9          7
4        10         8          10         6          <-- Belady Anomaly! (FIFO 3f=9 vs 4f=10)
5        5          5          5          5

Classic reference string (3 frames): FIFO=15 | LRU=12 | Clock=14 | OPT=9
```

### Experiment 3: Shrinking RAM and thrashing
Four processes with a combined working set of 12 pages, run with 12, 6 and 3 frames:
```bash
./prism-cli --exp3
```
```
Frames     Policy       CPU Util     Total Faults Total Ticks
12         RoundRobin   95.7       % 12           138
12         Adaptive     95.7       % 12           138
6          RoundRobin   88.7       % 100          248
6          Adaptive     88.7       % 100          248
3          RoundRobin   88.7       % 100          248
3          Adaptive     88.7       % 100          248
```
With 12 frames there are only the 12 cold faults. Once the working set no longer fits, every one of the 100 references faults and the run takes 248 ticks instead of 138. The Adaptive scheduler does **not** help on this workload: all four processes thrash equally, so demoting the thrashing ones changes nothing.

### Rewind and determinism
```bash
./prism-cli --rewind-demo
```
Snapshots the machine at tick 15, runs to completion, restores the snapshot, runs again, and checks that both runs end with the same FNV-1a trace hash.

Other demos: `--compare-sched`, `--compare-vm`, `--deadlock-demo` (wait-for-graph cycle detection and checkpoint rollback), `--all-exp`.

A flag given on the command line overrides the matching line of the workload file:
```bash
./prism-cli --workload workloads/interactive_mix.txt --sched cfs --repl clock --csv
```

---

## Interactive API & Scenario Files

Frontends drive the simulator through `include/prism/sim_api.h` rather than editing `sim_t` directly:

- `sim_spawn_process()` builds a process from a `proc_spec_t` (bursts + page references). Called mid-run, the process **arrives now**.
- `sim_remove_process()` / `sim_update_process()`, `sim_reset()` (rewind to tick 0, keep the scenario).
- `sim_set_sched()` / `sim_set_repl()` switch policies live; `sim_set_frames()` resets.
- `sim_step_event()` advances to the next notable event; `sim_set_observer()` streams every trace event to the UI.

Scenario files use the workload format plus optional `priority=` keys and GUI layout lines. Older tools ignore both, so a saved scenario still runs in `prism-cli`:

```
sched rr
quantum 4
proc Editor arrival=0 priority=1 bursts=C8,I3,C4 pages=loop:0:5:2
layout node=cpu x=640 y=200
```

The GUI design is in `GUI_PLAN.md`.

## Graphical Simulator (`prism-gui`)

![prism-gui](docs/prism-gui.png)

A "Packet Tracer for processes": build an OS scenario on a canvas, then run it and watch processes move through the system.

- **Build:** drag *Process*, *Ready Queue*, *Scheduler*, *CPU*, *Memory* and *Disk / I-O* from the palette. The Process Builder scripts each process: name, arrival, priority, CPU/I-O bursts and page references. It also has templates (CPU-bound, I/O-bound, interactive, memory hog) and a seeded Random option.
- **Run:** Run/Pause (Space), Step to the next event (N), single tick (T), **Back one tick (B)**, speed slider, Reset (R). Each transition becomes a token travelling along the links. Memory frames flash on load (green) and eviction (red). Clicking the Gantt chart or the state timeline jumps to that tick (the run is deterministic, so rewinding = replaying from 0).
- **Explain:** every decision is narrated as it happens, with the reason the algorithm used: "SJF picks P2 for core 0: shortest next CPU burst (4 ticks). Still waiting: P3=9, P4=5", "RAM is full. LRU evicts page 3 of P1 from frame 2: it is the least recently used (last use t12)". The newest sentences also appear over the canvas. The Scheduler and Memory inspectors show a card for the current algorithm (rule, preemptive or not, strengths, weaknesses).
- **Interact while running:** inject a new process (it arrives *now*), switch the scheduler or replacement policy live, change disk latency.
- **Inspect:** click any node for its PCB, burst progress, page table, queues, frame table and controls.
- **Panels:** Explain / Event list / Sync (semaphore values, waiter queues, deadlock banner) / Tree (process tree) on the left; textbook CPU Gantt chart, per-process state timeline and the **results table** (arrival, CPU, start, finish, turnaround, waiting, response, faults, with averages) in the middle; live metrics with a thrashing flag and the trace hash on the right.
- **Files:** Save/Load (Ctrl+S / Ctrl+O), test cases from `workloads/`, or drag a file onto the window. Scenario files include the node layout and still run in `prism-cli`. Loading a bundled test case points Save at `my_<name>.txt`, so the presets are never overwritten.

### Compare view (Tab)

![compare](docs/prism-compare.png)

Runs the same test cases under several algorithms and puts the results side by side. Every run is a fresh copy of the test case with the same seed (`sim_prepare_variant`), so only the algorithm differs.

- **CPU scheduling:** pick any of the 9 schedulers and any test cases (the current scenario plus every `workloads/*.txt`). Optional quantum override. A grouped bar chart shows one metric (avg waiting / turnaround / response, max waiting, context switches, CPU utilisation, throughput, makespan) over all test cases and names the algorithm that wins most often. The focused test case gets a full table (best value green, worst red) and **one Gantt chart per algorithm on a shared time axis**.
- **Page replacement:** FIFO / LRU / Clock / OPT with an optional frame-count override. Shows **faults vs number of frames** for each policy (Belady's anomaly is detected and called out) and the **textbook frame table**: frame contents after every reference, faults marked F, the loaded frame in red, hits boxed in green.
- **Open** on any row loads that test case in the Simulate view with that algorithm, ready to step through.

![compare-vm](docs/prism-compare-vm.png)

Bundled test cases, each with a comment saying what to look for (shown in the Compare view): `textbook_rr`, `convoy` (FCFS convoy effect), `starvation` (SJF/SRTF starve a long job), `interactive_mix` (response time: MLFQ vs FCFS), `classic_vm` (FIFO 15 / LRU 12 / OPT 9), `belady`, `locality` (LRU beats FIFO), `thrashing`, `mixed_demo`, `smp_affinity`, `producer_consumer`, `readers_writers`, `dining_philosophers` (+ `_fixed`), `process_tree`.

Build it (raylib 5.x; the simulator core stays library-free):

```bash
# with raylib installed (brew install raylib / apt install libraylib-dev / vcpkg)
make gui
# or against a raylib source checkout
make -C ~/raylib/src PLATFORM=PLATFORM_DESKTOP && make gui RAYLIB_DIR=~/raylib
./prism-gui workloads/mixed_demo.txt
```

`./prism-gui FILE --ticks N --select NODE --shot out.png` renders one frame to a PNG and exits (used for screenshots and headless smoke tests under Xvfb); it prints the final tick and trace hash. Other flags: `--tab explain|events|gantt|states|table`, `--compare sched|vm` (open the Compare view), `--back N` (rewind N ticks after `--ticks`, to check that replay is exact).

## Demo Script

1. **Open a scenario**: `./prism-gui workloads/mixed_demo.txt`. Point out the processes, ready queue, scheduler, CPU cores, memory and disk on the canvas.
2. **Step through a page fault**: press `N` a few times. A process touches a page that is not in RAM, turns red (`BLOCK_VM`), travels to the disk, and the CPU picks someone else. The Explain panel says why.
3. **Rewind**: press `B`, or click the Gantt chart, to go back to any tick.
4. **Switch policies mid-run**: change the scheduler (e.g. RR to MLFQ) and the replacement policy (e.g. FIFO to LRU) from the toolbar while it runs.
5. **Compare**: press `Tab`. Every scheduler runs on every test case; show the bar chart, the per-algorithm Gantt charts, and the page-replacement frame table with Belady's anomaly.
6. **Synchronisation and deadlock**: load `dining_philosophers`, run it, and open the Sync tab when all five philosophers block. Then load `dining_philosophers_fixed`.
7. **Headless experiments**: `./prism-cli --all-exp` prints the comparison tables and the Belady proof.

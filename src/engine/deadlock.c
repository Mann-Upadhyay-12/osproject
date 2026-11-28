#include "prism/sim.h"
#include "prism/text.h"
#include <string.h>

#define NO_PROCESS            (-1)
#define NO_CORE               (-1)
#define MAX_ROLLBACKS         3
#define CYCLE_OF_RESOURCES    0
#define CYCLE_WITH_SEMAPHORES 1

typedef uint64_t pid_set_t;
_Static_assert(PRISM_MAX_PROCESSES <= 64, "pid_set_t has one bit per process");
_Static_assert(PRISM_MAX_SEMAPHORES <= 32, "signal sets have one bit per semaphore");

typedef struct {
    pid_set_t stuck;
    uint32_t  will_signal[PRISM_MAX_PROCESSES];
} stuck_analysis_t;

static pid_set_t pid_bit(sim_pid_t pid) {
    return (pid_set_t)1 << pid;
}

static bool in_set(pid_set_t set, sim_pid_t pid) {
    return (set & pid_bit(pid)) != 0;
}

static bool has_deadlock(const sim_t *s) {
    return s->deadlock_detected && s->deadlock_cycle_len > 0;
}

static pid_set_t recorded_cycle(const sim_t *s) {
    pid_set_t set = 0;
    for (int k = 0; has_deadlock(s) && k < s->deadlock_cycle_len; k++) set |= pid_bit(s->deadlock_cycle[k]);
    return set;
}

static void store_cycle(sim_t *s, const sim_pid_t cycle[], int len) {
    s->deadlock_detected = true;
    s->deadlock_cycle_len = len;
    memcpy(s->deadlock_cycle, cycle, (size_t)len * sizeof(cycle[0]));
}

static void announce_deadlock(sim_t *s, int kind) {
    s->total_deadlocks_detected++;
    sim_log_event(s, EVENT_DEADLOCK_DETECTED, s->deadlock_cycle[0], NO_CORE, s->deadlock_cycle_len, kind);
}

static void build_wait_for_graph(const sim_t *s, sim_pid_t waits_for[]) {
    for (int i = 0; i < s->num_processes; i++) {
        waits_for[i] = NO_PROCESS;

        const pcb_t *p = &s->procs[i];
        if (p->state != PROC_BLOCKED_RESOURCE || p->waiting_resource < 0) continue;

        sim_pid_t holder = s->resources[p->waiting_resource].owner_pid;
        if (holder >= 0 && holder != i) waits_for[i] = holder;
    }
}

static bool detect_resource_cycle(sim_t *s) {
    sim_pid_t waits_for[PRISM_MAX_PROCESSES];
    build_wait_for_graph(s, waits_for);

    for (sim_pid_t start = 0; start < s->num_processes; start++) {
        if (waits_for[start] == NO_PROCESS) continue;

        bool visited[PRISM_MAX_PROCESSES] = {false};
        sim_pid_t path[PRISM_MAX_PROCESSES];
        int path_len = 0;

        for (sim_pid_t curr = start; curr != NO_PROCESS && !visited[curr]; curr = waits_for[curr]) {
            visited[curr] = true;
            path[path_len++] = curr;
            if (waits_for[curr] == start) {
                store_cycle(s, path, path_len);
                announce_deadlock(s, CYCLE_OF_RESOURCES);
                return true;
            }
        }
    }
    return false;
}

static bool waits_on_semaphore(const pcb_t *p) {
    return p->state == PROC_BLOCKED_SEM && p->waiting_semaphore >= 0;
}

static bool waits_on_resource(const pcb_t *p) {
    return p->state == PROC_BLOCKED_RESOURCE && p->waiting_resource >= 0;
}

static uint32_t semaphores_it_will_signal(const sim_t *s, const pcb_t *p) {
    bool gone = p->state == PROC_TERMINATED || p->state == PROC_UNUSED || sim_tree_unborn(s, p);
    if (gone) return 0;

    uint32_t signals = 0;
    int first = p->period > 0 ? 0 : p->curr_burst_idx;
    for (int b = first; b < p->num_bursts; b++) {
        const burst_t *burst = &p->bursts[b];
        if (burst->kind == BURST_SEM_SIGNAL && burst->target_id >= 0) signals |= 1u << burst->target_id;
    }
    return signals;
}

static bool someone_free_will_signal(const sim_t *s, const stuck_analysis_t *a, int32_t sem_id) {
    for (sim_pid_t q = 0; q < s->num_processes; q++) {
        if (!in_set(a->stuck, q) && (a->will_signal[q] & (1u << sem_id))) return true;
    }
    return false;
}

static bool could_be_woken(const sim_t *s, const stuck_analysis_t *a, sim_pid_t pid) {
    const pcb_t *p = &s->procs[pid];
    if (waits_on_resource(p)) {
        const sim_resource_t *res = &s->resources[p->waiting_resource];
        return res->available_instances > 0 || (res->allocated_mask & ~a->stuck) != 0;
    }
    int32_t sem_id = p->waiting_semaphore;
    return s->semaphores[sem_id].value > 0 || someone_free_will_signal(s, a, sem_id);
}

static void find_stuck_processes(const sim_t *s, stuck_analysis_t *a) {
    a->stuck = 0;
    for (sim_pid_t pid = 0; pid < s->num_processes; pid++) {
        const pcb_t *p = &s->procs[pid];
        a->will_signal[pid] = semaphores_it_will_signal(s, p);
        if (waits_on_semaphore(p) || waits_on_resource(p)) a->stuck |= pid_bit(pid);
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (sim_pid_t pid = 0; pid < s->num_processes; pid++) {
            if (!in_set(a->stuck, pid) || !could_be_woken(s, a, pid)) continue;
            a->stuck &= ~pid_bit(pid);
            changed = true;
        }
    }
}

static sim_pid_t resource_blocker(const sim_t *s, const stuck_analysis_t *a, sim_pid_t pid) {
    uint64_t holders = s->resources[s->procs[pid].waiting_resource].allocated_mask;
    for (sim_pid_t q = 0; q < s->num_processes; q++) {
        if (q != pid && in_set(a->stuck, q) && (holders & pid_bit(q))) return q;
    }
    return NO_PROCESS;
}

static sim_pid_t semaphore_blocker(const sim_t *s, const stuck_analysis_t *a, sim_pid_t pid) {
    int32_t sem_id = s->procs[pid].waiting_semaphore;
    uint32_t sem_bit = 1u << sem_id;
    bool signals_itself = (a->will_signal[pid] & sem_bit) != 0;
    sim_pid_t other_signaller = NO_PROCESS;

    for (sim_pid_t q = 0; q < s->num_processes; q++) {
        bool stuck_signaller = in_set(a->stuck, q) && (a->will_signal[q] & sem_bit);
        if (!stuck_signaller || q == pid) continue;
        if (s->procs[q].sem_held[sem_id] > 0) return q;
        if (other_signaller == NO_PROCESS) other_signaller = q;
    }
    if (signals_itself && s->procs[pid].sem_held[sem_id] > 0) return pid;
    if (other_signaller != NO_PROCESS) return other_signaller;
    return signals_itself ? pid : NO_PROCESS;
}

static sim_pid_t blocker_of(const sim_t *s, const stuck_analysis_t *a, sim_pid_t pid) {
    return waits_on_resource(&s->procs[pid]) ? resource_blocker(s, a, pid) : semaphore_blocker(s, a, pid);
}

static int cycle_from(const sim_t *s, const stuck_analysis_t *a, sim_pid_t start, sim_pid_t cycle[]) {
    int position[PRISM_MAX_PROCESSES];
    for (int i = 0; i < PRISM_MAX_PROCESSES; i++) position[i] = -1;

    sim_pid_t path[PRISM_MAX_PROCESSES];
    int path_len = 0;
    sim_pid_t curr = start;
    while (curr != NO_PROCESS && position[curr] < 0) {
        position[curr] = path_len;
        path[path_len++] = curr;
        curr = blocker_of(s, a, curr);
    }
    if (curr == NO_PROCESS) return 0;

    int len = path_len - position[curr];
    memcpy(cycle, &path[position[curr]], (size_t)len * sizeof(cycle[0]));
    return len;
}

static bool detect_blocked_cycle(sim_t *s, pid_set_t already_reported) {
    stuck_analysis_t analysis;
    find_stuck_processes(s, &analysis);

    sim_pid_t cycle[PRISM_MAX_PROCESSES];
    for (sim_pid_t start = 0; start < s->num_processes; start++) {
        if (!in_set(analysis.stuck, start)) continue;

        int len = cycle_from(s, &analysis, start, cycle);
        if (len == 0) continue;

        store_cycle(s, cycle, len);
        if (recorded_cycle(s) != already_reported) announce_deadlock(s, CYCLE_WITH_SEMAPHORES);
        return true;
    }
    return false;
}

bool sim_detect_deadlock(sim_t *s) {
    pid_set_t previous = recorded_cycle(s);
    s->deadlock_detected = false;
    s->deadlock_cycle_len = 0;

    if (detect_resource_cycle(s)) return true;
    return s->num_semaphores > 0 && detect_blocked_cycle(s, previous);
}

sim_pid_t sim_deadlock_victim(const sim_t *s) {
    return has_deadlock(s) ? s->deadlock_cycle[s->deadlock_cycle_len - 1] : NO_PROCESS;
}

bool sim_in_deadlock_cycle(const sim_t *s, sim_pid_t pid) {
    return pid >= 0 && pid < PRISM_MAX_PROCESSES && in_set(recorded_cycle(s), pid);
}

bool sim_recover_deadlock_terminate(sim_t *s) {
    if (!has_deadlock(s)) return false;

    sim_pid_t victim = sim_deadlock_victim(s);
    sim_release_all_resources(s, victim);
    sim_inject_kill(s, victim);

    s->total_deadlocks_recovered++;
    sim_log_event(s, EVENT_DEADLOCK_RESOLVED, victim, NO_CORE, 0, 0);
    sim_detect_deadlock(s);
    return true;
}

bool sim_recover_deadlock_rollback(sim_t *s) {
    if (!has_deadlock(s)) return false;

    sim_pid_t victim = sim_deadlock_victim(s);
    int slot = sim_checkpoint_slot(s, victim);
    bool starving = s->procs[victim].deadlock_rollbacks >= MAX_ROLLBACKS;
    if (slot < 0 || starving) return sim_recover_deadlock_terminate(s);

    sim_release_all_resources(s, victim);
    sim_sem_forget(s, victim);
    sim_sem_undo(s, victim, s->checkpoints[slot].saved_pcb.sem_held);
    sim_checkpoint_restore(s, victim, s->checkpoints[slot].checkpoint_id);
    s->procs[victim].deadlock_rollbacks++;

    s->total_deadlocks_recovered++;
    sim_log_event(s, EVENT_DEADLOCK_RESOLVED, victim, NO_CORE, 1, 0);
    sim_detect_deadlock(s);
    return true;
}

typedef bool (*deadlock_recover_fn)(sim_t *s);

typedef struct {
    const char         *key;
    deadlock_recover_fn recover;
} recovery_mode_t;

static const recovery_mode_t recovery_modes[DEADLOCK_RECOVERY_COUNT] = {
    [DEADLOCK_RECOVERY_NONE]     = {"none", NULL},
    [DEADLOCK_RECOVERY_KILL]     = {"kill", sim_recover_deadlock_terminate},
    [DEADLOCK_RECOVERY_ROLLBACK] = {"rollback", sim_recover_deadlock_rollback},
};

bool deadlock_recovery_lookup(const char *name, deadlock_recovery_t *out) {
    for (int m = 0; name && m < DEADLOCK_RECOVERY_COUNT; m++) {
        if (!text_equals_ignore_case(recovery_modes[m].key, name)) continue;
        *out = (deadlock_recovery_t)m;
        return true;
    }
    return false;
}

const char *deadlock_recovery_key(deadlock_recovery_t how) {
    return (unsigned)how < DEADLOCK_RECOVERY_COUNT ? recovery_modes[how].key : "?";
}

bool sim_recover_deadlock(sim_t *s, deadlock_recovery_t how) {
    bool known = (unsigned)how < DEADLOCK_RECOVERY_COUNT;
    return known && recovery_modes[how].recover && recovery_modes[how].recover(s);
}

void sim_resolve_deadlocks(sim_t *s) {
    for (int attempt = 0; attempt < PRISM_MAX_PROCESSES && has_deadlock(s); attempt++) {
        if (!sim_recover_deadlock(s, s->deadlock_recovery)) return;
    }
}

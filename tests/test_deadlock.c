#include "test_harness.h"
#include "prism/scenario.h"
#include "prism/sim_api.h"
#include "prism/workload.h"
#include <string.h>

#define PHILOSOPHERS 5
#define LAST_PHILOSOPHER (PHILOSOPHERS - 1)
#define STEP_LIMIT 1000

static sim_t *new_sim(void) {
    sim_t *s = malloc(sizeof(sim_t));
    if (!s) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    sim_init(s, 1, 8, 3, SCHED_RR, REPL_LRU, 42);
    return s;
}

static sim_t *load_workload(const char *path) {
    sim_t *s = new_sim();
    if (!workload_load_file(path, s, NULL)) {
        free(s);
        return NULL;
    }
    sim_set_policy(s, s->sched_policy, s->repl_policy);
    return s;
}

static sim_pid_t add_process(sim_t *s, const char *name, const char *bursts) {
    proc_spec_t spec;
    proc_spec_init(&spec, name);
    if (!workload_parse_bursts(&spec, bursts, s)) return -1;
    return sim_spawn_process(s, &spec);
}

static int count_events(const sim_t *s, event_type_t type) {
    int count = 0;
    for (uint32_t i = 0; i < s->event_count; i++) count += s->event_log[i].type == type;
    return count;
}

static bool every_fork_on_the_table(const sim_t *s) {
    for (int i = 0; i < PHILOSOPHERS; i++) {
        if (s->semaphores[i].value != 1) return false;
    }
    return true;
}

static void test_naive_dining_is_a_detected_cycle(void) {
    TEST_CASE("Semaphore deadlock: naive dining philosophers is detected as the cycle Phil0 -> ... -> Phil4");

    sim_t *s = load_workload("workloads/dining_philosophers.txt");
    ASSERT_TRUE(s != NULL);
    sim_run(s);

    ASSERT_TRUE(sim_is_stalled(s));
    ASSERT_TRUE(s->deadlock_detected);
    ASSERT_EQ(s->deadlock_cycle_len, PHILOSOPHERS);
    for (int k = 0; k < PHILOSOPHERS; k++) ASSERT_EQ(s->deadlock_cycle[k], k);
    ASSERT_EQ(sim_deadlock_victim(s), LAST_PHILOSOPHER);
    ASSERT_EQ(count_events(s, EVENT_DEADLOCK_DETECTED), 1);
    ASSERT_EQ(s->total_deadlocks_detected, 1);
    for (int i = 0; i < PHILOSOPHERS; i++) ASSERT_EQ(s->procs[i].sem_held[i], 1);
    free(s);
    TEST_PASS();
}

static void test_manual_kill_puts_the_fork_back(void) {
    TEST_CASE("Semaphore deadlock: killing the victim returns its fork (SEM_UNDO) and the others all eat");

    sim_t *s = load_workload("workloads/dining_philosophers.txt");
    ASSERT_TRUE(s != NULL);
    sim_run(s);
    ASSERT_TRUE(sim_recover_deadlock(s, DEADLOCK_RECOVERY_KILL));

    ASSERT_FALSE(s->deadlock_detected);
    ASSERT_FALSE(sim_is_stalled(s));
    ASSERT_EQ(s->procs[LAST_PHILOSOPHER].state, PROC_TERMINATED);
    ASSERT_EQ(count_events(s, EVENT_SEM_UNDO), 1);
    ASSERT_EQ(s->total_deadlocks_recovered, 1);

    sim_run(s);
    ASSERT_FALSE(sim_is_stalled(s));
    ASSERT_EQ(s->completed_processes, PHILOSOPHERS);
    ASSERT_EQ(count_events(s, EVENT_PROC_KILLED), 1);
    ASSERT_EQ(count_events(s, EVENT_PROC_TERMINATE), PHILOSOPHERS - 1);
    ASSERT_TRUE(every_fork_on_the_table(s));
    free(s);
    TEST_PASS();
}

static void test_automatic_rollback_lets_everyone_eat(void) {
    TEST_CASE("Semaphore deadlock: 'deadlock_recovery rollback' with checkpoints finishes with nobody killed");

    sim_t *s = load_workload("workloads/dining_philosophers_recovery.txt");
    ASSERT_TRUE(s != NULL);
    ASSERT_EQ(s->deadlock_recovery, DEADLOCK_RECOVERY_ROLLBACK);
    sim_run(s);

    ASSERT_FALSE(sim_is_stalled(s));
    ASSERT_FALSE(s->deadlock_detected);
    ASSERT_EQ(s->completed_processes, PHILOSOPHERS);
    ASSERT_EQ(count_events(s, EVENT_PROC_KILLED), 0);
    ASSERT_EQ(count_events(s, EVENT_PROC_TERMINATE), PHILOSOPHERS);
    ASSERT_TRUE(s->total_deadlocks_recovered >= 1);
    ASSERT_TRUE(s->procs[LAST_PHILOSOPHER].deadlock_rollbacks >= 1);
    ASSERT_TRUE(every_fork_on_the_table(s));
    free(s);
    TEST_PASS();
}

static void test_setting_recovery_resolves_a_live_deadlock(void) {
    TEST_CASE("Semaphore deadlock: switching recovery on while deadlocked resolves it at once");

    sim_t *s = load_workload("workloads/dining_philosophers.txt");
    ASSERT_TRUE(s != NULL);
    sim_run(s);
    ASSERT_EQ(sim_set_deadlock_recovery(s, "sometimes"), SIM_ERR_NAME);
    ASSERT_TRUE(s->deadlock_detected);

    ASSERT_EQ(sim_set_deadlock_recovery(s, "ROLLBACK"), SIM_OK);
    ASSERT_FALSE(s->deadlock_detected);
    ASSERT_EQ(count_events(s, EVENT_PROC_KILLED), 1);
    sim_run(s);
    ASSERT_EQ(s->completed_processes, PHILOSOPHERS);
    ASSERT_TRUE(every_fork_on_the_table(s));
    free(s);
    TEST_PASS();
}

static void test_no_false_alarm_in_working_programs(void) {
    TEST_CASE("Semaphore deadlock: no false alarm in the fixed philosophers, producer-consumer, readers-writers");

    static const char *const files[] = {
        "workloads/dining_philosophers_fixed.txt", "workloads/producer_consumer.txt", "workloads/readers_writers.txt"
    };
    for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
        for (int policy = 0; policy < SCHED_COUNT; policy++) {
            for (int cores = 1; cores <= PRISM_MAX_CORES; cores++) {
                sim_t *s = load_workload(files[f]);
                ASSERT_TRUE(s != NULL);
                ASSERT_EQ(sim_set_cores(s, cores), SIM_OK);
                ASSERT_EQ(sim_set_sched(s, sched_get_ops((sched_policy_t)policy)->key, 0), SIM_OK);
                sim_run(s);
                ASSERT_FALSE(sim_is_stalled(s));
                ASSERT_EQ(count_events(s, EVENT_DEADLOCK_DETECTED), 0);
                free(s);
            }
        }
    }
    TEST_PASS();
}

static void test_self_deadlock_blames_the_holder(void) {
    TEST_CASE("Semaphore deadlock: wait(m) twice is a one-process cycle; killing it frees the bystander");

    sim_t *s = new_sim();
    sim_add_semaphore(s, "m", 1);
    sim_pid_t twice = add_process(s, "Twice", "C1,wait:m,C1,wait:m,C1,signal:m,signal:m");
    sim_pid_t bystander = add_process(s, "Bystander", "C2,wait:m,C1,signal:m");
    ASSERT_TRUE(twice >= 0 && bystander >= 0);

    sim_run(s);
    ASSERT_TRUE(s->deadlock_detected);
    ASSERT_EQ(s->deadlock_cycle_len, 1);
    ASSERT_EQ(sim_deadlock_victim(s), twice);

    ASSERT_TRUE(sim_recover_deadlock(s, DEADLOCK_RECOVERY_KILL));
    sim_run(s);
    ASSERT_EQ(s->procs[bystander].state, PROC_TERMINATED);
    ASSERT_EQ(count_events(s, EVENT_PROC_TERMINATE), 1);
    ASSERT_EQ(s->semaphores[0].value, 1);
    free(s);
    TEST_PASS();
}

static void test_rollback_returns_only_permits_taken_after_the_checkpoint(void) {
    TEST_CASE("Semaphore deadlock: rollback gives back what was taken after the checkpoint, keeps the rest");

    sim_t *s = new_sim();
    int32_t a = sim_add_semaphore(s, "a", 1);
    int32_t b = sim_add_semaphore(s, "b", 1);
    sim_add_semaphore(s, "c", 1);
    sim_pid_t q = add_process(s, "Q", "C1,wait:c,C2,wait:b,C1,signal:b,signal:c");
    sim_pid_t p = add_process(s, "P", "C1,wait:a,K,wait:b,C2,wait:c,C1,signal:c,signal:b,signal:a");
    ASSERT_TRUE(p >= 0 && q >= 0);
    ASSERT_EQ(sim_set_deadlock_recovery(s, "rollback"), SIM_OK);

    for (int i = 0; i < STEP_LIMIT && s->total_deadlocks_recovered == 0; i++) sim_step(s);
    ASSERT_EQ(s->total_deadlocks_recovered, 1);
    ASSERT_EQ(count_events(s, EVENT_CHECKPOINT_RESTORED), 1);
    ASSERT_EQ(s->procs[p].sem_held[a], 1);
    ASSERT_EQ(s->procs[p].sem_held[b], 0);
    ASSERT_EQ(s->semaphores[a].value, 0);
    ASSERT_EQ(s->procs[q].sem_held[b], 1);

    sim_run(s);
    ASSERT_EQ(s->completed_processes, 2);
    ASSERT_EQ(count_events(s, EVENT_PROC_KILLED), 0);
    for (int i = 0; i < s->num_semaphores; i++) ASSERT_EQ(s->semaphores[i].value, 1);
    free(s);
    TEST_PASS();
}

static void test_recovery_setting_round_trips(void) {
    TEST_CASE("Semaphore deadlock: the recovery setting survives reset and save/load with the same trace");

    sim_t *s = load_workload("workloads/dining_philosophers_recovery.txt");
    ASSERT_TRUE(s != NULL);
    sim_run(s);
    uint64_t hash = s->log_hash;

    sim_reset(s);
    ASSERT_EQ(s->deadlock_recovery, DEADLOCK_RECOVERY_ROLLBACK);
    sim_run(s);
    ASSERT_TRUE(s->log_hash == hash);

    const char *path = "build/test_deadlock_round_trip.txt";
    ASSERT_EQ(scenario_save(s, NULL, path), SIM_OK);
    sim_t *loaded = new_sim();
    ASSERT_EQ(scenario_load(loaded, NULL, path), SIM_OK);
    ASSERT_EQ(loaded->deadlock_recovery, DEADLOCK_RECOVERY_ROLLBACK);
    sim_run(loaded);
    ASSERT_TRUE(loaded->log_hash == hash);
    remove(path);
    free(loaded);
    free(s);
    TEST_PASS();
}

int main(void) {
    TEST_SUITE_BEGIN("PRISM deadlocks on semaphores (detection, kill, rollback)");
    test_naive_dining_is_a_detected_cycle();
    test_manual_kill_puts_the_fork_back();
    test_automatic_rollback_lets_everyone_eat();
    test_setting_recovery_resolves_a_live_deadlock();
    test_no_false_alarm_in_working_programs();
    test_self_deadlock_blames_the_holder();
    test_rollback_returns_only_permits_taken_after_the_checkpoint();
    test_recovery_setting_round_trips();
    TEST_SUITE_SUMMARY();
    return g_tests_failed == 0 ? 0 : 1;
}

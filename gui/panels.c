#include "gui_state.h"
#include "prism/metrics.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define TOOLBAR_H         30
#define EXPLAIN_HEADER_H  27
#define THRASH_WINDOW     40
#define THRASH_MIN_REFS   20
#define THRASH_PERCENT    40
#define MENU_ITEM_H       28.0f

const char *g_sched_items[SCHED_COUNT];
const char *g_repl_items[REPL_COUNT];

static bool proc_live(const sim_t *s, int pid) {
    return pid >= 0 && pid < s->num_processes && s->procs[pid].state != PROC_UNUSED;
}

static const sim_event_t *event_at(const gui_t *g, int i) {
    return &g->events[(g->events_start + (uint32_t)i) % GUI_EV_CAP];
}

void panels_init(void) {
    for (int i = 0; i < SCHED_COUNT; i++) g_sched_items[i] = sched_get_ops((sched_policy_t)i)->name;
    for (int i = 0; i < REPL_COUNT; i++) g_repl_items[i] = repl_get_ops((repl_policy_t)i)->name;
}

static void toggle_playing(gui_t *g) {
    if (g->playing) g->playing = false;
    else if (gui_start_running(g)) g->playing = true;
}

static float draw_view_tabs(gui_t *g, float x, float y) {
    if (ui_button_ex(20, (Rectangle){x, y, 84, TOOLBAR_H}, "Simulate", true, g->view == VIEW_SIM)) g->view = VIEW_SIM;

    if (ui_button_ex(21, (Rectangle){x + 86, y, 84, TOOLBAR_H}, "Compare", true, g->view == VIEW_COMPARE)) {
        if (g->view != VIEW_COMPARE) {
            g->playing = false;
            compare_mark_dirty(g);
        }
        g->view = VIEW_COMPARE;
    }
    return x + 186;
}

static float draw_playback_controls(gui_t *g, float x, float y) {
    sim_t *s = g->sim;

    if (ui_button_ex(1, (Rectangle){x, y, 70, TOOLBAR_H}, g->playing ? "Pause" : "Run", true, g->playing)) toggle_playing(g);
    x += 74;
    if (ui_button_ex(2, (Rectangle){x, y, 58, TOOLBAR_H}, "< Back", s->tick > 0, false)) gui_step_back(g);
    x += 62;
    if (ui_button(3, (Rectangle){x, y, 64, TOOLBAR_H}, "Step >")) gui_step_event(g);
    x += 68;
    if (ui_button(4, (Rectangle){x, y, 56, TOOLBAR_H}, "Reset")) gui_enter_edit(g);
    x += 64;

    ui_text(x, y - 2, 12, UI_TEXT_DIM, "tick");
    ui_text(x, y + 11, 18, g->mode == MODE_RUN ? UI_GOOD : UI_TEXT, "%" PRIu64, (uint64_t)s->tick);
    return x + 56;
}

static void draw_policy_pickers(gui_t *g, float x, float y) {
    sim_t *s = g->sim;

    int sched = (int)s->sched_policy;
    ui_text(x, y - 2, 12, UI_TEXT_DIM, "scheduler (live)");
    if (ui_dropdown(6, (Rectangle){x, y + 11, 116, 22}, g_sched_items, SCHED_COUNT, &sched)) {
        sim_set_sched(s, sched_get_ops((sched_policy_t)sched)->key, 0);
        gui_status(g, false, "Scheduler -> %s%s", g_sched_items[sched], g->mode == MODE_RUN ? " (applied live)" : "");
    }
    x += 122;

    int repl = (int)s->repl_policy;
    ui_text(x, y - 2, 12, UI_TEXT_DIM, "replacement (live)");
    if (ui_dropdown(7, (Rectangle){x, y + 11, 100, 22}, g_repl_items, REPL_COUNT, &repl)) {
        sim_set_repl(s, repl_get_ops((repl_policy_t)repl)->key);
        gui_status(g, false, "Replacement -> %s", g_repl_items[repl]);
    }
}

void panel_toolbar(gui_t *g, Rectangle r) {
    ui_claim_rect(r);
    DrawRectangleRec(r, UI_PANEL);
    DrawLine((int)r.x, (int)(r.y + r.height - 1), (int)(r.x + r.width), (int)(r.y + r.height - 1), UI_BORDER);

    float x = r.x + 10, y = r.y + 9;
    x = draw_view_tabs(g, x, y);

    if (g->view == VIEW_COMPARE) {
        ui_text(x, y + 6, 15, UI_TEXT_DIM, "Run the same test cases under several algorithms and compare the results side by side.");
        return;
    }

    x = draw_playback_controls(g, x, y);
    draw_policy_pickers(g, x, y);
}

static float draw_state_legend(float x, float y) {
    static const proc_state_t states[] = {
        PROC_NEW, PROC_READY, PROC_RUNNING, PROC_BLOCKED_IO, PROC_BLOCKED_FAULT, PROC_TERMINATED
    };
    static const char *labels[] = {
        "new", "ready", "running", "blocked: I/O", "blocked: page fault", "terminated"
    };

    ui_text(x, y, 13, UI_TEXT_DIM, "Process states");
    y += 20;
    for (int i = 0; i < 6; i++) {
        DrawRectangleRounded((Rectangle){x, y + 2, 12, 12}, 0.3f, 4, state_color(states[i]));
        ui_text(x + 18, y, 13, UI_TEXT, "%s", labels[i]);
        y += 18;
    }
    return y;
}

static void draw_key_help(float x, float y, float bottom) {
    static const char *keys[] = {
        "Space  run / pause", "N  step to next event", "T  one tick forward",
        "B  one tick back", "R  reset to edit", "A  add process (edit)",
        "Tab  Simulate / Compare", "Del  delete selected", "F  fit view",
        "Ctrl+S  save scenario", "wheel zoom, mid-drag pan"
    };
    const int num_keys = (int)(sizeof(keys) / sizeof(keys[0]));

    ui_text(x, y, 13, UI_TEXT_DIM, "Keys");
    y += 18;
    for (int i = 0; i < num_keys && y < bottom - 16; i++) {
        ui_text(x, y, 12, UI_TEXT_DIM, "%s", keys[i]);
        y += 16;
    }
}

void panel_palette(gui_t *g, Rectangle r) {
    ui_claim_rect(r);
    ui_panel(r, "Devices");

    float x = r.x + 10, y = r.y + 34, w = r.width - 20;
    ui_text(x, y, 12, UI_TEXT_DIM, "drag onto the canvas");
    y += 20;

    bool editing = g->mode == MODE_EDIT;
    if (ui_button_ex(100, (Rectangle){x, y, w, 34}, "Process", editing, false)) g->palette_drag = NODE_PROC;
    y += 38;
    if (ui_button_ex(99, (Rectangle){x, y, w, 26}, "+ 5 random", editing, false)) gui_random_processes(g, 5);
    y += 34;

    for (int k = 0; k < NODE_SYS_COUNT; k++) {
        bool can_add = !gui_has_node(g, k) && editing;
        if (ui_button_ex(101 + k, (Rectangle){x, y, w, 30}, g_sys_titles[k], can_add, false)) g->palette_drag = k;
        y += 36;
    }

    y = draw_state_legend(x, y + 10);
    draw_key_help(x, y + 10, r.y + r.height);
}

void panel_kv(cursor_t *c, const char *key, const char *fmt, ...) {
    char value[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(value, sizeof(value), fmt, ap);
    va_end(ap);

    ui_text(c->x, c->y, 14, UI_TEXT_DIM, "%s", key);
    ui_text(c->x + 130, c->y, 14, UI_TEXT, "%s", value);
    c->y += 19;
}

void panel_heading(cursor_t *c, const char *title) {
    c->y += 6;
    ui_text(c->x, c->y, 14, UI_ACCENT, "%s", title);
    c->y += 20;
}

Color event_color(event_type_t type) {
    switch (type) {
        case EVENT_PROC_ARRIVE:      return (Color){130, 180, 255, 255};
        case EVENT_PROC_DISPATCH:    return UI_GOOD;
        case EVENT_PROC_PREEMPT:     return (Color){160, 160, 255, 255};
        case EVENT_PROC_BLOCK_IO:
        case EVENT_PROC_WAKE_IO:     return UI_WARN;
        case EVENT_PAGE_FAULT:
        case EVENT_PROC_BLOCK_FAULT:
        case EVENT_PAGE_EVICT:       return UI_BAD;
        case EVENT_PROC_WAKE_FAULT:  return (Color){240, 140, 140, 255};
        case EVENT_PROC_TERMINATE:   return UI_TEXT;
        case EVENT_PAGE_ACCESS:      return UI_TEXT_DIM;
        default:                     return (Color){200, 150, 240, 255};
    }
}

static Rectangle tab_pane(Rectangle r, int first_id, const char *const *names, int count, int *tab) {
    ui_claim_rect(r);
    ui_panel(r, NULL);
    DrawRectangle((int)r.x, (int)r.y, (int)r.width, 26, UI_PANEL_HI);

    float x = r.x + 4;
    for (int i = 0; i < count; i++) {
        float w = ui_text_width(names[i], 14) + 22;
        if (ui_button_ex(first_id + i, (Rectangle){x, r.y + 2, w, 22}, names[i], true, *tab == i)) *tab = i;
        x += w + 4;
    }
    return (Rectangle){r.x + 1, r.y + 27, r.width - 2, r.height - 28};
}

void panel_bottom_left(gui_t *g, Rectangle r) {
    ui_claim_rect(r);
    ui_panel(r, "Explain");
    Rectangle body = {r.x + 1, r.y + EXPLAIN_HEADER_H, r.width - 2, r.height - EXPLAIN_HEADER_H - 1};
    panel_explain(g, body);
}

void panel_bottom_mid(gui_t *g, Rectangle r) {
    static const char *names[MTAB_COUNT] = {"CPU Gantt chart", "Process states", "Results table"};
    Rectangle body = tab_pane(r, 530, names, MTAB_COUNT, &g->mid_tab);

    switch (g->mid_tab) {
        case MTAB_GANTT:  panel_cpu_gantt(g, body); break;
        case MTAB_STATES: panel_states(g, body); break;
        default:          panel_proc_table(g, body); break;
    }
}

static int recent_fault_percent(const gui_t *g, int *references) {
    int refs = 0, faults = 0;
    for (int i = (int)g->events_len - 1; i >= 0 && refs < THRASH_WINDOW; i--) {
        event_type_t type = event_at(g, i)->type;
        if (type == EVENT_PAGE_ACCESS) {
            refs++;
        } else if (type == EVENT_PAGE_FAULT) {
            refs++;
            faults++;
        }
    }
    *references = refs;
    return refs > 0 ? faults * 100 / refs : 0;
}

void panel_metrics(gui_t *g, Rectangle r) {
    ui_claim_rect(r);
    ui_panel(r, "Metrics (completed processes)");

    const sim_t *s = g->sim;
    cursor_t c = {r.x + 12, r.y + 32, r.width - 24};
    sim_metrics_t m;
    sim_metrics_compute(s, &m);

    bool any_done = m.completed > 0;
    panel_kv(&c, "completed", "%d / %d", m.completed, m.processes);
    panel_kv(&c, "avg waiting", any_done ? "%.2f" : "-", m.avg_wait);
    panel_kv(&c, "avg turnaround", any_done ? "%.2f" : "-", m.avg_turnaround);
    panel_kv(&c, "avg response", any_done ? "%.2f" : "-", m.avg_response);
    panel_kv(&c, "max waiting", "%u", m.max_wait);
    panel_kv(&c, "CPU utilisation", "%.1f%%", m.cpu_util);
    panel_kv(&c, "throughput", "%.2f / 100 ticks", m.throughput);
    panel_kv(&c, "page faults", "%u  (%.1f%%)", m.page_faults, m.fault_rate);
    panel_kv(&c, "context switches", "%u", m.ctx_switches);

    int refs;
    int fault_percent = recent_fault_percent(g, &refs);
    bool thrashing = refs >= THRASH_MIN_REFS && fault_percent >= THRASH_PERCENT;
    if (thrashing) {
        DrawRectangleRounded((Rectangle){c.x, c.y + 2, c.w, 22}, 0.3f, 4, ColorAlpha(UI_BAD, 0.3f));
        ui_text(c.x + 8, c.y + 5, 14, UI_BAD, "THRASHING: %d%% of recent refs fault", fault_percent);
        c.y += 26;
    }
    ui_text(c.x, r.y + r.height - 20, 12, UI_TEXT_DIM, "trace hash %016" PRIx64, s->log_hash);
}

typedef enum { ACTION_NONE = -1, ACTION_EDIT, ACTION_DUPLICATE, ACTION_DELETE } menu_action_t;

typedef struct {
    const char   *label;
    menu_action_t action;
} menu_item_t;

static int build_menu(const gui_t *g, node_ref_t n, menu_item_t items[3]) {
    int count = 0;

    if (n.kind == NODE_PROC) {
        const pcb_t *p = &g->sim->procs[n.pid];
        bool editable = p->state == PROC_NEW && p->start_tick < 0;
        bool deletable = p->state == PROC_NEW || p->state == PROC_TERMINATED;

        if (editable) items[count++] = (menu_item_t){"Edit...", ACTION_EDIT};
        if (g->mode == MODE_EDIT) items[count++] = (menu_item_t){"Duplicate", ACTION_DUPLICATE};
        if (deletable) items[count++] = (menu_item_t){"Delete", ACTION_DELETE};
    } else if (g->mode == MODE_EDIT) {
        items[count++] = (menu_item_t){"Delete", ACTION_DELETE};
    } else {
        items[count++] = (menu_item_t){"(locked while running)", ACTION_NONE};
    }
    return count;
}

static void run_menu_action(gui_t *g, node_ref_t n, menu_action_t action) {
    switch (action) {
        case ACTION_EDIT:      builder_open_edit(g, n.pid); break;
        case ACTION_DUPLICATE: gui_duplicate_process(g, n.pid); break;
        case ACTION_DELETE:    gui_delete_node(g, n); break;
        case ACTION_NONE:      break;
    }
}

void panel_context_menu(gui_t *g) {
    if (!g->menu_open) return;

    node_ref_t n = g->menu_node;
    if (n.kind == NODE_PROC && !proc_live(g->sim, n.pid)) {
        g->menu_open = false;
        return;
    }

    menu_item_t items[3];
    int count = build_menu(g, n, items);

    ui_push_layer(1);
    Rectangle menu = {g->menu_pos.x, g->menu_pos.y, 190, MENU_ITEM_H * count + 8};
    ui_claim_rect(menu);
    DrawRectangleRec((Rectangle){menu.x + 3, menu.y + 4, menu.width, menu.height}, (Color){0, 0, 0, 100});
    DrawRectangleRec(menu, UI_PANEL_HI);
    DrawRectangleLinesEx(menu, 1, UI_BORDER);

    for (int i = 0; i < count; i++) {
        Rectangle item = {menu.x + 4, menu.y + 4 + i * MENU_ITEM_H, menu.width - 8, 26};
        bool enabled = items[i].action != ACTION_NONE;
        if (ui_button_ex(600 + i, item, items[i].label, enabled, false)) {
            g->menu_open = false;
            run_menu_action(g, n, items[i].action);
        }
    }
    ui_pop_layer();

    bool clicked = IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
    if (clicked && !CheckCollisionPointRec(GetMousePosition(), menu)) g->menu_open = false;
}

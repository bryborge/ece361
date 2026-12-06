/**
 * @file  main.c
 * @brief The garage door opener entrypoint.
 */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iom361_r4.h"

#include "aux.h"
#include "fsm.h"
#include "report.h"
#include "sensor.h"
#include "store.h"

/* The number of history entries printed on an obstruction. */
#define OBSTRUCTION_HISTORY 3

/* The number of readings the report averages over. */
#define REPORT_WINDOW 20

/* History kinds, as printed. */
static const char *const history_kind_names[] = {
    [H_PRESS]       = "PRESS",
    [H_REFUSAL]     = "REFUSAL",
    [H_OBSTRUCTION] = "OBSTRUCTION",
};

/* A change to the world. From its tick on, the values hold until the next. */
typedef struct {
    int tick;
    float temp_c;
    float rh_pct;
    uint32_t switches;
} change_t;

/* Helper Declarations ----------------------------------------------------- */

static int replay(
    FILE *scenario, uint32_t *base, store_t *store, history_t *history,
    bool trace
);

/* Main -------------------------------------------------------------------- */

int main(int argc, char *argv[]) {
    /* Validate args */
    const bool report_mode = argc == 3 && strcmp(argv[2], "--report") == 0;
    if (argc != 2 && !report_mode) {
        fprintf(stderr, "usage: %s SCENARIO [--report]\n", argv[0]);
        return 1;
    }

    /* Initialize */
    int rc;
    uint32_t *base = iom361_initialize(2, 2, &rc);
    if (base == NULL) {
        fprintf(stderr, "iom361_initialize failed: %d\n", rc);
        return 1;
    }
    iom361_set_display(false);

    /* Get scenario */
    FILE *scenario = fopen(argv[1], "r");
    if (scenario == NULL) {
        fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
        return 1;
    }

    /* Create history (stack) */
    history_t *history = history_create();
    if (history == NULL) {
        fprintf(stderr, "creating the history failed: out of memory\n");
        fclose(scenario);
        return 1;
    }

    /* Create store (binary search tree) */
    store_t *store = store_create();
    if (store == NULL) {
        fprintf(stderr, "creating the store failed: out of memory\n");
        history_destroy(history);
        fclose(scenario);
        return 1;
    }

    /* Everything's ready. Replay scenario! */
    rc = replay(scenario, base, store, history, !report_mode);

    if (rc == 0 && report_mode) {
        if (report_print(store, REPORT_WINDOW, stdout) != 0) {
            fprintf(stderr, "printing the report failed\n");
            rc = 1;
        }
    }

    /* Clean up */
    store_destroy(store);
    history_destroy(history);
    fclose(scenario);

    return rc;
}

/* Helper Functions -------------------------------------------------------- */

/**
 * Check whether a string holds only whitespace. An empty string counts as
 * blank.
 *
 * @param text The string to check.
 *
 * @return true if text is empty or all whitespace.
 */
static bool is_blank(const char *text) {
    while (isspace((unsigned char)*text)) text++;
    return *text == '\0';
}

/**
 * Read the next line of a scenario that has content. Comments are skipped.
 * Blank lines are skipped.
 *
 * @param scenario The scenario file to read from.
 * @param line     Where the line is stored, without its comment or newline.
 *                 Holds no line unless 1 is returned.
 *
 * @return 1 if a line was read, 0 at the end of the file, or -1 after
 *         reporting an error.
 */
static int scenario_read_line(FILE *scenario, char line[256]) {
    while (fgets(line, 256, scenario) != NULL) {
        /* Cut the line at its comment or newline, whichever comes first */
        line[strcspn(line, "#\n")] = '\0';

        /* Stop at the first line with content */
        if (!is_blank(line)) return 1;
    }

    if (ferror(scenario)) {
        fprintf(stderr, "reading the scenario failed\n");
        return -1;
    }

    return 0;
}

/**
 * Read the start line of a scenario: the word "start" and a Unix timestamp.
 *
 * @return true on success, or false after reporting an error.
 */
static bool scenario_read_start(FILE *scenario, time_t *start) {
    char line[256];
    const int rc = scenario_read_line(scenario, line);
    if (rc == -1) return false;

    long long seconds;
    if (rc == 0 || sscanf(line, " start %lld", &seconds) != 1) {
        fprintf(stderr, "expected \"start\" and a timestamp first\n");
        return false;
    }

    *start = (time_t)seconds;
    return true;
}

/**
 * Read the next change of a scenario: a tick, a temperature, a humidity, and
 * the switch register in hexadecimal.
 *
 * @return 1 if a change was read, 0 at the end of the file, or -1 after
 *         reporting an error.
 */
static int scenario_read_change(FILE *scenario, change_t *change) {
    char line[256];
    const int rc = scenario_read_line(scenario, line);
    if (rc != 1) return rc;

    if (sscanf(line, "%d %f %f %" SCNx32, &change->tick, &change->temp_c,
               &change->rh_pct, &change->switches) != 4) {
        fprintf(stderr, "bad scenario line: \"%s\"\n", line);
        return -1;
    }

    return 1;
}

/**
 * Replay a scenario from its start line to the tick of its last change. Each
 * change is applied to the simulated sensor and switches on its tick, and the
 * device runs once per tick: read the inputs, run the state machine, write the
 * outputs, store a record, record what happened in the history, and, with
 * trace true, print a trace line.
 *
 * @param scenario The scenario file to replay, opened and not yet read.
 * @param base     The base address of the iom361 register block.
 * @param store    The store that each tick's record is inserted into.
 * @param history  The history that each tick's events are pushed onto.
 * @param trace    Whether to print a trace line for each tick. When false,
 *                 only errors are printed.
 *
 * @return 0 on success, or 1 after reporting an error.
 */
static int replay(
    FILE *scenario, uint32_t *base, store_t *store, history_t *history,
    bool trace
) {
    time_t start;

    /* Couldn't read scenario */
    if (!scenario_read_start(scenario, &start)) return 1;

    change_t change;

    /* Read the next change ahead */
    int change_rc = scenario_read_change(scenario, &change);

    fsm_t fsm = fsm_init();

    /* Play the world */
    for (int tick = 0; change_rc == 1; tick++) {
        /**
         * 1. Apply every change that is due by this tick.
         *      (TEMP_REG and HUMID_REG are the raw count)
         */
        while (change_rc == 1 && change.tick <= tick) {
            _iom361_set_sensor1(change.temp_c, change.rh_pct);
            _iom361_set_switches(change.switches);

            /* Read the next change ahead */
            change_rc = scenario_read_change(scenario, &change);
        }
        if (change_rc == -1) return 1;

        /**
         * 2. Set the current timestamp.
         */
        const time_t now = start + tick;

        /**
         * 3. Read the inputs.
         */
        reading_t reading;
        int rc = sensor_read(base, now, &reading);
        if (rc != 0) {
            fprintf(stderr, "sensor_read failed: %d\n", rc);
            return 1;
        }

        /**
         * 4. Read switches and build FSM inputs.
         */
        const uint32_t switches = iom361_readReg(base, SWITCHES_REG, &rc);
        if (rc != 0) {
            fprintf(stderr, "reading the switches failed: %d\n", rc);
            return 1;
        }
        const fsm_inputs_t inputs = {
            .remote_on       = (switches & (1u << 0)) != 0,
            .barrier_blocked = (switches & (1u << 1)) != 0,
            .temp_c          = reading.temp_c,
        };

        /**
         * 5. Run the FSM for one tick.
         */
        fsm_report_t report;
        fsm_tick(&fsm, &inputs, &report);

        /**
         * 6. Write outputs to the device.
         */
        const fsm_outputs_t outputs = fsm_outputs(fsm.state);
        const uint32_t leds = (outputs.motor_up ? (1u << 0) : 0u)
                            | (outputs.motor_down ? (1u << 1) : 0u);

        iom361_writeReg(base, LEDS_REG, leds, &rc);
        if (rc != 0) {
            fprintf(stderr, "writing the LEDs failed: %d\n", rc);
            return 1;
        }
        iom361_writeReg(base, RGB_LED_REG,
            build_rgb_reg(1, outputs.red, outputs.green, outputs.blue), &rc);
        if (rc != 0) {
            fprintf(stderr, "writing the RGB LED failed: %d\n", rc);
            return 1;
        }

        /**
         * 7. Pack the status word.
         */
        const uint32_t status = fsm_status_pack((fsm_status_t) {
            .state               = fsm.state,
            .motor_up            = outputs.motor_up,
            .motor_down          = outputs.motor_down,
            .freeze_guard_active = report.freeze_guard_active,
        });

        /**
         * 8. Build the record and insert it into store (BST).
         */
        const record_t record = {
            .reading = reading,
            .state   = fsm.state,
            .status  = status,
        };
        if (store_insert(store, &record) != 0) {
            fprintf(stderr, "storing the record failed: out of memory\n");
            return 1;
        }

        /**
         * 9. Push the event onto history (Stack).
         *      a) obstruction detected?
         *      b) remote pressed?
         *      c) press refused?
         */
        if (report.obstruction_detected) {
            const history_entry_t entry = {
                .kind = H_OBSTRUCTION,
                .tick = tick,
            };
            if (history_push(history, entry) != 0) {
                fprintf(stderr,
                    "recording the obstruction failed: out of memory\n");
                return 1;
            }
        }

        if (report.remote_pressed) {
            const history_entry_t entry = {
                .kind = H_PRESS,
                .tick = tick,
            };
            if (history_push(history, entry) != 0) {
                fprintf(stderr, "recording the press failed: out of memory\n");
                return 1;
            }
        }

        if (report.press_refused) {
            const history_entry_t entry = {
                .kind = H_REFUSAL,
                .tick = tick,
            };
            if (history_push(history, entry) != 0) {
                fprintf(stderr,
                    "recording the refusal failed: out of memory\n");
                return 1;
            }
        }

        if (!trace) continue;

        /**
         * 10. Print the trace line.
         */
        char timestamp[20];
        rc = sensor_format_timestamp(reading.timestamp, timestamp);
        if (rc != 0) {
            fprintf(stderr, "formatting the timestamp failed: %d\n", rc);
            return 1;
        }

        printf("%s state=%s temp=%.1f rh=%.1f leds=0x%" PRIX32
            " status=0x%08" PRIX32 "\n",
            timestamp, fsm_state_name(fsm.state), reading.temp_c,
            reading.rh_pct, leds, status);

        /*
         * On an obstruction, print the most recent entries, top first.
         * Popping is the only way to see below the top, so they are pushed
         * back afterwards in reverse order, leaving the history as it was.
         */
        if (report.obstruction_detected) {
            history_entry_t last[OBSTRUCTION_HISTORY];
            size_t popped = 0;

            while (popped < OBSTRUCTION_HISTORY
                   && history_pop(history, &last[popped]) == 0) {
                popped++;
            }

            for (size_t i = 0; i < popped; i++) {
                printf("  history tick=%d event=%s\n",
                    last[i].tick, history_kind_names[last[i].kind]);
            }

            while (popped > 0) {
                popped--;
                if (history_push(history, last[popped]) != 0) {
                    fprintf(stderr,
                        "restoring the history failed: out of memory\n");
                    return 1;
                }
            }
        }
    }

    return change_rc == 0 ? 0 : 1;
}


/**
 * @file  test_report.c
 * @brief Tests for report.c. Prints PASS or FAIL for each check. test_main.c
 * runs them and prints the summary.
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "report.h"
#include "store.h"

static const size_t window = 3;
static const time_t start_time = 1791273600;  /* 2026-10-06 08:00:00 UTC */
static const float temps[] = { 15.6f, 15.0f, 15.3f, 15.9f };

/* Helper Declarations ----------------------------------------------------- */

static int report_into(const store_t *store, char *text, size_t size);

static store_t *store_with(size_t count);

/* Tests ------------------------------------------------------------------- */

/* report_print tests */

static void check_report_fewer_than_window_prints_nothing(void) {
    store_t *store = store_with(2);
    char text[256];

    CHECK(report_into(store, text, sizeof text) == 0);
    CHECK(strcmp(text, "") == 0);
    store_destroy(store);
}

static void check_report_exactly_window_prints_one_line(void) {
    store_t *store = store_with(3);
    char text[256];

    /* (15.6 + 15.0 + 15.3) / 3 = 15.3 */
    CHECK(report_into(store, text, sizeof text) == 0);
    CHECK(strcmp(text, "2026-10-06 08:00:02 avg=15.3\n") == 0);
    store_destroy(store);
}

static void check_report_window_slides_by_one(void) {
    store_t *store = store_with(4);
    char text[256];

    /* (15.6 + 15.0 + 15.3) / 3 = 15.3, then (15.0 + 15.3 + 15.9) / 3 = 15.4 */
    CHECK(report_into(store, text, sizeof text) == 0);
    CHECK(strcmp(text,
                 "2026-10-06 08:00:02 avg=15.3\n"
                 "2026-10-06 08:00:03 avg=15.4\n") == 0);
    store_destroy(store);
}

void run_report_tests(void) {
    check_report_fewer_than_window_prints_nothing();
    check_report_exactly_window_prints_one_line();
    check_report_window_slides_by_one();
}

/* Helper Functions -------------------------------------------------------- */

/**
 * Runs the report over store with the test window, into a temporary file, and
 * reads what it printed back into text as a string. Asserts that the
 * temporary file works and that everything printed fits in text.
 *
 * @param store The store to report on.
 * @param text  Where the printed text is stored, NUL-terminated.
 * @param size  The size of text in bytes, terminator included.
 *
 * @return What report_print returned.
 */
static int report_into(const store_t *store, char *text, size_t size) {
    FILE *out = tmpfile();
    assert(out != NULL);

    const int rc = report_print(store, window, out);
    rewind(out);
    const size_t length = fread(text, 1, size - 1, out);
    const int next = fgetc(out);

    assert(!ferror(out));
    assert(next == EOF);
    text[length] = '\0';

    fclose(out);
    return rc;
}

/**
 * Creates a store holding the first count records.
 *
 * @param count The number of records to insert. At most the length of temps.
 *
 * @return The store, for the check to destroy.
 */
static store_t *store_with(size_t count) {
    assert(count <= sizeof temps / sizeof temps[0]);

    store_t *store = store_create();
    assert(store != NULL);

    for (size_t i = 0; i < count; i++) {
        const record_t record = {
            .reading = {
                .timestamp = start_time + (time_t)i,
                .temp_c = temps[i],
            },
        };
        const int rc = store_insert(store, &record);
        assert(rc == 0);
    }
    return store;
}

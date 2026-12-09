#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "store.h"
#include "unity.h"

static char dir[32];

// a fresh empty folder for each test, and the store opened on it.
void setUp(void) {
    strcpy(dir, "/tmp/storetestXXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
}

void tearDown(void) {
    DIR *d = opendir(dir);
    struct dirent *entry;
    char path[sizeof(dir) + 1 + 256]; // folder + "/" + any file name
    while (d != NULL && (entry = readdir(d)) != NULL) {
        if (entry->d_name[0] != '.') {
            snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
            remove(path);
        }
    }
    if (d != NULL) {
        closedir(d);
    }
    rmdir(dir);
}

static void push_seqs(uint32_t first, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        reading_t r = {0};
        r.seq = first + i;
        r.temp_c = 4.5f;
        TEST_ASSERT_EQUAL_INT(0, store_push(&r));
    }
}

// peeks n and checks they are seq first, first+1, ...
static void expect_seqs(uint32_t first, int n) {
    reading_t out[TELEMETRY_MAX_BATCH];
    TEST_ASSERT_EQUAL_INT(n, store_peek(out, n));
    for (int i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_UINT32(first + i, out[i].seq);
    }
}

static int count_segment_files() {
    DIR *d = opendir(dir);
    struct dirent *entry;
    int files = 0;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == 'q') {
            files++;
        }
    }
    closedir(d);
    return files;
}

static void test_empty(void) {
    reading_t out[TELEMETRY_MAX_BATCH];
    TEST_ASSERT_EQUAL_UINT32(0, store_count());
    TEST_ASSERT_EQUAL_INT(0, store_peek(out, TELEMETRY_MAX_BATCH));
    TEST_ASSERT_EQUAL_INT(0, store_pop(5)); // popping nothing is fine
}

static void test_fifo_across_segments(void) {
    push_seqs(0, 120); // 3 segments
    TEST_ASSERT_EQUAL_UINT32(120, store_count());

    expect_seqs(0, 20);
    TEST_ASSERT_EQUAL_INT(0, store_pop(20));
    TEST_ASSERT_EQUAL_UINT32(100, store_count());

    // crosses the first segment boundary at 50.
    TEST_ASSERT_EQUAL_INT(0, store_pop(20));
    expect_seqs(40, 20);
    TEST_ASSERT_EQUAL_INT(0, store_pop(20));
    expect_seqs(60, 20);
}

static void test_sent_segments_are_deleted(void) {
    push_seqs(0, 120);
    TEST_ASSERT_EQUAL_INT(3, count_segment_files());

    TEST_ASSERT_EQUAL_INT(0, store_pop(50));
    TEST_ASSERT_EQUAL_INT(2, count_segment_files());

    TEST_ASSERT_EQUAL_INT(0, store_pop(70));
    TEST_ASSERT_EQUAL_UINT32(0, store_count());
}

static void test_survives_reboot(void) {
    push_seqs(0, 75);
    TEST_ASSERT_EQUAL_INT(0, store_pop(30));

    // reboot: everything comes back from flash.
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(45, store_count());
    expect_seqs(30, 20);

    // new readings queue behind the old ones.
    push_seqs(1000, 10);
    TEST_ASSERT_EQUAL_UINT32(55, store_count());
    TEST_ASSERT_EQUAL_INT(0, store_pop(45));
    expect_seqs(1000, 10);

    // and again.
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(10, store_count());
    expect_seqs(1000, 10);
}

static void test_full_drops_oldest(void) {
    push_seqs(0, STORE_CAPACITY + 5);
    TEST_ASSERT_EQUAL_UINT32(STORE_CAPACITY, store_count());
    TEST_ASSERT_EQUAL_UINT32(5, store_dropped());
    expect_seqs(5, 20);

    // dropped counts since boot only.
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(0, store_dropped());
    TEST_ASSERT_EQUAL_UINT32(STORE_CAPACITY, store_count());
}

static void test_half_written_record_is_ignored(void) {
    push_seqs(0, 10);

    // a crash in the middle of an append leaves a partial record at the end of the file.
    char path[96];
    snprintf(path, sizeof(path), "%s/q00000000.bin", dir);
    FILE *f = fopen(path, "ab");
    fwrite("partial", 1, 7, f);
    fclose(f);

    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(10, store_count());

    // new readings go to a new segment, so they line up.
    push_seqs(10, 10);
    TEST_ASSERT_EQUAL_INT(0, store_pop(10));
    expect_seqs(10, 10);
}

static void test_corrupt_record_is_skipped(void) {
    push_seqs(0, 5);

    // damage the 3rd record.
    char path[96];
    snprintf(path, sizeof(path), "%s/q00000000.bin", dir);
    FILE *f = fopen(path, "r+b");
    long record_size = 0;
    fseek(f, 0, SEEK_END);
    record_size = ftell(f) / 5;
    fseek(f, 2 * record_size + 8, SEEK_SET);
    fputc(0xAA, f);
    fclose(f);

    // peek stops before it.
    expect_seqs(0, 2);
    TEST_ASSERT_EQUAL_INT(0, store_pop(2));

    // now it's the oldest: dropped, and the next good one comes back.
    reading_t out[TELEMETRY_MAX_BATCH];
    TEST_ASSERT_EQUAL_INT(2, store_peek(out, TELEMETRY_MAX_BATCH));
    TEST_ASSERT_EQUAL_UINT32(3, out[0].seq);
    TEST_ASSERT_EQUAL_UINT32(1, store_dropped());
    TEST_ASSERT_EQUAL_UINT32(2, store_count());
}

static void test_missing_pos_resends_rather_than_loses(void) {
    push_seqs(0, 30);
    TEST_ASSERT_EQUAL_INT(0, store_pop(10));

    char path[96];
    snprintf(path, sizeof(path), "%s/pos", dir);
    remove(path);

    // without a saved position, start from the oldest segment: sent readings go again (the
    // backend marks them duplicate) instead of unsent ones being lost.
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(30, store_count());
    expect_seqs(0, 5);
}

static void test_clear(void) {
    push_seqs(0, 60);
    TEST_ASSERT_EQUAL_INT(0, store_clear());
    TEST_ASSERT_EQUAL_UINT32(0, store_count());
    TEST_ASSERT_EQUAL_INT(0, count_segment_files());

    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    TEST_ASSERT_EQUAL_UINT32(0, store_count());

    push_seqs(500, 3);
    expect_seqs(500, 3);
    TEST_ASSERT_EQUAL_INT(0, store_init(dir));
    expect_seqs(500, 3);
}

static void test_pop_more_than_queued(void) {
    push_seqs(0, 3);
    TEST_ASSERT_EQUAL_INT(0, store_pop(10));
    TEST_ASSERT_EQUAL_UINT32(0, store_count());
    push_seqs(3, 2);
    expect_seqs(3, 2);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_empty);
    RUN_TEST(test_fifo_across_segments);
    RUN_TEST(test_sent_segments_are_deleted);
    RUN_TEST(test_survives_reboot);
    RUN_TEST(test_full_drops_oldest);
    RUN_TEST(test_half_written_record_is_ignored);
    RUN_TEST(test_corrupt_record_is_skipped);
    RUN_TEST(test_missing_pos_resends_rather_than_loses);
    RUN_TEST(test_clear);
    RUN_TEST(test_pop_more_than_queued);
    return UNITY_END();
}

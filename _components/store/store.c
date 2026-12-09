#include "store.h"

#include <dirent.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#endif

#define STORE_RECORD_MAGIC 0x31515454 // "TTQ1". change it when reading_t changes
#define STORE_POS_MAGIC 0x31534f50    // "POS1"
#define STORE_PATH_MAX 64             // base path + "/q00000000.bin"

typedef struct {
    uint32_t magic;
    reading_t reading;
    uint32_t crc; // over magic + reading
} store_record_t;

typedef struct {
    uint32_t magic;
    uint32_t segment;
    uint32_t index;
    uint32_t crc; // over magic + segment + index
} store_pos_t;

static char base_path[STORE_BASE_PATH_MAX + 1];
static uint32_t head_segment = 0; // segment holding the oldest queued reading
static uint32_t head_index = 0;   // its record number in that segment
static uint32_t tail_segment = 0; // segment new readings are appended to
static uint32_t tail_records = 0; // records already in the tail segment
static uint32_t queued = 0;
static uint32_t dropped = 0;

#ifdef ESP_PLATFORM
// sensor_task pushes while uplink_task peeks and pops.
static SemaphoreHandle_t store_mutex = NULL;

static void lock() {
    xSemaphoreTake(store_mutex, portMAX_DELAY);
}

static void unlock() {
    xSemaphoreGive(store_mutex);
}
#else
static void lock() {}
static void unlock() {}
#endif

static uint32_t crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
        }
    }
    return ~crc;
}

static void segment_path(uint32_t segment, char *path, size_t len) {
    snprintf(path, len, "%s/q%08" PRIu32 ".bin", base_path, segment);
}

// whole records in a segment file. 0 if it doesn't exist.
static uint32_t segment_records(uint32_t segment) {
    char path[STORE_PATH_MAX];
    struct stat st;

    segment_path(segment, path, sizeof(path));
    if (stat(path, &st) != 0) {
        return 0;
    }

    return st.st_size / sizeof(store_record_t);
}

static void delete_segment(uint32_t segment) {
    char path[STORE_PATH_MAX];
    segment_path(segment, path, sizeof(path));
    remove(path);
}

// true for a segment file name (q00000007.bin), and its number.
static bool parse_segment_name(const char *name, uint32_t *segment) {
    if (strlen(name) != 13 || name[0] != 'q' || strcmp(name + 9, ".bin") != 0) {
        return false;
    }
    return sscanf(name + 1, "%8" SCNu32, segment) == 1;
}

// records in a segment, using the in-memory count for the one being appended to.
static uint32_t records_in(uint32_t segment) {
    if (segment == tail_segment) {
        return tail_records;
    }
    return segment_records(segment);
}

// writes the head position to "pos" via a temp file and rename, so a crash leaves either
// the old or the new position, never half of one.
static int save_pos() {
    char path[STORE_PATH_MAX];
    char tmp_path[STORE_PATH_MAX];
    store_pos_t pos = {0};

    pos.magic = STORE_POS_MAGIC;
    pos.segment = head_segment;
    pos.index = head_index;
    pos.crc = crc32((const uint8_t *) &pos, offsetof(store_pos_t, crc));

    snprintf(path, sizeof(path), "%s/pos", base_path);
    snprintf(tmp_path, sizeof(tmp_path), "%s/pos.tmp", base_path);

    FILE *f = fopen(tmp_path, "wb");
    if (f == NULL) {
        return -1;
    }
    size_t written = fwrite(&pos, sizeof(pos), 1, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);

    if (written != 1 || rename(tmp_path, path) != 0) {
        return -1;
    }

    return 0;
}

static bool load_pos(store_pos_t *pos) {
    char path[STORE_PATH_MAX];
    snprintf(path, sizeof(path), "%s/pos", base_path);

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    size_t read = fread(pos, sizeof(*pos), 1, f);
    fclose(f);

    return read == 1 && pos->magic == STORE_POS_MAGIC
        && pos->crc == crc32((const uint8_t *) pos, offsetof(store_pos_t, crc));
}

// moves the head forward n readings, deleting segments that are fully sent. saves the position.
static int advance_head(uint32_t n) {
    while (n > 0 && queued > 0) {
        uint32_t records = records_in(head_segment);

        if (head_index >= records) {
            if (head_segment == tail_segment) {
                break;
            }
            delete_segment(head_segment);
            head_segment++;
            head_index = 0;
            continue;
        }

        uint32_t step = records - head_index;
        if (step > n) {
            step = n;
        }
        if (step > queued) {
            step = queued;
        }

        head_index += step;
        n -= step;
        queued -= step;
    }

    // a segment that is fully sent and no longer appended to can go now.
    while (head_segment < tail_segment && head_index >= records_in(head_segment)) {
        delete_segment(head_segment);
        head_segment++;
        head_index = 0;
    }

    return save_pos();
}

// finds the queued segments and the saved head position. called with the lock held.
static int scan() {
    DIR *dir = opendir(base_path);
    if (dir == NULL) {
        return -1;
    }

    bool found = false;
    uint32_t first = 0;
    uint32_t last = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        uint32_t segment = 0;
        if (!parse_segment_name(entry->d_name, &segment)) {
            continue;
        }

        if (!found || segment < first) {
            first = segment;
        }
        if (!found || segment > last) {
            last = segment;
        }
        found = true;
    }
    closedir(dir);

    dropped = 0;
    queued = 0;

    store_pos_t pos;
    bool has_pos = load_pos(&pos);

    if (!found) {
        // nothing queued. keep numbering above the saved position, so it can never point
        // into segments written from now on.
        head_segment = has_pos ? pos.segment + 1 : 0;
        head_index = 0;
        tail_segment = head_segment;
        tail_records = 0;
        save_pos();
        return 0;
    }

    // after every boot, appends go to a fresh segment. a record cut short by a crash is then
    // only ever at the end of a segment that is no longer written to.
    tail_segment = last + 1;
    tail_records = 0;

    head_segment = first;
    head_index = 0;

    if (has_pos && pos.segment >= first) {
        head_segment = pos.segment;
        head_index = pos.index;
    }
    // the fresh tail segment is empty, so a head at or past it means nothing is queued.
    if (head_segment >= tail_segment) {
        head_segment = tail_segment;
        head_index = 0;
    }

    // segments before the head were sent but not deleted before the reboot.
    for (uint32_t segment = first; segment < head_segment; segment++) {
        delete_segment(segment);
    }

    for (uint32_t segment = head_segment; segment <= last; segment++) {
        uint32_t records = segment_records(segment);
        if (segment == head_segment) {
            records = records > head_index ? records - head_index : 0;
        }
        queued += records;
    }

    save_pos();
    return 0;
}

int store_init(const char *path) {
#ifdef ESP_PLATFORM
    if (store_mutex == NULL) {
        store_mutex = xSemaphoreCreateMutex();
    }
#endif

    if (strlen(path) > STORE_BASE_PATH_MAX) {
        return -1;
    }
    strcpy(base_path, path);

    lock();
    int result = scan();
    unlock();

    return result;
}

int store_push(const reading_t *reading) {
    char path[STORE_PATH_MAX];
    store_record_t record;

    lock();

    if (queued >= STORE_CAPACITY) {
        // full: drop the oldest reading to make room (handoff 5.5).
        advance_head(1);
        dropped++;
    }

    if (tail_records >= STORE_SEGMENT_RECORDS) {
        tail_segment++;
        tail_records = 0;
    }

    memset(&record, 0, sizeof(record));
    record.magic = STORE_RECORD_MAGIC;
    record.reading = *reading;
    record.crc = crc32((const uint8_t *) &record, offsetof(store_record_t, crc));

    segment_path(tail_segment, path, sizeof(path));
    FILE *f = fopen(path, "ab");
    if (f == NULL) {
        unlock();
        return -1;
    }
    size_t written = fwrite(&record, sizeof(record), 1, f);
    int flushed = fflush(f);
    int synced = fsync(fileno(f));
    fclose(f);

    if (written != 1 || flushed != 0 || synced != 0) {
        // the segment may now end in a partial record. append to a new one from here.
        tail_segment++;
        tail_records = 0;
        unlock();
        return -1;
    }

    tail_records++;
    queued++;

    unlock();
    return 0;
}

// reads the record at (segment, index). returns 1 if valid, 0 if corrupt, -1 on a read error.
static int read_record(FILE *f, reading_t *out) {
    store_record_t record;
    if (fread(&record, sizeof(record), 1, f) != 1) {
        return -1;
    }

    if (record.magic != STORE_RECORD_MAGIC
        || record.crc != crc32((const uint8_t *) &record, offsetof(store_record_t, crc))) {
        return 0;
    }

    *out = record.reading;
    return 1;
}

int store_peek(reading_t *out, int max) {
    char path[STORE_PATH_MAX];
    int copied = 0;

    lock();

    uint32_t segment = head_segment;
    uint32_t index = head_index;

    while (copied < max && segment <= tail_segment) {
        uint32_t records = records_in(segment);
        if (index >= records) {
            segment++;
            index = 0;
            continue;
        }

        segment_path(segment, path, sizeof(path));
        FILE *f = fopen(path, "rb");
        if (f == NULL || fseek(f, (long) (index * sizeof(store_record_t)), SEEK_SET) != 0) {
            if (f != NULL) {
                fclose(f);
            }
            unlock();
            return -1;
        }

        while (copied < max && index < records) {
            int result = read_record(f, &out[copied]);
            if (result < 0) {
                fclose(f);
                unlock();
                return -1;
            }

            if (result == 0) {
                // corrupt record (e.g. flash damage). if it's the oldest, drop it and carry on;
                // otherwise stop here, and it becomes the oldest once the ones before it are sent.
                if (copied == 0) {
                    advance_head(1);
                    dropped++;
                    index++;
                    continue;
                }
                fclose(f);
                unlock();
                return copied;
            }

            copied++;
            index++;
        }

        fclose(f);
    }

    unlock();
    return copied;
}

int store_pop(int n) {
    if (n <= 0) {
        return 0;
    }

    lock();
    int result = advance_head((uint32_t) n);
    unlock();

    return result;
}

int store_clear() {
    lock();

    DIR *dir = opendir(base_path);
    if (dir != NULL) {
        struct dirent *entry;
        uint32_t segment = 0;
        while ((entry = readdir(dir)) != NULL) {
            if (parse_segment_name(entry->d_name, &segment)) {
                delete_segment(segment);
            }
        }
        closedir(dir);
    }

    // keep numbering upwards so an old pos file can never point into new segments.
    tail_segment++;
    tail_records = 0;
    head_segment = tail_segment;
    head_index = 0;
    queued = 0;

    int result = save_pos();
    unlock();

    return result;
}

uint32_t store_count() {
    lock();
    uint32_t count = queued;
    unlock();
    return count;
}

uint32_t store_dropped() {
    lock();
    uint32_t count = dropped;
    unlock();
    return count;
}

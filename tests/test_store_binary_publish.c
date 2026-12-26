/* SPDX-License-Identifier: GPL-2.0-only */
#include "store_binary_io.h"
#include "fixture_store_binary.h"
#include "fs.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void test_store_binary_publish(void);

enum fault {
    FAULT_NONE, FAULT_CREATE, FAULT_PARTIAL, FAULT_WRITTEN, FAULT_FILE_SYNC,
    FAULT_FILE_SYNCED, FAULT_RENAME, FAULT_RENAMED, FAULT_DIR_SYNC,
    FAULT_DIR_SYNCED, FAULT_UNSUPPORTED, FAULT_RECEIPT_PARTIAL, FAULT_RECEIPT_SYNC
};
enum gate { GATE_NONE, GATE_FILE_SYNC, GATE_RENAME, GATE_DIR_SYNC, GATE_RECEIPT_SYNC };

struct probe {
    int journal;
    pthread_t caller;
    pthread_t owner;
    bool owner_seen;
    enum fault fault;
    unsigned int failures;
    size_t fail_write;
    enum gate gate;
    bool terminate_at_gate;
    int notice;
    atomic_bool entered;
    atomic_bool released;
    bool priority;
    atomic_bool first_entered;
    atomic_bool first_released;
    atomic_bool second_entered;
    atomic_bool second_released;
    atomic_bool journal_synced;
    size_t writes;
    size_t largest_write;
    size_t creates;
    size_t file_syncs;
    size_t renames;
    size_t dir_syncs;
};

struct fixture {
    char *path;
    int directory;
    int journal;
    struct snag_binary_identity identity;
    struct snag_binary_anchor before;
    struct snag_buf slots[2];
    uint64_t sequences[2];
};

static void
wait_flag(atomic_bool *flag)
{
    for (unsigned int i = 0u; i < 10000u && !atomic_load(flag); ++i) {
        assert(!snag_sleep_ms(1u));
    }
    assert(atomic_load(flag));
}

static void
check_owner(struct probe *probe)
{
    assert(!pthread_equal(probe->caller, pthread_self()));
    if (probe->owner_seen) {
        assert(pthread_equal(probe->owner, pthread_self()));
    } else {
        probe->owner = pthread_self();
        probe->owner_seen = true;
    }
}

static bool
fail(struct probe *probe, enum fault fault)
{
    if (probe->fault != fault || !probe->failures) return false;
    --probe->failures;
    return true;
}

static void
pause_stage(struct probe *probe, enum gate gate)
{
    if (probe->gate != gate) return;
    if (probe->terminate_at_gate) assert(write(probe->notice, "x", 1u) == 1);
    atomic_store(&probe->entered, true);
    wait_flag(&probe->released);
}

static int
probe_create(void *opaque, int directory, const char *name)
{
    struct probe *probe = opaque;
    check_owner(probe);
    ++probe->creates;
    if (fail(probe, FAULT_CREATE)) return snag_errno(ENOSPC);
    return snag_create_private_at(directory, name, true);
}

static int
probe_write(void *opaque, int fd, const void *bytes, size_t size)
{
    struct probe *probe = opaque;
    check_owner(probe);
    if (fd == probe->journal) {
        if (fail(probe, FAULT_RECEIPT_PARTIAL)) {
            assert(!snag_write_full(fd, bytes, size / 2u));
            return snag_errno(ENOSPC);
        }
        return snag_write_full(fd, bytes, size);
    }
    ++probe->writes;
    if (size > probe->largest_write) probe->largest_write = size;
    if (probe->priority && probe->writes == 1u) {
        atomic_store(&probe->first_entered, true);
        wait_flag(&probe->first_released);
    }
    if (probe->priority && probe->writes == 2u) {
        assert(atomic_load(&probe->journal_synced));
        atomic_store(&probe->second_entered, true);
        wait_flag(&probe->second_released);
    }
    if ((!probe->fail_write || probe->writes == probe->fail_write) && fail(probe, FAULT_PARTIAL)) {
        assert(!snag_write_full(fd, bytes, size / 2u));
        return snag_errno(EIO);
    }
    int rc = snag_write_full(fd, bytes, size);
    if (!rc && fail(probe, FAULT_WRITTEN)) return snag_errno(EIO);
    return rc;
}

static int
probe_sync(void *opaque, int fd)
{
    struct probe *probe = opaque;
    check_owner(probe);
    if (fd == probe->journal) {
        pause_stage(probe, GATE_RECEIPT_SYNC);
        if (fail(probe, FAULT_RECEIPT_SYNC)) return snag_errno(EIO);
        int rc = snag_sync_file(fd);
        if (!rc) atomic_store(&probe->journal_synced, true);
        return rc;
    }
    ++probe->file_syncs;
    pause_stage(probe, GATE_FILE_SYNC);
    if (fail(probe, FAULT_FILE_SYNC)) return snag_errno(EIO);
    int rc = snag_sync_file(fd);
    if (!rc && fail(probe, FAULT_FILE_SYNCED)) return snag_errno(EIO);
    return rc;
}

static int
probe_rename(void *opaque, int from_directory, const char *from, int to_directory, const char *to)
{
    struct probe *probe = opaque;
    check_owner(probe);
    ++probe->renames;
    pause_stage(probe, GATE_RENAME);
    assert(probe->file_syncs);
    if (fail(probe, FAULT_RENAME)) return snag_errno(EIO);
    int rc = snag_rename_at(from_directory, from, to_directory, to);
    if (!rc && fail(probe, FAULT_RENAMED)) return snag_errno(EIO);
    return rc;
}

static int
probe_directory(void *opaque, int fd)
{
    struct probe *probe = opaque;
    check_owner(probe);
    ++probe->dir_syncs;
    pause_stage(probe, GATE_DIR_SYNC);
    assert(probe->renames);
    if (fail(probe, FAULT_DIR_SYNC)) return snag_errno(EIO);
    if (fail(probe, FAULT_UNSUPPORTED)) return 1;
    int rc = snag_sync_dir(fd);
    if (!rc && fail(probe, FAULT_DIR_SYNCED)) return snag_errno(EIO);
    return rc;
}

static struct snag_binary_io_snapshot
snapshot(const struct fixture *fixture, const struct snag_binary_anchor *boundary, size_t size)
{
    struct snag_binary_io_snapshot out = {
        .identity = fixture->identity, .boundary = *boundary,
        .core_version = 1u, .provider_version = 1u, .access_version = 1u,
        .core = {.max = SIZE_MAX}, .provider = {.max = SIZE_MAX},
        .access = {.max = SIZE_MAX}
    };
    /* Opaque framing fixtures; section semantics have separate codec coverage. */
    unsigned char bytes[4096u];
    for (size_t i = 0u; i < sizeof(bytes); ++i) {
        bytes[i] = (unsigned char)(i * 17u + 3u);
    }
    while (size) {
        size_t count = size < sizeof(bytes) ? size : sizeof(bytes);
        assert(!snag_buf_append(&out.core, bytes, count));
        size -= count;
    }
    assert(!snag_buf_append(&out.provider, "provider section", 16u));
    assert(!snag_buf_append(&out.access, "access section", 14u));
    return out;
}

static struct snag_buf
image(const struct snag_binary_io_snapshot *snapshot, uint64_t generation)
{
    struct snag_buf bytes = {.max = SIZE_MAX};
    struct snag_binary_checkpoint_frame frame = {
        .identity = snapshot->identity, .boundary = snapshot->boundary,
        .generation = generation,
        .core = {snapshot->core_version, snapshot->core.data, snapshot->core.len},
        .provider = {snapshot->provider_version, snapshot->provider.data, snapshot->provider.len},
        .access = {snapshot->access_version, snapshot->access.data, snapshot->access.len}
    };
    assert(!snag_binary_checkpoint_frame_encode(&bytes, &frame));
    return bytes;
}

static void
free_snapshot(struct snag_binary_io_snapshot *snapshot)
{
    snag_binary_io_snapshot_free(snapshot);
}

static void
fixture_init(struct fixture *fixture)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->path = snag_path_join(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp",
        "snag-publication-XXXXXX");
    assert(fixture->path && mkdtemp(fixture->path));
    fixture->directory = snag_open_read(fixture->path, true);
    assert(fixture->directory >= 0);
    fixture->journal = snag_create_private_at(fixture->directory, "journal.bin", true);
    assert(fixture->journal >= 0 && !snag_lock_file(fixture->journal, false));
    fixture->identity.created_ms = 42u;
    fixture->identity.id[0] = 17u;
    unsigned char header[SNAG_BINARY_HEADER_SIZE];
    snag_binary_header_encode(header, &fixture->identity);
    assert(!snag_binary_header_decode(header, sizeof(header),
        &fixture->identity, &fixture->before));
    assert(!snag_write_full(fixture->journal, header, sizeof(header)));
    assert(!snag_sync_file(fixture->journal));
    struct snag_binary_io_snapshot initial = snapshot(fixture, &fixture->before, 7u);
    fixture->slots[0] = image(&initial, 5u);
    fixture->slots[1] = image(&initial, 8u);
    free_snapshot(&initial);
    for (unsigned int slot = 0u; slot < 2u; ++slot) {
        int fd = snag_create_private_at(fixture->directory,
            slot ? "checkpoint.1" : "checkpoint.0", true);
        assert(fd >= 0);
        assert(!snag_write_full(fd, fixture->slots[slot].data, fixture->slots[slot].len));
        assert(!snag_sync_file(fd) && !close(fd));
    }
    assert(!snag_sync_dir(fixture->directory));
    struct snag_buf payloads[2] = {{.max = SIZE_MAX}, {.max = SIZE_MAX}};
    struct snag_binary_record records[2];
    for (size_t i = 0u; i < 2u; ++i) {
        struct snag_binary_checkpoint_receipt receipt = {.generation = i ? 8u : 5u,
            .image_size = fixture->slots[i].len, .boundary = fixture->before};
        memcpy(receipt.image_digest, fixture->slots[i].data + fixture->slots[i].len - 32u, 32u);
        receipt.index_root[0] = 17u;
        assert(!snag_binary_checkpoint_receipt_encode(&payloads[i], &receipt));
        records[i] = (struct snag_binary_record){.kind = SNAG_BINARY_CHECKPOINT_RECEIPT,
            .version = SNAG_BINARY_CHECKPOINT_RECEIPT_VERSION, .flags = SNAG_BINARY_RECORD_OPTIONAL,
            .timestamp_ms = fixture->identity.created_ms,
            .payload = payloads[i].data, .size = payloads[i].len};
        fixture->sequences[i] = fixture->before.next_seq + i;
    }
    struct snag_buf wire = {.max = SNAG_BINARY_BATCH_MAX};
    struct snag_binary_anchor after;
    assert(!binary_fixture_append(&wire, &fixture->before, records, 2u, 0u, &after));
    assert(!snag_write_full(fixture->journal, wire.data, wire.len));
    assert(!snag_sync_file(fixture->journal));
    fixture->before = after;
    snag_buf_free(&wire);
    for (size_t i = 0u; i < 2u; ++i) snag_buf_free(&payloads[i]);
}

static struct snag_binary_io *
start_owner(struct fixture *fixture, struct probe *probe)
{
    probe->caller = pthread_self();
    probe->journal = fixture->journal;
    struct snag_binary_io_ops ops = {
        .write_full = probe_write, .sync_file = probe_sync, .opaque = probe,
        .create_private = probe_create, .rename_at = probe_rename, .sync_dir = probe_directory
    };
    struct snag_binary_io *io = snag_binary_io_start(fixture->journal, &fixture->before, &ops);
    assert(io);
    uint64_t generations[] = {5u, 8u};
    assert(!snag_binary_io_checkpoint_setup(io, fixture->directory,
        generations, fixture->sequences));
    return io;
}

static void
check_file(struct fixture *fixture, const char *name, const struct snag_buf *expected)
{
    int fd = snag_open_read_at(fixture->directory, name, false);
    assert(fd >= 0);
    struct snag_buf actual = {.max = expected->len};
    assert(!snag_buf_read(&actual, fd));
    assert(actual.len == expected->len && !memcmp(actual.data, expected->data, expected->len));
    assert(!close(fd));
    snag_buf_free(&actual);
}

static void
fixture_free(struct fixture *fixture)
{
    DIR *directory = fdopendir(dup(fixture->directory));
    assert(directory);
    struct dirent *entry;
    while ((entry = readdir(directory))) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        assert(!snag_unlink_at(fixture->directory, entry->d_name, false));
    }
    assert(!closedir(directory) && !close(fixture->journal) && !close(fixture->directory));
    assert(!rmdir(fixture->path));
    free(fixture->path);
    snag_buf_free(&fixture->slots[0]);
    snag_buf_free(&fixture->slots[1]);
}

static int
checkpoint_status(struct snag_binary_io *io, struct snag_binary_publication_result *out)
{
    struct snag_buf access = {0};
    int rc = snag_binary_io_checkpoint_take_access(io, out, &access);
    if (rc == 0) snag_buf_free(&access);
    return rc;
}

static int
await_checkpoint(struct snag_binary_io *io, struct snag_binary_publication_result *out)
{
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    int rc = checkpoint_status(io, out);
    assert(rc != 1);
    return rc;
}

static struct snag_binary_io_result
journal_commit(struct snag_binary_io *io)
{
    struct snag_binary_record record = {
        .kind = 0x8fffu, .version = 1u, .flags = SNAG_BINARY_RECORD_OPTIONAL,
        .timestamp_ms = 100u, .payload = (const unsigned char *)"later", .size = 5u
    };
    assert(!snag_binary_io_submit(io, &record, 1u, 0u));
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    struct snag_binary_io_result result;
    assert(!binary_fixture_take_result(io, &result) && !result.checkpoint_receipt);
    return result;
}

static struct snag_binary_io_result
pin_publication(struct snag_binary_io *io)
{
    unsigned char root[32] = {17u};
    assert(!snag_binary_io_checkpoint_receipt_submit(io, root, 101u));
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    struct snag_binary_io_result result;
    assert(!binary_fixture_take_result(io, &result) && result.checkpoint_receipt);
    return result;
}

static void
test_publication_gates(enum gate gate)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {.gate = gate};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 200003u);
    if (gate == GATE_DIR_SYNC) {
        snag_buf_free(&capture.access);
        capture.access_version = 0u;
    }
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    assert(!capture.core.data && !capture.provider.data && !capture.access.data);
    wait_flag(&probe.entered);
    struct snag_binary_publication_result result;
    memset(&result, 0x5a, sizeof(result));
    struct snag_binary_publication_result sentinel = result;
    assert(checkpoint_status(io, &result) == 1);
    assert(!memcmp(&result, &sentinel, sizeof(result)));
    assert(snag_binary_io_close(io) < 0 && errno == EBUSY);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    check_file(&fixture, "checkpoint.0", gate == GATE_DIR_SYNC ? &expected : &fixture.slots[0]);
    struct snag_binary_io_snapshot extra = snapshot(&fixture, &fixture.before, 1u);
    struct snag_binary_io_snapshot saved = extra;
    assert(snag_binary_io_checkpoint_submit(io, &extra) < 0 && errno == EBUSY);
    assert(!memcmp(&extra, &saved, sizeof(extra)));
    free_snapshot(&extra);
    atomic_store(&probe.released, true);
    assert(!await_checkpoint(io, &result));
    assert(result.published && result.renamed && !result.error && result.generation == 9u);
    assert(result.image_size == expected.len);
    assert(!memcmp(result.image_digest, expected.data + expected.len - 32u, 32u));
    assert(result.slot == 0u && probe.largest_write == 65536u);
    assert(probe.file_syncs == 1u && probe.renames == 1u && probe.dir_syncs == 1u);
    check_file(&fixture, "checkpoint.0", &expected);
    snag_file_info info;
    assert(snag_lstat_at(fixture.directory, result.temporary, &info) < 0 && errno == ENOENT);
    assert(checkpoint_status(io, &result) < 0 && errno == ENOENT);
    assert(!snag_binary_io_close(io));
    snag_buf_free(&expected);
    fixture_free(&fixture);
}

static void
test_retry(enum fault fault)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {.fault = fault, .failures = 1u};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 220009u);
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    assert(await_checkpoint(io, &result) < 0);
    assert(!result.published && result.error && result.generation == 9u && result.slot == 0u);
    static const unsigned char zero[32] = {0};
    assert(!result.image_size);
    assert(!memcmp(result.image_digest, zero, sizeof(zero)));
    if (fault == FAULT_UNSUPPORTED) assert(result.error == ENOTSUP);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    bool replaced = fault >= FAULT_RENAMED;
    check_file(&fixture, "checkpoint.0", replaced ? &expected : &fixture.slots[0]);
    struct snag_binary_publication_result failed = result;
    struct snag_binary_io_result committed = journal_commit(io);
    assert(committed.durable.next_seq == fixture.before.next_seq + 1u);
    assert(!snag_binary_io_checkpoint_retry(io));
    assert(!await_checkpoint(io, &result));
    assert(result.published && result.generation == failed.generation &&
        result.slot == failed.slot);
    assert(result.boundary.end == fixture.before.end);
    assert(result.image_size == expected.len);
    assert(!memcmp(result.image_digest, expected.data + expected.len - 32u, 32u));
    assert(fault == FAULT_CREATE || !strcmp(result.temporary, failed.temporary));
    assert(probe.creates == (fault == FAULT_CREATE ? 2u : 1u));
    assert(probe.renames == (fault == FAULT_RENAME ? 2u : 1u));
    check_file(&fixture, "checkpoint.0", &expected);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    capture = snapshot(&fixture, &fixture.before, 1u);
    struct snag_binary_io_snapshot saved = capture;
    assert(snag_binary_io_checkpoint_submit(io, &capture) < 0 && errno == EBUSY);
    assert(!memcmp(&capture, &saved, sizeof(capture)));
    struct snag_binary_io_result pinned = pin_publication(io);
    assert(pinned.durable.next_seq == committed.durable.next_seq + 1u);
    assert(snag_binary_io_checkpoint_submit(io, &capture) < 0 && errno == ESTALE);
    assert(!memcmp(&capture, &saved, sizeof(capture)));
    capture.boundary = pinned.durable;
    struct snag_buf newer = image(&capture, 10u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    assert(!await_checkpoint(io, &result));
    assert(result.generation == 10u && result.slot == 1u);
    assert(!memcmp(result.image_digest, newer.data + newer.len - 32u, 32u));
    check_file(&fixture, "checkpoint.0", &expected);
    check_file(&fixture, "checkpoint.1", &newer);
    assert(!snag_binary_io_close(io));
    snag_buf_free(&expected);
    snag_buf_free(&newer);
    fixture_free(&fixture);
}

static void
test_priority_and_wake(bool checkpoint_first)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {.priority = true};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before,
        (size_t)SNAG_MAX_EVENT_LINE + 1u);
    if (checkpoint_first) {
        struct snag_buf swap = capture.core;
        capture.core = capture.access;
        capture.access = swap;
    }
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    wait_flag(&probe.first_entered);
    struct snag_binary_record record = {
        .kind = 0x8fffu, .version = 1u, .flags = SNAG_BINARY_RECORD_OPTIONAL
    };
    assert(!snag_binary_io_submit(io, &record, 1u, 0u));
    atomic_store(&probe.first_released, true);
    wait_flag(&probe.second_entered);
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    /* Drain the journal notification while its completion remains unconsumed.
     * The checkpoint cannot complete until the second chunk is released. */
    snag_wakeup_drain(snag_binary_io_wake(io));
    atomic_store(&probe.second_released, true);
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    struct snag_binary_io_result committed;
    struct snag_binary_publication_result published;
    if (checkpoint_first) {
        assert(!checkpoint_status(io, &published));
    } else {
        assert(!binary_fixture_take_result(io, &committed));
    }
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 0) == 1);
    if (checkpoint_first) {
        assert(!binary_fixture_take_result(io, &committed));
    } else {
        assert(!checkpoint_status(io, &published));
    }
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 0) == 0);
    assert(published.boundary.end == fixture.before.end);
    assert(committed.durable.end > published.boundary.end && probe.largest_write == 65536u);
    check_file(&fixture, "checkpoint.0", &expected);
    assert(!snag_binary_io_close(io));
    snag_buf_free(&expected);
    fixture_free(&fixture);
}

static void
test_failed_close(void)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {.fault = FAULT_FILE_SYNC, .failures = 3u};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 200u);
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    for (unsigned int attempt = 0u; attempt < 3u; ++attempt) {
        assert(await_checkpoint(io, &result) < 0 && result.error == EIO);
        assert(probe.file_syncs == attempt + 1u);
        assert(!probe.renames && !probe.dir_syncs);
        if (attempt < 2u) assert(!snag_binary_io_checkpoint_retry(io));
    }
    assert(!snag_binary_io_close(io));
    check_file(&fixture, result.temporary, &expected);
    check_file(&fixture, "checkpoint.0", &fixture.slots[0]);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    snag_buf_free(&expected);
    fixture_free(&fixture);
}

static void
test_temporary_conflict(unsigned int mode)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {.fault = FAULT_PARTIAL, .failures = 1u, .fail_write = 2u};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 500u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    assert(await_checkpoint(io, &result) < 0 && result.error == EIO);
    int fd = openat(fixture.directory, result.temporary, O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    if (mode == 0u) {
        /* The retained prefix of the incomplete chunk must match exactly. */
        assert(snag_seek(fd, SNAG_BINARY_CHECKPOINT_HEADER_SIZE, SEEK_SET) >= 0);
        assert(!snag_write_full(fd, "!", 1u));
    } else if (mode == 1u) {
        assert(!snag_truncate(fd, SNAG_BINARY_CHECKPOINT_HEADER_SIZE - 1u));
    } else {
        assert(!snag_truncate(fd, SNAG_BINARY_CHECKPOINT_HEADER_SIZE + 501u));
    }
    assert(snag_seek(fd, 0, SEEK_SET) == 0);
    struct snag_buf changed = {.max = 4096u};
    assert(!snag_buf_read(&changed, fd) && !close(fd));
    assert(!snag_binary_io_checkpoint_retry(io));
    assert(await_checkpoint(io, &result) < 0 && result.error == ESTALE);
    assert(!probe.renames && !probe.file_syncs && probe.writes == 2u);
    assert(!snag_binary_io_close(io));
    check_file(&fixture, result.temporary, &changed);
    check_file(&fixture, "checkpoint.0", &fixture.slots[0]);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    snag_buf_free(&changed);
    fixture_free(&fixture);
}

static void
test_source_identity(unsigned int mode)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {0};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 1u);
    if (mode) {
        ++capture.identity.created_ms;
    } else {
        capture.identity.id[0] ^= 1u;
    }
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    assert(await_checkpoint(io, &result) < 0 && result.error == ESTALE);
    assert(!probe.creates && !result.temporary[0] && !result.published && !result.renamed);
    assert(!snag_binary_io_close(io));
    check_file(&fixture, "checkpoint.0", &fixture.slots[0]);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    fixture_free(&fixture);
}

static void
test_termination(enum gate gate)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 200u);
    struct snag_buf expected = image(&capture, 9u);
    int notice[2];
    assert(!pipe(notice));
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        assert(!close(notice[0]));
        struct probe probe = {.gate = gate, .terminate_at_gate = true, .notice = notice[1]};
        struct snag_binary_io *io = start_owner(&fixture, &probe);
        assert(!snag_binary_io_checkpoint_submit(io, &capture));
        struct snag_binary_publication_result result;
        (void)await_checkpoint(io, &result);
        _exit(1);
    }
    assert(!close(notice[1]));
    assert(snag_wakeup_wait(notice[0], 10000) == 1);
    unsigned char ready;
    assert(read(notice[0], &ready, 1u) == 1 && ready == 'x');
    assert(!kill(child, SIGKILL));
    int status;
    assert(waitpid(child, &status, 0) == child && WIFSIGNALED(status));
    assert(WTERMSIG(status) == SIGKILL && !close(notice[0]));
    check_file(&fixture, "checkpoint.0", gate == GATE_DIR_SYNC ? &expected : &fixture.slots[0]);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    snag_file_info info;
    assert(!snag_fstat(fixture.journal, &info) &&
        (uint64_t)info.st_size == fixture.before.end);
    struct snag_buf scratch = {.max = SNAG_BINARY_BATCH_MAX};
    struct snag_binary_identity identity;
    struct snag_binary_anchor anchor;
    uint64_t incomplete = 0u;
    assert(!snag_binary_journal_tail(fixture.journal, fixture.before.end, &scratch,
        &identity, &anchor, &incomplete));
    assert(!incomplete && anchor.end == fixture.before.end &&
        anchor.next_seq == fixture.before.next_seq && anchor.turns == fixture.before.turns &&
        anchor.previous == fixture.before.previous &&
        !memcmp(anchor.digest, fixture.before.digest, sizeof(anchor.digest)));
    snag_buf_free(&scratch);
    snag_buf_free(&expected);
    free_snapshot(&capture);
    fixture_free(&fixture);
}

static void
test_empty_slots(void)
{
    struct fixture fixture;
    fixture_init(&fixture);
    assert(!snag_unlink_at(fixture.directory, "checkpoint.0", false));
    assert(!snag_unlink_at(fixture.directory, "checkpoint.1", false));
    assert(!snag_sync_dir(fixture.directory));
    struct snag_binary_io *io = snag_binary_io_start(fixture.journal, &fixture.before, NULL);
    assert(io);
    uint64_t generations[] = {0u, 0u};
    uint64_t sequences[] = {0u, 0u};
    assert(!snag_binary_io_checkpoint_setup(io, fixture.directory, generations, sequences));
    for (unsigned int slot = 0u; slot < 2u; ++slot) {
        struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, slot + 1u);
        struct snag_buf expected = image(&capture, slot + 1u);
        assert(!snag_binary_io_checkpoint_submit(io, &capture));
        struct snag_binary_publication_result result;
        assert(!await_checkpoint(io, &result));
        assert(result.slot == slot && result.generation == slot + 1u);
        const char *name = slot ? "checkpoint.1" : "checkpoint.0";
        check_file(&fixture, name, &expected);
        snag_file_info info;
        assert(!snag_lstat_at(fixture.directory, name, &info));
        assert(S_ISREG(info.st_mode) && !(info.st_mode & 077u));
        struct snag_binary_io_result pinned = pin_publication(io);
        fixture.before = pinned.durable;
        snag_buf_free(&expected);
    }
    assert(!snag_binary_io_close(io));
    fixture_free(&fixture);
}

static void
check_receipt(struct fixture *fixture, const struct snag_binary_publication_result *published,
    const struct snag_binary_anchor *through, bool pinned)
{
    const unsigned char *keys[2];
    for (size_t i = 0u; i < 2u; ++i)
        keys[i] = i == published->slot ? published->image_digest :
            (const unsigned char *)fixture->slots[i].data + fixture->slots[i].len - 32u;
    struct snag_binary_checkpoint_receipt receipts[2];
    uint64_t sequences[2] = {0};
    struct snag_buf scratch = {.max = SNAG_BINARY_BATCH_MAX};
    int expected = pinned ? 3 : published->slot ? 1 : 2;
    assert(snag_binary_checkpoint_receipts_find(fixture->journal, through,
        SNAG_BINARY_HEADER_SIZE, keys, &scratch, receipts, sequences, NULL, NULL) == expected);
    if (pinned) {
        const struct snag_binary_checkpoint_receipt *receipt = &receipts[published->slot];
        assert(receipt->generation == published->generation &&
            receipt->image_size == published->image_size &&
            receipt->boundary.end == published->boundary.end &&
            receipt->boundary.next_seq == published->boundary.next_seq &&
            !memcmp(receipt->image_digest, published->image_digest, 32u));
        unsigned char root[32] = {17u};
        assert(!memcmp(receipt->index_root, root, sizeof(root)));
        assert(sequences[published->slot] == through->next_seq - 1u);
    }
    snag_buf_free(&scratch);
}

static void
test_unreceipted_close(void)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {0};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 21u);
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result published;
    assert(!await_checkpoint(io, &published));
    assert(published.published && !snag_binary_io_close(io));
    check_file(&fixture, "checkpoint.0", &expected);
    check_file(&fixture, "checkpoint.1", &fixture.slots[1]);
    check_receipt(&fixture, &published, &fixture.before, false);
    snag_buf_free(&expected);
    fixture_free(&fixture);
}

static void
test_receipt_barrier(unsigned int mode)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct probe probe = {0};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 21u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result published;
    assert(!await_checkpoint(io, &published));
    struct snag_binary_io_result preceding = journal_commit(io);
    unsigned char root[32] = {17u};
    if (!mode) probe.gate = GATE_RECEIPT_SYNC;
    else {
        probe.fault = mode == 1u ? FAULT_RECEIPT_PARTIAL : FAULT_RECEIPT_SYNC;
        probe.failures = 1u;
    }
    assert(!snag_binary_io_checkpoint_receipt_submit(io, root, 101u));
    struct snag_binary_io_snapshot extra = snapshot(&fixture, &preceding.durable, 1u);
    struct snag_binary_io_snapshot saved = extra;
    assert(snag_binary_io_checkpoint_submit(io, &extra) < 0 && errno == EBUSY);
    assert(!memcmp(&extra, &saved, sizeof(extra)));
    struct snag_buf committed = {.max = 16u};
    assert(!snag_buf_append(&committed, "canary", 6u));
    struct snag_buf original;
    memcpy(&original, &committed, sizeof(original));
    struct snag_binary_io_result result;
    if (!mode) {
        wait_flag(&probe.entered);
        memset(&result, 0x5a, sizeof(result));
        struct snag_binary_io_result sentinel;
        memcpy(&sentinel, &result, sizeof(sentinel));
        assert(snag_binary_io_take_batch(io, &result, &committed) == 1);
        assert(!memcmp(&result, &sentinel, sizeof(result)));
        assert(snag_binary_io_close(io) < 0 && errno == EBUSY);
        atomic_store(&probe.released, true);
    } else {
        assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
        assert(snag_binary_io_take_batch(io, &result, &committed) < 0);
        assert(result.error == (mode == 1u ? ENOSPC : EIO) && result.retryable &&
            !result.checkpoint_receipt && result.durable.end == preceding.durable.end);
        assert(snag_binary_io_checkpoint_submit(io, &extra) < 0 && errno == EBUSY);
        assert(snag_binary_io_checkpoint_receipt_submit(io, root, 102u) < 0 && errno == EBUSY);
        assert(!snag_binary_io_retry(io));
    }
    assert(!memcmp(&committed, &original, sizeof(original)) &&
        !memcmp(committed.data, "canary", 6u));
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    assert(!snag_binary_io_take_batch(io, &result, &committed) && result.checkpoint_receipt);
    assert(result.durable.next_seq == preceding.durable.next_seq + 1u);
    assert(snag_binary_io_checkpoint_receipt_submit(io, root, 102u) < 0 && errno == ENOENT);
    assert(!snag_binary_io_close(io));
    struct snag_binary_batch batch;
    struct snag_binary_anchor after;
    assert(!snag_binary_batch_decode(committed.data, committed.len,
        &preceding.durable, &batch, &after));
    assert(batch.count == 1u && after.end == result.durable.end &&
        !memcmp(after.digest, result.durable.digest, sizeof(after.digest)));
    size_t offset = SNAG_BINARY_BATCH_HEADER_SIZE;
    struct snag_binary_record record;
    uint64_t sequence;
    assert(!snag_binary_record_next(&batch, &offset, &record, &sequence));
    assert(sequence == preceding.durable.next_seq &&
        record.kind == SNAG_BINARY_CHECKPOINT_RECEIPT);
    struct snag_binary_checkpoint_receipt receipt;
    assert(!snag_binary_checkpoint_receipt_decode(&record, &receipt));
    assert(receipt.generation == published.generation &&
        receipt.image_size == published.image_size &&
        !memcmp(receipt.image_digest, published.image_digest, sizeof(receipt.image_digest)) &&
        !memcmp(receipt.index_root, root, sizeof(root)) &&
        receipt.boundary.end == published.boundary.end);
    check_receipt(&fixture, &published, &result.durable, true);
    snag_buf_free(&committed);
    free_snapshot(&extra);
    fixture_free(&fixture);
}

static void
test_receipt_slot_order(void)
{
    struct fixture fixture;
    fixture_init(&fixture);
    unsigned char header[SNAG_BINARY_HEADER_SIZE];
    struct snag_binary_identity identity;
    struct snag_binary_anchor root;
    assert(snag_pread(fixture.journal, header, sizeof(header), 0) == (ssize_t)sizeof(header));
    assert(!snag_binary_header_decode(header, sizeof(header), &identity, &root));
    struct snag_binary_checkpoint_receipt later = {.generation = 5u,
        .image_size = fixture.slots[0].len, .boundary = root};
    memcpy(later.image_digest, fixture.slots[0].data + fixture.slots[0].len - 32u, 32u);
    later.index_root[0] = 17u;
    struct snag_buf payload = {.max = SIZE_MAX};
    assert(!snag_binary_checkpoint_receipt_encode(&payload, &later));
    struct snag_binary_record record = {.kind = SNAG_BINARY_CHECKPOINT_RECEIPT,
        .version = SNAG_BINARY_CHECKPOINT_RECEIPT_VERSION, .flags = SNAG_BINARY_RECORD_OPTIONAL,
        .timestamp_ms = identity.created_ms, .payload = payload.data, .size = payload.len};
    struct snag_buf wire = {.max = SNAG_BINARY_BATCH_MAX};
    struct snag_binary_anchor after;
    assert(!binary_fixture_append(&wire, &fixture.before, &record, 1u, 0u, &after));
    assert(!snag_write_full(fixture.journal, wire.data, wire.len) &&
        !snag_sync_file(fixture.journal));
    fixture.sequences[0] = fixture.before.next_seq;
    fixture.before = after;
    struct probe probe = {0};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 21u);
    struct snag_buf expected = image(&capture, 9u);
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    assert(!await_checkpoint(io, &result));
    assert(result.slot == 1u && result.generation == 9u);
    assert(!snag_binary_io_close(io));
    check_file(&fixture, "checkpoint.0", &fixture.slots[0]);
    check_file(&fixture, "checkpoint.1", &expected);
    check_receipt(&fixture, &result, &fixture.before, false);
    snag_buf_free(&payload);
    snag_buf_free(&wire);
    snag_buf_free(&expected);
    fixture_free(&fixture);
}

static void
test_invalid(void)
{
    struct fixture fixture;
    fixture_init(&fixture);
    struct snag_binary_io *io = snag_binary_io_start(fixture.journal, &fixture.before, NULL);
    assert(io);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 10u);
    struct snag_binary_io_snapshot saved = capture;
    assert(snag_binary_io_checkpoint_submit(io, &capture) < 0 && errno == EINVAL);
    assert(!memcmp(&capture, &saved, sizeof(capture)));
    uint64_t generations[] = {5u, 8u};
    assert(snag_binary_io_checkpoint_setup(NULL, fixture.directory,
        generations, fixture.sequences) < 0);
    assert(snag_binary_io_checkpoint_setup(io, -1, generations, fixture.sequences) < 0);
    assert(snag_binary_io_checkpoint_setup(io, fixture.directory, NULL, fixture.sequences) < 0);
    assert(snag_binary_io_checkpoint_receipt_submit(NULL, (unsigned char[32]){0}, 1u) < 0);
    assert(snag_binary_io_checkpoint_receipt_submit(io, NULL, 1u) < 0);
    assert(snag_binary_io_checkpoint_receipt_submit(io, (unsigned char[32]){0}, 1u) < 0 &&
        errno == ENOENT);
    assert(snag_binary_io_checkpoint_setup(io, fixture.directory, generations, NULL) < 0);
    uint64_t inconsistent[2] = {fixture.sequences[0], fixture.before.next_seq};
    assert(snag_binary_io_checkpoint_setup(io, fixture.directory, generations, inconsistent) < 0);
    inconsistent[1] = inconsistent[0];
    assert(snag_binary_io_checkpoint_setup(io, fixture.directory, generations, inconsistent) < 0);
    assert(!snag_binary_io_checkpoint_setup(io, fixture.directory, generations, fixture.sequences));
    assert(snag_binary_io_checkpoint_setup(io, fixture.directory,
        generations, fixture.sequences) < 0);
    assert(snag_binary_io_checkpoint_submit(NULL, &capture) < 0);
    assert(snag_binary_io_checkpoint_submit(io, NULL) < 0);
    assert(snag_binary_io_checkpoint_retry(NULL) < 0);
    assert(snag_binary_io_checkpoint_retry(io) < 0 && errno == EBUSY);
    for (unsigned int mode = 0u; mode < 11u; ++mode) {
        capture = saved;
        if (mode == 0u) capture.boundary.digest[0] ^= 1u;
        if (mode == 1u) capture.provider = capture.core;
        if (mode == 2u) capture.provider_version = 0u;
        if (mode == 3u) capture.core.len = capture.core.cap + 1u;
        if (mode == 4u) capture.access = capture.core;
        if (mode == 5u) capture.access = capture.provider;
        if (mode == 6u) capture.access_version = 0u;
        if (mode == 7u) capture.access.len = capture.access.cap + 1u;
        if (mode == 8u) capture.access.max = 0u;
        if (mode == 9u) capture.access.data = NULL;
        if (mode == 10u) capture.access.len = 0u;
        struct snag_binary_io_snapshot bad = capture;
        assert(snag_binary_io_checkpoint_submit(io, &capture) < 0);
        assert(!memcmp(&capture, &bad, sizeof(capture)));
    }
    capture = saved;
    assert(!snag_binary_io_checkpoint_submit(io, &capture));
    struct snag_binary_publication_result result;
    assert(checkpoint_status(NULL, &result) < 0);
    assert(checkpoint_status(io, NULL) < 0);
    assert(!await_checkpoint(io, &result));
    assert(!snag_binary_io_close(io));
    io = snag_binary_io_start(fixture.journal, &fixture.before, NULL);
    assert(io);
    generations[1] = UINT64_MAX;
    assert(!snag_binary_io_checkpoint_setup(io, fixture.directory, generations, fixture.sequences));
    capture = snapshot(&fixture, &fixture.before, 1u);
    saved = capture;
    assert(snag_binary_io_checkpoint_submit(io, &capture) < 0 && errno == EOVERFLOW);
    assert(!memcmp(&capture, &saved, sizeof(capture)));
    free_snapshot(&capture);
    assert(!snag_binary_io_close(io));
    fixture_free(&fixture);
}

static void
selected_sources(bool missing, bool indexed, bool corrupt, bool stale)
{
    struct fixture fixture;
    fixture_init(&fixture);
    assert(!corrupt || indexed);
    assert(!stale || (indexed && !corrupt));
    bool accepted = !corrupt && (!missing || indexed);
    struct probe probe = {.gate = accepted ? GATE_FILE_SYNC : GATE_NONE};
    struct snag_binary_io *io = start_owner(&fixture, &probe);
    struct snag_binary_io_snapshot capture = snapshot(&fixture, &fixture.before, 21u);
    snag_buf_free(&capture.access);
    capture.access_version = 0u;
    capture.selection = calloc(1u, sizeof(*capture.selection));
    assert(capture.selection);
    struct snag_binary_io_access *selection = capture.selection;
    selection->plan.boundary = fixture.before;
    selection->plan.needed.max = SIZE_MAX;
    uint64_t sequence = 1u;
    assert(!snag_buf_append(&selection->plan.needed, &sequence, sizeof(sequence)));
    selection->available.max = SIZE_MAX;
    unsigned char header[SNAG_BINARY_HEADER_SIZE];
    snag_binary_header_encode(header, &fixture.identity);
    struct snag_binary_identity identity;
    struct snag_binary_anchor root, after;
    assert(!snag_binary_header_decode(header, sizeof(header), &identity, &root));
    struct snag_buf wire = {.max = SNAG_BINARY_BATCH_MAX};
    struct snag_binary_batch batch;
    assert(!snag_binary_batch_read(fixture.journal, fixture.before.end,
        &root, &wire, &batch, &after));
    assert(!snag_binary_index_tree_append_batch(NULL, &selection->frontier, &fixture.identity,
        &root, &after, wire.data, wire.len));
    struct snag_buf canonical = {.max = SNAG_BINARY_INDEX_BATCH_MAX};
    assert(!snag_binary_index_append_batch(&canonical, &fixture.identity,
        &root, &after, batch.data, batch.size));
    int index = -1;
    if (indexed) {
        index = snag_create_private_at(fixture.directory, "index.bin", true);
        assert(index >= 0);
        unsigned char cache_header[SNAG_BINARY_INDEX_HEADER_SIZE];
        snag_binary_index_header_encode(cache_header, &fixture.identity);
        struct snag_buf entries = {.max = SNAG_BINARY_INDEX_TREE_BATCH_MAX};
        struct snag_binary_index_tree tree = {0};
        assert(!snag_binary_index_tree_append_batch(&entries, &tree, &fixture.identity,
            &root, &after, wire.data, wire.len));
        assert(!memcmp(&tree, &selection->frontier, sizeof(tree)));
        assert(!snag_write_full(index, cache_header, sizeof(cache_header)));
        assert(!snag_write_full(index, entries.data, entries.len));
        snag_buf_free(&entries);
        assert(!snag_binary_io_index_setup(io, index, &fixture.identity, &tree));
        if (corrupt) {
            assert(snag_seek(index, 0, SEEK_SET) == 0);
            assert(!snag_write_full(index, "\0", 1u));
        }
        if (stale) {
            /* Canonical append succeeds while a partial derived write leaves
             * the acknowledged cache frontier behind the captured boundary. */
            size_t position = SNAG_BINARY_BATCH_HEADER_SIZE;
            struct snag_binary_record record;
            uint64_t written;
            assert(!snag_binary_record_next(&batch, &position, &record, &written));
            probe.fault = FAULT_PARTIAL;
            probe.failures = 1u;
            assert(!snag_binary_io_submit(io, &record, 1u, fixture.before.turns));
            assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
            struct snag_binary_io_result appended;
            struct snag_buf delta = {.max = SNAG_BINARY_BATCH_MAX};
            assert(!snag_binary_io_take_batch(io, &appended, &delta));
            assert(!appended.error && appended.index_error == EIO);
            assert(!snag_binary_index_tree_append_batch(NULL, &selection->frontier,
                &fixture.identity, &fixture.before, &appended.durable, delta.data, delta.len));
            fixture.before = appended.durable;
            capture.boundary = selection->plan.boundary = fixture.before;
            snag_buf_free(&delta);
        }
        assert(snag_seek(index, 7, SEEK_SET) == 7);
    }
    snag_buf_free(&wire);
    struct snag_binary_index_tree old = missing ? selection->frontier :
        (struct snag_binary_index_tree){0};
    selection->available_boundary = missing ? fixture.before : root;
    assert(!snag_binary_index_tree_root(&old, selection->available_root));
    assert(!snag_binary_checkpoint_index_encode(&selection->available, &fixture.identity,
        &selection->available_boundary, &old, NULL, 0u));
    struct snag_buf expected = {.max = SIZE_MAX}, expected_access = {.max = SIZE_MAX};
    if (accepted) {
        struct snag_binary_checkpoint_index available;
        assert(!snag_binary_checkpoint_index_decode(selection->available.data,
            selection->available.len, &fixture.identity, &selection->available_boundary,
            selection->available_root, &available));
        /* Independent canonical rows cover the source omitted from the retained
         * checkpoint; the failed cache cannot serve as the expected-value oracle. */
        struct snag_binary_checkpoint_index complete = {.identity = fixture.identity,
            .boundary = fixture.before, .tree = selection->frontier,
            .entries = canonical.data,
            .entry_count = canonical.len / SNAG_BINARY_INDEX_ENTRY_SIZE};
        struct snag_binary_io_snapshot oracle = capture;
        oracle.selection = NULL;
        oracle.access_version = 1u;
        oracle.access = (struct snag_buf){.max = SIZE_MAX};
        assert(!snag_binary_checkpoint_access_plan_read(fixture.journal,
            missing && !stale ? index : -1, &selection->plan,
            stale ? &complete : &available, &selection->frontier, NULL, NULL, &oracle.access));
        expected = image(&oracle, 9u);
        expected_access = oracle.access;
    }
    struct snag_binary_io_snapshot saved = capture;
    ++selection->plan.boundary.next_seq;
    assert(snag_binary_io_checkpoint_submit(io, &capture) < 0 && errno == EINVAL);
    assert(!memcmp(&saved, &capture, sizeof(saved)));
    --selection->plan.boundary.next_seq;
    unsigned char captured_root[32];
    assert(!snag_binary_index_tree_root(&selection->frontier, captured_root));
    if (stale && missing) probe.failures = 1u;
    assert(!snag_binary_io_checkpoint_submit(io, &capture) && !capture.selection);
    struct snag_binary_publication_result result;
    struct snag_buf access = {.max = SIZE_MAX};
    assert(!snag_buf_append(&access, "keep", 4u));
    if (stale && missing) {
        /* Keep the cache unwritable for the first publication attempt, then
         * recover without reopening the owner or changing the frozen snapshot. */
        assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
        assert(snag_binary_io_checkpoint_take_access(io, &result, &access) < 0 && result.error);
        assert(!result.published && !probe.creates);
        assert(access.len == 4u && !memcmp(access.data, "keep", 4u));
        probe.failures = 0u;
        assert(!snag_binary_io_checkpoint_retry(io));
    }
    if (accepted) {
        wait_flag(&probe.entered);
        assert(snag_binary_io_checkpoint_take_access(io, &result, &access) == 1);
        assert(access.len == 4u && !memcmp(access.data, "keep", 4u));
        atomic_store(&probe.released, true);
    }
    assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
    int rc = snag_binary_io_checkpoint_take_access(io, &result, &access);
    if (index >= 0) assert(snag_seek(index, 0, SEEK_CUR) == 7);
    if (!accepted) {
        assert(rc < 0 && result.error && !result.published && !result.renamed);
        assert(!result.temporary[0] && !probe.creates && !probe.file_syncs);
        assert(!probe.renames && !probe.dir_syncs);
        assert(access.len == 4u && !memcmp(access.data, "keep", 4u));
        assert(!snag_binary_io_checkpoint_retry(io));
        assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
        assert(snag_binary_io_checkpoint_take_access(io, &result, &access) < 0 &&
            result.error && !probe.creates);
        assert(access.len == 4u && !memcmp(access.data, "keep", 4u));
        check_file(&fixture, "checkpoint.0", &fixture.slots[0]);
    } else {
        assert(!rc && !result.error && result.published && result.generation == 9u);
        assert(probe.owner_seen && probe.creates == 1u);
        check_file(&fixture, "checkpoint.0", &expected);
        assert(!snag_binary_io_checkpoint_receipt_submit(io, captured_root, 101u));
        assert(snag_wakeup_wait(snag_binary_io_wake(io), 10000) == 1);
        struct snag_binary_io_result pinned;
        assert(!binary_fixture_take_result(io, &pinned) && pinned.checkpoint_receipt);
        assert(pinned.durable.next_seq == fixture.before.next_seq + 1u);
    }
    assert(!snag_binary_io_close(io));
    if (index >= 0) assert(!close(index));
    if (accepted) {
        assert(access.len == expected_access.len &&
            !memcmp(access.data, expected_access.data, access.len));
    }
    snag_buf_free(&access);
    snag_buf_free(&expected_access);
    snag_buf_free(&expected);
    snag_buf_free(&canonical);
    fixture_free(&fixture);
}

void
test_store_binary_publish(void)
{
    selected_sources(false, false, false, false);
    selected_sources(true, false, false, false);
    selected_sources(false, true, false, false);
    selected_sources(true, true, false, false);
    selected_sources(false, true, true, false);
    selected_sources(true, true, true, false);
    selected_sources(false, true, false, true);
    selected_sources(true, true, false, true);
    test_invalid();
    test_empty_slots();
    test_unreceipted_close();
    test_receipt_slot_order();
    for (unsigned int mode = 0u; mode < 3u; ++mode) test_receipt_barrier(mode);
    for (enum gate gate = GATE_FILE_SYNC; gate <= GATE_DIR_SYNC; ++gate) {
        test_publication_gates(gate);
        test_termination(gate);
    }
    for (enum fault fault = FAULT_CREATE; fault <= FAULT_UNSUPPORTED; ++fault) {
        test_retry(fault);
    }
    test_priority_and_wake(false);
    test_priority_and_wake(true);
    test_failed_close();
    for (unsigned int mode = 0u; mode < 3u; ++mode) {
        test_temporary_conflict(mode);
    }
    test_source_identity(0u);
    test_source_identity(1u);
}

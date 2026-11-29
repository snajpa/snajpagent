/* SPDX-License-Identifier: GPL-2.0-only */
#define main voice_eval_main
#include "../tools/voice_eval_driver.c"
#undef main

#include <assert.h>

static void
evidence_redaction(void)
{
    struct evaluation e = {0};
    e.started = snag_monotonic_ms();
    struct snag_credential credential = {0};
    strcpy(credential.value, "test-secret-never-in-evidence");
    credential.len = strlen(credential.value);
    assert(snag_secret_set_build(&e.secrets, NULL, &credential,
        e.error, sizeof(e.error)) == 0);
    FILE *capture = tmpfile();
    assert(capture);
    int saved = dup(STDOUT_FILENO);
    assert(saved >= 0);
    assert(fflush(stdout) == 0);
    assert(dup2(fileno(capture), STDOUT_FILENO) >= 0);
    assert(emit(&e, "provider", json_pack("{s:{s:s},s:s}", "turn", "transcript",
        "Do not retain test-secret-never-in-evidence here", "message", credential.value)) == 0);
    assert(dup2(saved, STDOUT_FILENO) >= 0);
    close(saved);
    rewind(capture);
    char bytes[2048] = {0};
    size_t size = fread(bytes, 1u, sizeof(bytes) - 1u, capture);
    assert(size > 0u && !strstr(bytes, credential.value));
    json_t *event = json_loadb(bytes, size, 0u, NULL);
    assert(event && !strcmp(snag_json_string(event, "kind"), "provider"));
    assert(strstr(snag_json_string(json_object_get(json_object_get(event, "data"), "turn"),
        "transcript"), "Do not retain"));
    json_decref(event);
    fclose(capture);
    snag_secret_set_free(&e.secrets);
    snag_credential_clear(&credential);
}

static void
pcm_fixture(void)
{
    FILE *file = tmpfile();
    assert(file);
    const unsigned char bytes[] = {0x34, 0x12, 0xfe, 0xff};
    assert(fwrite(bytes, 1u, sizeof(bytes), file) == sizeof(bytes));
    rewind(file);
    int16_t pcm[480];
    assert(read_pcm(file, pcm) == 0);
    assert(pcm[0] == 0x1234 && pcm[1] == -2 && pcm[2] == 0 && pcm[479] == 0);
    assert(read_pcm(file, pcm) == 0);
    assert(active_samples(pcm, 480u) == 0u);
    fclose(file);

    file = tmpfile();
    assert(file && fputc(1, file) == 1);
    rewind(file);
    assert(read_pcm(file, pcm) < 0);
    fclose(file);
}

int
main(void)
{
    evidence_redaction();
    pcm_fixture();
    puts("voice eval driver: redaction and PCM fixtures pass");
    return 0;
}

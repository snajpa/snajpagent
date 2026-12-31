/* SPDX-License-Identifier: GPL-2.0-only */
/* IPMItool has process-global state and owns the terminal during SOL. Call
 * only in the foreground CLI or a single managed child of this executable. */
#include "app.h"
#include "config.h"
#include "json.h"
#include "net.h"
#include "tools_remote.h"

#include <errno.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ipmitool/ipmi.h>
#include <ipmitool/ipmi_intf.h>
#include <ipmitool/ipmi_chassis.h>
#include <ipmitool/ipmi_dcmi.h>
#include <ipmitool/ipmi_fru.h>
#include <ipmitool/ipmi_lanp.h>
#include <ipmitool/ipmi_mc.h>
#include <ipmitool/ipmi_pef.h>
#include <ipmitool/ipmi_sdr.h>
#include <ipmitool/ipmi_sel.h>
#include <ipmitool/ipmi_sensor.h>
#include <ipmitool/ipmi_sol.h>
#include <ipmitool/log.h>

int verbose, csv_output; /* IPMItool library globals. Never enable verbose packet dumps. */

static const char usage[] =
    "usage: snajpagent ipmi [--dotdir DIR] [--config FILE] NAME COMMAND ...\n"
    "  power status | on | off | cycle | reset | soft\n"
    "  chassis status | poh | restart_cause | selftest | identify [SECONDS]\n"
    "  chassis bootparam get N | bootdev DEVICE [options=efiboot]\n"
    "  mc info | guid | selftest | getenables | watchdog get\n"
    "  sensor list | get SENSOR... | reading SENSOR...\n"
    "  sdr info | list [TYPE] | elist [TYPE] | type [TYPE] | entity ID | get SENSOR...\n"
    "  fru print [ID] | lan print [CHANNEL] | pef info | pef status\n"
    "  sel info | list [first|last N] | elist [first|last N] | get ID... | time get\n"
    "  dcmi discover | power reading | power get_limit | temp_reading | get_mc_id_string\n"
    "  sol info [CHANNEL] | activate | deactivate\n"
    "Configure [ipmi NAME] in a private INI file. Changes need control = true;\n"
    "interactive Serial-over-LAN needs sol = true. See snajpagent(1).\n";

enum permission { INVALID, INSPECT, CONTROL, CONSOLE };

static bool
number(const char *text, unsigned long max)
{
    if (!text || !*text || *text == '-' || *text == '+') return false;
    char *end;
    errno = 0;
    unsigned long n = strtoul(text, &end, 0);
    return !errno && !*end && n <= max;
}

/* Match whole words before opening any interface. No upstream argument
 * parser, file commands, exec, raw requests, redirect options or shell. */
static enum permission
operation(const char *cmd, int n, char **args)
{
    if (n < 1) return INVALID;
    const char *verb = args[0], *arg = n >= 2 ? args[1] : NULL;
    if (!strcmp(cmd, "power") && n == 1) {
        if (!strcmp(verb, "status")) return INSPECT;
        if (snag_string_in(verb, "on off cycle reset soft")) return CONTROL;
    } else if (!strcmp(cmd, "chassis")) {
        if (n == 1 && snag_string_in(verb, "status poh restart_cause selftest")) return INSPECT;
        if (!strcmp(verb, "identify") && (n == 1 || (n == 2 && number(arg, 255)))) return CONTROL;
        if (!strcmp(verb, "bootparam") && n == 3 && !strcmp(arg, "get") &&
            number(args[2], 7)) return INSPECT;
        if (!strcmp(verb, "bootdev") && (n == 2 || (n == 3 && !strcmp(args[2], "options=efiboot")))
            && snag_string_in(arg, "none pxe disk safe diag cdrom bios floppy remotecd"))
            return CONTROL;
    } else if (!strcmp(cmd, "mc")) {
        if (n == 1 && snag_string_in(verb, "info guid selftest getenables")) return INSPECT;
        if (n == 2 && !strcmp(verb, "watchdog") && !strcmp(arg, "get")) return INSPECT;
    } else if (!strcmp(cmd, "sensor")) {
        if ((n == 1 && !strcmp(verb, "list")) || (n > 1 && snag_string_in(verb, "get reading")))
            return INSPECT;
    } else if (!strcmp(cmd, "sdr")) {
        if ((n == 1 && !strcmp(verb, "info")) ||
            (n <= 2 && snag_string_in(verb, "list elist type")) ||
            (n == 2 && !strcmp(verb, "entity")) || (n > 1 && !strcmp(verb, "get"))) return INSPECT;
    } else if (!strcmp(cmd, "sel")) {
        if (n == 1 && !strcmp(verb, "info")) return INSPECT;
        if (snag_string_in(verb, "list elist") && (n == 1 || (n == 2 && number(arg, 65535)) ||
            (n == 3 && snag_string_in(arg, "first last") && number(args[2], 65535))))
            return INSPECT;
        if (!strcmp(verb, "time") && n == 2 && !strcmp(arg, "get")) return INSPECT;
        if (!strcmp(verb, "get") && n > 1) {
            for (int i = 1; i < n; ++i) if (!number(args[i], 65535)) return INVALID;
            return INSPECT;
        }
    } else if (snag_string_in(cmd, "fru lan") && !strcmp(verb, "print")) {
        if (n == 1 || (n == 2 && number(arg, !strcmp(cmd, "fru") ? 254 : 15))) return INSPECT;
    } else if (!strcmp(cmd, "pef") && n == 1 && snag_string_in(verb, "info status")) {
        return INSPECT;
    } else if (!strcmp(cmd, "dcmi")) {
        if (n == 1 && snag_string_in(verb, "discover temp_reading get_mc_id_string"))
            return INSPECT;
        if (n == 2 && !strcmp(verb, "power") && snag_string_in(arg, "reading get_limit"))
            return INSPECT;
    } else if (!strcmp(cmd, "sol")) {
        if (!strcmp(verb, "info") && (n == 1 || (n == 2 && number(arg, 15)))) return INSPECT;
        if (n == 1 && snag_string_in(verb, "activate deactivate")) return CONSOLE;
    }
    return INVALID;
}

static int
failure(const char *reason)
{
    fprintf(stderr, "snajpagent ipmi: %s\n", reason);
    return 1;
}

static int
run(const json_t *profile, const char *cmd, int n, char **args, char *password)
{
    static const struct ipmi_cmd commands[] = {
        {ipmi_power_main, "power", NULL}, {ipmi_chassis_main, "chassis", NULL},
        {ipmi_mc_main, "mc", NULL}, {ipmi_sensor_main, "sensor", NULL},
        {ipmi_sdr_main, "sdr", NULL}, {ipmi_fru_main, "fru", NULL},
        {ipmi_sel_main, "sel", NULL}, {ipmi_lanp_main, "lan", NULL},
        {ipmi_dcmi_main, "dcmi", NULL}, {ipmi_pef_main, "pef", NULL},
        {ipmi_sol_main, "sol", NULL}, {NULL, NULL, NULL}};
    const struct ipmi_cmd *action = commands;
    while (action->name && strcmp(action->name, cmd)) ++action;
    if (!action->func) return failure("unsupported command");
    const char *type = snag_json_string(profile, "interface");
    if (!type) type = "lanplus";
    bool local = !strcmp(type, "open"), legacy = !strcmp(type, "lan");
    if (strcmp(type, "lanplus") && !strcmp(cmd, "sol")) return failure("SOL requires lanplus");
    if (!local && (!password || !*password || strlen(password) > (legacy ? 16u : 20u)))
        return failure("missing or oversized password (lanplus: 20 bytes, lan: 16)");
    log_init("snajpagent ipmi", 0, 0);
    struct ipmi_intf *intf = ipmi_intf_load((char *)type);
    if (!intf) return failure("interface unavailable in this build");
    intf->my_addr = intf->target_addr = IPMI_BMC_SLAVE_ADDR;
    if (local) {
        intf->devnum = (int)json_integer_value(json_object_get(profile, "device"));
    } else {
        const char *priv = snag_json_string(profile, "privilege");
        const char *cipher = snag_json_string(profile, "cipher");
        int port = (int)json_integer_value(json_object_get(profile, "port"));
        ipmi_intf_session_set_hostname(intf, (char *)snag_json_string(profile, "host"));
        ipmi_intf_session_set_username(intf, (char *)snag_json_string(profile, "user"));
        ipmi_intf_session_set_password(intf, password);
        ipmi_intf_session_set_port(intf, port ? port : 623);
        ipmi_intf_session_set_privlvl(intf, priv && !strcmp(priv, "admin") ?
            IPMI_SESSION_PRIV_ADMIN : priv && !strcmp(priv, "operator") ?
            IPMI_SESSION_PRIV_OPERATOR : IPMI_SESSION_PRIV_USER);
        ipmi_intf_session_set_lookupbit(intf, 0x10);
        ipmi_intf_session_set_sol_escape_char(intf, '~');
        if (legacy) {
            fputs("IPMI 1.5 LAN: unencrypted; use an isolated management network.\n", stderr);
            ipmi_intf_session_set_authtype(intf, IPMI_SESSION_AUTHTYPE_MD5);
        } else {
            ipmi_intf_session_set_cipher_suite_id(intf, cipher && !strcmp(cipher, "3") ? 3 : 17);
        }
        snag_secret_clear(password, strlen(password));
    }
    int result = 1;
    if (intf->open(intf) < 0) failure("cannot open controller");
    else if (legacy && (!intf->session || intf->session->authtype != IPMI_SESSION_AUTHTYPE_MD5))
        failure("LAN requires per-message authentication");
    else if (!local && !legacy && (!intf->session ||
        intf->session->v2_data.session_state != LANPLUS_STATE_ACTIVE ||
        intf->session->v2_data.crypt_alg != IPMI_CRYPT_AES_CBC_128 ||
        intf->session->v2_data.auth_alg != intf->session->v2_data.requested_auth_alg ||
        intf->session->v2_data.integrity_alg != intf->session->v2_data.requested_integrity_alg))
        failure("controller did not establish the requested secure session");
    else result = action->func(intf, n, args) ? 1 : 0;
    if (intf->opened) intf->close(intf);
    snag_secret_clear(&intf->ssn_params, sizeof(intf->ssn_params));
    log_halt();
    return result;
}

int
snag_ipmi_main(int argc, char **argv, bool managed)
{
    const char *root = NULL, *path = NULL, *expected = NULL;
    if (managed) {
        if (argc < 6) return failure("incomplete managed request");
        root = argv[0];
        path = argv[1];
        expected = argv[2];
        argc -= 3;
        argv += 3;
    } else {
        while (argc > 1 && snag_string_in(argv[0], "--dotdir --config")) {
            if (!strcmp(argv[0], "--dotdir")) root = argv[1];
            else path = argv[1];
            argc -= 2;
            argv += 2;
        }
        if (argc == 1 && snag_string_in(argv[0], "--help -h help")) {
            fputs(usage, stdout);
            return 0;
        }
    }
    enum permission need = argc >= 3 ? operation(argv[1], argc - 2, argv + 2) : INVALID;
    if (need == INVALID) {
        fputs(usage, stderr);
        return 2;
    }
    if (need == CONSOLE && (managed || (!strcmp(argv[2], "activate") && !isatty(STDIN_FILENO))))
        return failure("SOL requires an operator terminal");
    struct snag_config config;
    snag_config_init(&config);
    char error[256] = "", digest[SNAG_SHA256_HEX_LEN + 1u];
    char *dotdir = snag_app_dotdir(root, error, sizeof(error)), *secret = NULL;
    char pipe_secret[IPMI_AUTHCODE_BUFFER_SIZE + 1u] = {0};
    int rc = 1;
    if (!dotdir || snag_config_remotes(&config, path, dotdir, error, sizeof(error)) < 0) {
        failure(*error ? error : "cannot read controller configuration");
        goto done;
    }
    const json_t *profile = json_object_get(config.ipmi, argv[0]);
    if (!snag_remote_allowed(&config, "ipmi") || !profile) {
        failure("IPMI disabled or unknown controller");
        goto done;
    }
    if (managed && (snag_json_digest(profile, digest) < 0 || strcmp(expected, digest))) {
        failure("controller profile changed; reload configuration");
        goto done;
    }
    if ((need == CONTROL && !json_is_true(json_object_get(profile, "control"))) ||
        (need == CONSOLE && !json_is_true(json_object_get(profile, "sol")))) {
        failure(need == CONTROL ? "control disabled for this controller" : "SOL disabled");
        goto done;
    }
    const char *source = snag_json_string(profile, "password");
    if (source && managed) {
        /* The owner sends exactly one NUL-terminated credential on a private pipe. */
#ifdef _WIN32
        if (_setmode(STDIN_FILENO, _O_BINARY) < 0) goto done;
#endif
        size_t used = 0u;
        do {
            ssize_t n = read(STDIN_FILENO, pipe_secret + used, sizeof(pipe_secret) - used);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) goto done;
            used += (size_t)n;
        } while (pipe_secret[used - 1u] != '\0');
    } else if (snag_ipmi_password(&config, profile, &secret) < 0) {
        failure("password unavailable; check the environment or private file");
        goto done;
    }
    if (snag_network_init() < 0) {
        failure("network initialization failed");
        goto done;
    }
    rc = run(profile, argv[1], argc - 2, argv + 2, managed ? pipe_secret : secret);
    snag_network_free();
done:
    snag_secret_bytes_free(secret);
    snag_secret_clear(pipe_secret, sizeof(pipe_secret));
    free(dotdir);
    snag_config_free(&config);
    return rc;
}

# SPDX-License-Identifier: GPL-2.0-only
"""Adapt the private, pinned IPMItool source tree for the Windows build."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])


def replace(name, start, end, new):
    file = root / name
    data = file.read_text()
    first = data.index(start)
    last = data.index(end, first + len(start)) if end else first + len(start)
    file.write_text(data[:first] + new + data[last:])


# WinSock declarations come from the forced config header. Keep them out of
# the general agent include path. Only edit the extracted Windows sources.
for pattern in ('lib/*.c', 'include/ipmitool/*.h', 'src/plugins/ipmi_intf.c',
                'src/plugins/lan*/*.[ch]'):
    for file in root.glob(pattern):
        data = file.read_bytes()
        updated = re.sub(rb'^#\s*include <(?:arpa/inet|netinet/in|sys/(?:socket|ioctl|select)|'
                         rb'netdb|ifaddrs|termios|syslog|poll)\.h>[^\n]*\n', b'', data, flags=re.M)
        if data != updated:
            file.write_bytes(updated)

# Preserve pointer-sized sockets. The library's open callback returns an int;
# callers only check success, never use that value as a native socket.
replace('include/ipmitool/ipmi_intf.h', '\tint fd;', None, '\tintptr_t fd;')
for name in ('src/plugins/ipmi_intf.c', 'src/plugins/lan/lan.c', 'src/plugins/lanplus/lanplus.c'):
    file = root / name
    data = file.read_text().replace('close(intf->fd);', 'closesocket(intf->fd);')
    data = data.replace('return intf->fd;', 'return 0;')
    file.write_text(data)
# getaddrinfo supplies both IPv4 and IPv6 addresses, including explicit scope IDs.
replace('src/plugins/ipmi_intf.c', 'if (rp->ai_family == AF_INET) {', 'closesocket(intf->fd);',
        'if (!connect(intf->fd, rp->ai_addr, (int)rp->ai_addrlen)) break;\n\t\t')
replace('src/plugins/lan/lan.c', 'int fd = open("/dev/urandom"', '\n}',
        'extern int lanplus_rand(uint8_t *, uint32_t);\n\treturn lanplus_rand(data, len);')

# No CLI file operations, daemon, password prompt or SEL clock setting.
replace('lib/helper.c', 'ipmi_open_file(const char * file, int rw)', '/* eval_ccode',
        'ipmi_open_file(const char *file, int rw) { return NULL; }\n\n')
replace('lib/ipmi_user.c', 'return (char*)getpass(password_prompt);', None, 'return NULL;')
replace('lib/ipmi_sel.c', 'ipmi_sel_set_time(struct ipmi_intf * intf, const char * time_string)',
        '\n}', 'ipmi_sel_set_time(struct ipmi_intf *intf, const char *s)\n{\n\treturn -1;')

replace('lib/ipmi_strings.c', 'int oem_info_list_load(oem_valstr_list_t **list)',
        '\n}', 'int oem_info_list_load(oem_valstr_list_t **list)\n{\n\treturn 0;')

# SOL is foreground only. Use the same console input and resize handling as the
# terminal UI. Winsock select cannot wait on a console handle.
sol = 'lib/ipmi_sol.c'
replace(sol, 'static struct termios _saved_tio;', 'static int            _disable_keepalive',
        '#include "windows_sol.h"\n')
replace(sol, 'void\nleave_raw_mode(void)', 'static void\nsendBreak', '')
replace(sol, 'static void\nsuspendSelf(', '\n}',
        'static void\nsuspendSelf(int unused)\n{\n\tfputs("Suspension unavailable\\n", stderr);')
replace(sol, 'FD_SET(0, &read_fds);', None, '')
replace(sol, 'retval = select(intf->fd + 1, &read_fds, NULL, NULL, &tv);', None,
        'retval = sol_wait(intf->fd, &read_fds);')
replace(sol, 'if (FD_ISSET(0, &read_fds))', None, 'if (retval == 2)')
replace(sol, 'numRead = read(fileno(stdin),', ';',
        'numRead = snag_term_input_read(&console, buffer, buffer_size);\n'
        '\t\t\t\tif (numRead < 0 && errno == EAGAIN) continue')

/*
 ============================================================================
 Name        : hev-config.c
 Author      : hev <r@hev.cc>
 Copyright   : Copyright (c) 2017 - 2024 hev
 Description : Config
 ============================================================================
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif
#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <hev-sys.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include <yaml.h>
#include <hev-socks5.h>
#include <hev-socks5-proto.h>

#include "hev-logger.h"
#include "hev-compat.h"
#include "hev-config.h"
#include "hev-config-const.h"

static unsigned int workers;
static int listen_ipv6_only;
static unsigned int listen_address_count;
static char listen_addresses[HEV_CONFIG_MAX_LISTEN_ADDRESSES][256];
static char listen_port[8];
static char udp_listen_address[256];
static char udp_public_address[2][256];
static char bind_address[2][256];
static char bind_address_base[256];
static char bind_address_family[2][256];
static char bind_interface[256];
static char auth_file[1024];
static char username[256];
static char password[256];
static char log_file[1024];
static char pid_file[1024];
static int udp_listen_port_beg;
static int udp_listen_port_mod;
static int task_stack_size;
static int udp_recv_buffer_size;
static int udp_copy_buffer_nums;
static int connect_timeout;
static int tcp_read_write_timeout;
static int udp_read_write_timeout;
static int udp_new_timeout;
static int limit_nofile;
static int log_level;
static int addr_family;
static unsigned int socket_mark;
static int tcp_fastopen;

static const char *
hev_config_scalar_value (yaml_node_t *node)
{
    const char *value = (const char *)node->data.scalar.value;

    if (YAML_PLAIN_SCALAR_STYLE == node->data.scalar.style &&
        (0 == strcasecmp (value, "null") || 0 == strcmp (value, "~") ||
         '\0' == value[0]))
        return "";

    return value;
}

static int
hev_config_parse_unsigned_value (const char *key, const char *value, int base,
                                 unsigned long max, unsigned long *result)
{
    unsigned long parsed;
    char *end;

    if ('\0' == value[0] || '-' == value[0])
        goto invalid;

    errno = 0;
    parsed = strtoul (value, &end, base);
    if (errno || end == value || '\0' != *end || parsed > max)
        goto invalid;

    *result = parsed;
    return 0;

invalid:
    fprintf (stderr, "Error: Invalid numeric value '%s' for '%s'\n", value,
             key);
    return -1;
}

static int
hev_config_parse_int_value (const char *key, const char *value, int *result)
{
    unsigned long parsed;

    if (hev_config_parse_unsigned_value (key, value, 10, INT_MAX, &parsed) < 0)
        return -1;

    *result = (int)parsed;
    return 0;
}

static int
hev_config_copy_value (char *dst, size_t dst_size, const char *value,
                       const char *key)
{
    size_t len = strlen (value);

    if (len >= dst_size) {
        fprintf (stderr, "Error: Value for '%s' is too long\n", key);
        return -1;
    }

    memcpy (dst, value, len);
    dst[len] = '\0';
    return 0;
}

static int
hev_config_parse_bool_value (const char *key, const char *value, int *result)
{
    if ('\0' == value[0] || 0 == strcasecmp (value, "false")) {
        *result = 0;
        return 0;
    }
    if (0 == strcasecmp (value, "true")) {
        *result = 1;
        return 0;
    }

    fprintf (stderr, "Error: Invalid boolean value '%s' for '%s'\n", value,
             key);
    return -1;
}

static int
hev_config_parse_udp_port_range (const char *value, unsigned int *beg,
                                 unsigned int *mod)
{
    unsigned long beg_ul;
    unsigned long end_ul;
    char *end;

    if ('\0' == value[0] || '-' == value[0])
        goto invalid;

    errno = 0;
    beg_ul = strtoul (value, &end, 10);
    if (errno || end == value)
        goto invalid;

    end_ul = beg_ul;
    if ('-' == *end) {
        const char *end_value = end + 1;
        char *tail;

        if ('\0' == end_value[0] || '-' == end_value[0])
            goto invalid;
        errno = 0;
        end_ul = strtoul (end_value, &tail, 10);
        if (errno || tail == end_value || '\0' != *tail)
            goto invalid;
    } else if ('\0' != *end) {
        goto invalid;
    }

    if (beg_ul > 65535 || end_ul > 65535 || beg_ul > end_ul ||
        (0 == beg_ul && beg_ul != end_ul))
        goto invalid;

    *beg = (unsigned int)beg_ul;
    *mod = (unsigned int)(end_ul - beg_ul + 1);
    return 0;

invalid:
    fprintf (stderr, "Error: Invalid main.udp-port value '%s'\n", value);
    return -1;
}

static int
hev_config_parse_listen_address_node (yaml_document_t *doc, yaml_node_t *node)
{
    if (!node)
        return -1;

    /* Support scalar for single address (backward compatible) */
    if (YAML_SCALAR_NODE == node->type) {
        if (listen_address_count >= HEV_CONFIG_MAX_LISTEN_ADDRESSES) {
            fprintf (stderr,
                     "Error: main.listen-address supports at most %d values\n",
                     HEV_CONFIG_MAX_LISTEN_ADDRESSES);
            return -1;
        }

        const char *value = hev_config_scalar_value (node);

        if ('\0' == value[0])
            return -1;
        if (hev_config_copy_value (listen_addresses[listen_address_count],
                                   sizeof (listen_addresses[0]), value,
                                   "main.listen-address") < 0)
            return -1;
        listen_address_count++;
        return 0;
    }

    /* Support sequence for multiple addresses */
    if (YAML_SEQUENCE_NODE == node->type) {
        yaml_node_item_t *item;
        for (item = node->data.sequence.items.start;
             item < node->data.sequence.items.top; item++) {
            yaml_node_t *val_node = yaml_document_get_node (doc, *item);
            if (!val_node || YAML_SCALAR_NODE != val_node->type)
                return -1;

            if (listen_address_count >= HEV_CONFIG_MAX_LISTEN_ADDRESSES) {
                fprintf (
                    stderr,
                    "Error: main.listen-address supports at most %d values\n",
                    HEV_CONFIG_MAX_LISTEN_ADDRESSES);
                return -1;
            }

            const char *value = hev_config_scalar_value (val_node);

            if ('\0' == value[0])
                return -1;
            if (hev_config_copy_value (listen_addresses[listen_address_count],
                                       sizeof (listen_addresses[0]), value,
                                       "main.listen-address") < 0)
                return -1;
            listen_address_count++;
        }
        if (listen_address_count == 0)
            return -1;
        return 0;
    }

    return -1;
}

static int
hev_config_parse_main (yaml_document_t *doc, yaml_node_t *base)
{
    yaml_node_pair_t *pair;
    const char *port = NULL;
    const char *mark = NULL;
    const char *tfso = NULL;
    const char *udp_addr = NULL;
    const char *udp_addr4 = NULL;
    const char *udp_addr6 = NULL;
    const char *udp_port = NULL;
    const char *bind_saddr = NULL;
    const char *bind_saddr4 = NULL;
    const char *bind_saddr6 = NULL;
    const char *bind_iface = NULL;
    const char *addr_type = NULL;

    if (!base || YAML_MAPPING_NODE != base->type)
        return -1;

    for (pair = base->data.mapping.pairs.start;
         pair < base->data.mapping.pairs.top; pair++) {
        yaml_node_t *node;
        const char *key, *value;

        if (!pair->key || !pair->value)
            continue;

        node = yaml_document_get_node (doc, pair->key);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;
        key = (const char *)node->data.scalar.value;

        node = yaml_document_get_node (doc, pair->value);
        if (!node)
            break;

        /* Handle listen-address - scalar (single) or sequence (multiple) */
        if (0 == strcmp (key, "listen-address")) {
            listen_address_count = 0;
            if (hev_config_parse_listen_address_node (doc, node) < 0)
                return -1;
            continue;
        }

        /* All other values must be scalars */
        if (YAML_SCALAR_NODE != node->type)
            break;
        value = hev_config_scalar_value (node);

        if (0 == strcmp (key, "workers")) {
            unsigned long parsed;

            if (hev_config_parse_unsigned_value (key, value, 10, UINT_MAX,
                                                 &parsed) < 0)
                return -1;
            workers = parsed;
        } else if (0 == strcmp (key, "port"))
            port = value;
        else if (0 == strcmp (key, "udp-port"))
            udp_port = value;
        else if (0 == strcmp (key, "udp-listen-address"))
            udp_addr = value;
        else if (0 == strcmp (key, "udp-public-address-v4"))
            udp_addr4 = value;
        else if (0 == strcmp (key, "udp-public-address-v6"))
            udp_addr6 = value;
        else if (0 == strcmp (key, "listen-ipv6-only")) {
            if (hev_config_parse_bool_value (key, value, &listen_ipv6_only) < 0)
                return -1;
        } else if (0 == strcmp (key, "bind-address"))
            bind_saddr = value;
        else if (0 == strcmp (key, "bind-address-v4"))
            bind_saddr4 = value;
        else if (0 == strcmp (key, "bind-address-v6"))
            bind_saddr6 = value;
        else if (0 == strcmp (key, "bind-interface"))
            bind_iface = value;
        else if (0 == strcmp (key, "domain-address-type"))
            addr_type = value;
        else if (0 == strcmp (key, "mark"))
            mark = value;
        else if (0 == strcmp (key, "tcp-fastopen"))
            tfso = value;
    }

    if (port && hev_config_copy_value (listen_port, sizeof (listen_port), port,
                                       "main.port") < 0)
        return -1;

    if (udp_port) {
        unsigned int beg = 0, mod = 0;

        if (hev_config_parse_udp_port_range (udp_port, &beg, &mod) < 0)
            return -1;

        udp_listen_port_beg = beg;
        udp_listen_port_mod = mod;
    }

    if (udp_addr &&
        hev_config_copy_value (udp_listen_address, sizeof (udp_listen_address),
                               udp_addr, "main.udp-listen-address") < 0)
        return -1;
    if (udp_addr4 && hev_config_copy_value (
                         udp_public_address[0], sizeof (udp_public_address[0]),
                         udp_addr4, "main.udp-public-address-v4") < 0)
        return -1;
    if (udp_addr6 && hev_config_copy_value (
                         udp_public_address[1], sizeof (udp_public_address[1]),
                         udp_addr6, "main.udp-public-address-v6") < 0)
        return -1;

    if (bind_saddr &&
        hev_config_copy_value (bind_address_base, sizeof (bind_address_base),
                               bind_saddr, "main.bind-address") < 0)
        return -1;
    if (bind_saddr4 &&
        hev_config_copy_value (bind_address_family[0],
                               sizeof (bind_address_family[0]), bind_saddr4,
                               "main.bind-address-v4") < 0)
        return -1;
    if (bind_saddr6 &&
        hev_config_copy_value (bind_address_family[1],
                               sizeof (bind_address_family[1]), bind_saddr6,
                               "main.bind-address-v6") < 0)
        return -1;

    if (bind_iface &&
        hev_config_copy_value (bind_interface, sizeof (bind_interface),
                               bind_iface, "main.bind-interface") < 0)
        return -1;

    if (addr_type) {
        if (0 == strcmp (addr_type, "ipv4"))
            addr_family = HEV_SOCKS5_ADDR_FAMILY_IPV4;
        else if (0 == strcmp (addr_type, "ipv6"))
            addr_family = HEV_SOCKS5_ADDR_FAMILY_IPV6;
        else if ('\0' == addr_type[0] || 0 == strcmp (addr_type, "unspec"))
            addr_family = HEV_SOCKS5_ADDR_FAMILY_UNSPEC;
        else {
            fprintf (stderr,
                     "Error: Invalid main.domain-address-type value '%s'\n",
                     addr_type);
            return -1;
        }
    }

    if (mark) {
        unsigned long parsed;

        if (hev_config_parse_unsigned_value ("main.mark", mark, 0, UINT_MAX,
                                             &parsed) < 0)
            return -1;
        socket_mark = parsed;
    }

    if (tfso && hev_config_parse_bool_value ("main.tcp-fastopen", tfso,
                                             &tcp_fastopen) < 0)
        return -1;

    return 0;
}

static int
hev_config_parse_auth (yaml_document_t *doc, yaml_node_t *base)
{
    yaml_node_pair_t *pair;
    const char *user = NULL, *pass = NULL, *file = NULL;

    if (!base || YAML_MAPPING_NODE != base->type)
        return -1;

    for (pair = base->data.mapping.pairs.start;
         pair < base->data.mapping.pairs.top; pair++) {
        yaml_node_t *node;
        const char *key, *value;

        if (!pair->key || !pair->value)
            continue;

        node = yaml_document_get_node (doc, pair->key);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;
        key = (const char *)node->data.scalar.value;

        node = yaml_document_get_node (doc, pair->value);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;
        value = hev_config_scalar_value (node);

        if (0 == strcmp (key, "username"))
            user = value;
        else if (0 == strcmp (key, "password"))
            pass = value;
        else if (0 == strcmp (key, "file"))
            file = value;
    }

    if ((user && strlen (user) >= sizeof (username)) ||
        (pass && strlen (pass) >= sizeof (password))) {
        fprintf (
            stderr,
            "Error: auth.username and auth.password are limited to 255 characters\n");
        return -1;
    }

    if (file && hev_config_copy_value (auth_file, sizeof (auth_file), file,
                                       "auth.file") < 0)
        return -1;
    if (user && hev_config_copy_value (username, sizeof (username), user,
                                       "auth.username") < 0)
        return -1;
    if (pass && hev_config_copy_value (password, sizeof (password), pass,
                                       "auth.password") < 0)
        return -1;

    return 0;
}

static int
hev_config_parse_log_level (const char *value, int *level)
{
    if ('\0' == value[0] || 0 == strcmp (value, "warn"))
        *level = HEV_LOGGER_WARN;
    else if (0 == strcmp (value, "debug"))
        *level = HEV_LOGGER_DEBUG;
    else if (0 == strcmp (value, "info"))
        *level = HEV_LOGGER_INFO;
    else if (0 == strcmp (value, "error"))
        *level = HEV_LOGGER_ERROR;
    else {
        fprintf (stderr, "Error: Invalid misc.log-level value '%s'\n", value);
        return -1;
    }

    return 0;
}

static int
hev_config_parse_misc (yaml_document_t *doc, yaml_node_t *base)
{
    yaml_node_pair_t *pair;
    int tcp_rw_timeout = -1;
    int udp_rw_timeout = -1;
    int udp_new_rw_timeout = -1;
    int rw_timeout = -1;

    if (!base || YAML_MAPPING_NODE != base->type)
        return -1;

    for (pair = base->data.mapping.pairs.start;
         pair < base->data.mapping.pairs.top; pair++) {
        yaml_node_t *node;
        const char *key, *value;

        if (!pair->key || !pair->value)
            continue;

        node = yaml_document_get_node (doc, pair->key);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;
        key = (const char *)node->data.scalar.value;

        node = yaml_document_get_node (doc, pair->value);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;
        value = hev_config_scalar_value (node);

        if (0 == strcmp (key, "task-stack-size")) {
            if (hev_config_parse_int_value (key, value, &task_stack_size) < 0)
                return -1;
        } else if (0 == strcmp (key, "udp-recv-buffer-size")) {
            if (hev_config_parse_int_value (key, value, &udp_recv_buffer_size) <
                0)
                return -1;
        } else if (0 == strcmp (key, "udp-copy-buffer-nums")) {
            if (hev_config_parse_int_value (key, value, &udp_copy_buffer_nums) <
                0)
                return -1;
        } else if (0 == strcmp (key, "connect-timeout")) {
            if (hev_config_parse_int_value (key, value, &connect_timeout) < 0)
                return -1;
        } else if (0 == strcmp (key, "read-write-timeout")) {
            if (hev_config_parse_int_value (key, value, &rw_timeout) < 0)
                return -1;
        } else if (0 == strcmp (key, "tcp-read-write-timeout")) {
            if (hev_config_parse_int_value (key, value, &tcp_rw_timeout) < 0)
                return -1;
        } else if (0 == strcmp (key, "udp-read-write-timeout")) {
            if (hev_config_parse_int_value (key, value, &udp_rw_timeout) < 0)
                return -1;
        } else if (0 == strcmp (key, "udp-new-timeout")) {
            if (hev_config_parse_int_value (key, value, &udp_new_rw_timeout) <
                0)
                return -1;
        } else if (0 == strcmp (key, "pid-file")) {
            if (hev_config_copy_value (pid_file, sizeof (pid_file), value,
                                       key) < 0)
                return -1;
        } else if (0 == strcmp (key, "log-file")) {
            if (hev_config_copy_value (log_file, sizeof (log_file), value,
                                       key) < 0)
                return -1;
        } else if (0 == strcmp (key, "log-level")) {
            if (hev_config_parse_log_level (value, &log_level) < 0)
                return -1;
        } else if (0 == strcmp (key, "limit-nofile")) {
            if (hev_config_parse_int_value (key, value, &limit_nofile) < 0)
                return -1;
        }
    }

    if (tcp_rw_timeout <= 0)
        tcp_rw_timeout = rw_timeout;
    if (udp_rw_timeout <= 0)
        udp_rw_timeout = rw_timeout;

    if (tcp_rw_timeout > 0)
        tcp_read_write_timeout = tcp_rw_timeout;
    if (udp_rw_timeout > 0)
        udp_read_write_timeout = udp_rw_timeout;
    if (udp_new_rw_timeout > 0)
        udp_new_timeout = udp_new_rw_timeout;

    return 0;
}

static int
hev_config_parse_doc (yaml_document_t *doc)
{
    yaml_node_t *root;
    yaml_node_pair_t *pair;

    root = yaml_document_get_root_node (doc);
    if (!root || YAML_MAPPING_NODE != root->type)
        return -1;

    for (pair = root->data.mapping.pairs.start;
         pair < root->data.mapping.pairs.top; pair++) {
        yaml_node_t *node;
        const char *key;
        int res = 0;

        if (!pair->key || !pair->value)
            continue;

        node = yaml_document_get_node (doc, pair->key);
        if (!node || YAML_SCALAR_NODE != node->type)
            break;

        key = (const char *)node->data.scalar.value;
        node = yaml_document_get_node (doc, pair->value);

        if (0 == strcmp (key, "main"))
            res = hev_config_parse_main (doc, node);
        else if (0 == strcmp (key, "auth"))
            res = hev_config_parse_auth (doc, node);
        else if (0 == strcmp (key, "misc"))
            res = hev_config_parse_misc (doc, node);

        if (res < 0)
            return -1;
    }

    return 0;
}

static int
hev_config_bind_literal_family (const char *value)
{
    struct in_addr addr4;

    if (strchr (value, ':'))
        return AF_INET6;
    if (inet_pton (AF_INET, value, &addr4) == 1)
        return AF_INET;

    return AF_UNSPEC;
}

static int
hev_config_resolve_bind_addresses (void)
{
    int base_family;
    int i;

    base_family = AF_UNSPEC;
    if ('\0' != bind_address_base[0])
        base_family = hev_config_bind_literal_family (bind_address_base);

    for (i = 0; i < 2; i++) {
        const char *value = bind_address_family[i];
        int family = (i == 0) ? AF_INET : AF_INET6;

        if ('\0' == value[0]) {
            if (base_family != AF_UNSPEC && base_family != family)
                value = "";
            else
                value = bind_address_base;
        }

        memset (bind_address[i], 0, sizeof (bind_address[i]));
        if ('\0' != value[0] &&
            hev_config_copy_value (bind_address[i], sizeof (bind_address[i]),
                                   value, "main.bind-address") < 0)
            return -1;
    }

    return 0;
}

static int
hev_config_validate (void)
{
    long long min_task_stack_size;

    if (hev_config_resolve_bind_addresses () < 0)
        return -1;

    if (udp_copy_buffer_nums <= 0) {
        fprintf (
            stderr,
            "Error: misc.udp-copy-buffer-nums must be greater than zero\n");
        return -1;
    }

    min_task_stack_size = TASK_STACK_SIZE;
#ifdef _WIN32
    min_task_stack_size += 8192;
#endif
    min_task_stack_size += (long long)UDP_BUF_SIZE * 2 * udp_copy_buffer_nums;
    if (min_task_stack_size > INT_MAX) {
        fprintf (
            stderr,
            "Error: misc.udp-copy-buffer-nums requires too much task stack\n");
        return -1;
    }

    if (task_stack_size < min_task_stack_size)
        task_stack_size = (int)min_task_stack_size;

    if (!workers) {
        fprintf (
            stderr,
            "Error: Required setting 'main.workers' not found in config\n");
        return -1;
    }

    if ('\0' == listen_port[0]) {
        fprintf (stderr,
                 "Error: Required setting 'main.port' not found in config\n");
        return -1;
    }

    if (listen_address_count == 0) {
        fprintf (
            stderr,
            "Error: Required setting 'main.listen-address' not found in config\n");
        return -1;
    }

    if ('\0' == auth_file[0] &&
        ('\0' == username[0]) != ('\0' == password[0])) {
        fprintf (
            stderr,
            "Error: auth.username and auth.password must be set together\n");
        return -1;
    }

    return 0;
}

static int
hev_config_parse_file (const char *path)
{
    yaml_parser_t parser;
    yaml_document_t doc;
    FILE *fp;
    int res = -1;

    if (!yaml_parser_initialize (&parser))
        goto exit;

    fp = fopen (path, "r");
    if (!fp) {
        fprintf (stderr, "Error: Failed to open config file '%s': %s\n", path,
                 strerror (errno));
        goto exit_free_parser;
    }

    yaml_parser_set_input_file (&parser, fp);
    if (!yaml_parser_load (&parser, &doc)) {
        fprintf (stderr, "Error: Failed to parse YAML in config file '%s'\n",
                 path);
        goto exit_close_fp;
    }

    res = hev_config_parse_doc (&doc);
    yaml_document_delete (&doc);

exit_close_fp:
    fclose (fp);
exit_free_parser:
    yaml_parser_delete (&parser);
exit:
    return res;
}

static const char *
hev_config_derive_confd_path (const char *config_path, char *buf,
                              size_t buf_size)
{
    const char *dot;
    size_t base_len;

    dot = strrchr (config_path, '.');
    if (dot &&
        (0 == strcasecmp (dot, ".yml") || 0 == strcasecmp (dot, ".yaml")))
        base_len = dot - config_path;
    else
        base_len = strlen (config_path);

    if (snprintf (buf, buf_size, "%.*s.d", (int)base_len, config_path) >=
        (int)buf_size)
        return NULL;

    return buf;
}

static int
hev_config_compare_files (const void *a, const void *b)
{
    const char *const *pa = a;
    const char *const *pb = b;

    return strcmp (*pa, *pb);
}

static char *
hev_config_strdup (const char *str)
{
    size_t len = strlen (str) + 1;
    char *copy = malloc (len);

    if (copy)
        memcpy (copy, str, len);

    return copy;
}

static int
hev_config_append_file (char ***files, size_t *files_count, const char *path)
{
    char **tmp;
    char *copy;

    copy = hev_config_strdup (path);
    if (!copy)
        return -1;

    tmp = realloc (*files, (*files_count + 1) * sizeof (**files));
    if (!tmp) {
        free (copy);
        return -1;
    }

    *files = tmp;
    (*files)[(*files_count)++] = copy;

    return 0;
}

static int
hev_config_confd_candidate (const char *confd_path, const char *name,
                            char *full, size_t full_size)
{
    const char *dot;

    if ('.' == name[0])
        return 0;

    dot = strrchr (name, '.');
    if (!dot ||
        (0 != strcasecmp (dot, ".yml") && 0 != strcasecmp (dot, ".yaml")))
        return 0;

    if (snprintf (full, full_size, "%s/%s", confd_path, name) >= (int)full_size)
        return 0;

    return 1;
}

static int
hev_config_parse_confd (const char *confd_path)
{
    char **files = NULL;
    size_t files_count = 0;
    size_t i;
    int scan_res = 0;
    int res = -1;

#ifdef _WIN32
    WIN32_FIND_DATAA find_data;
    char pattern[4096];
    HANDLE find;

    if (snprintf (pattern, sizeof (pattern), "%s/*", confd_path) >=
        (int)sizeof (pattern))
        return -1;

    find = FindFirstFileA (pattern, &find_data);
    if (find == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError ();

        if (ERROR_FILE_NOT_FOUND == err || ERROR_PATH_NOT_FOUND == err)
            return 0;

        fprintf (stderr, "Error: Failed to open conf.d directory '%s': %lu\n",
                 confd_path, (unsigned long)err);
        return -1;
    }

    do {
        const char *name = find_data.cFileName;
        char full[4096];

        if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;

        if (!hev_config_confd_candidate (confd_path, name, full, sizeof (full)))
            continue;

        if (hev_config_append_file (&files, &files_count, full) < 0) {
            scan_res = -1;
            break;
        }
    } while (FindNextFileA (find, &find_data));

    FindClose (find);
#else
    struct dirent *entry;
    DIR *dir;

    dir = opendir (confd_path);
    if (!dir) {
        if (ENOENT == errno)
            return 0;
        fprintf (stderr, "Error: Failed to open conf.d directory '%s': %s\n",
                 confd_path, strerror (errno));
        return -1;
    }

    while ((entry = readdir (dir))) {
        const char *name = entry->d_name;
        struct stat st;
        char full[4096];

        if (!hev_config_confd_candidate (confd_path, name, full, sizeof (full)))
            continue;

        if (stat (full, &st) < 0 || !S_ISREG (st.st_mode))
            continue;

        if (hev_config_append_file (&files, &files_count, full) < 0) {
            scan_res = -1;
            break;
        }
    }

    closedir (dir);
#endif

    if (scan_res < 0)
        goto out;

    if (files_count == 0) {
        res = 0;
        goto out;
    }

    qsort (files, files_count, sizeof (*files), hev_config_compare_files);

    for (i = 0; i < files_count; i++) {
        if (hev_config_parse_file (files[i]) < 0)
            goto out;
    }

    res = 0;

out:
    for (i = 0; i < files_count; i++)
        free (files[i]);
    free (files);
    return res;
}

static void
hev_config_reset (void)
{
    workers = 0;
    listen_ipv6_only = 0;
    udp_listen_port_beg = 0;
    udp_listen_port_mod = 0;
    task_stack_size = 0;
    udp_recv_buffer_size = 524288;
    udp_copy_buffer_nums = 10;
    connect_timeout = 10000;
    tcp_read_write_timeout = 300000;
    udp_read_write_timeout = 60000;
    udp_new_timeout = 10000;
    limit_nofile = 65535;
    log_level = HEV_LOGGER_WARN;
    addr_family = HEV_SOCKS5_ADDR_FAMILY_UNSPEC;
    socket_mark = 0;
    tcp_fastopen = 0;

    listen_address_count = 0;
    memset (listen_addresses, 0, sizeof (listen_addresses));
    memset (listen_port, 0, sizeof (listen_port));
    memset (udp_listen_address, 0, sizeof (udp_listen_address));
    memset (udp_public_address, 0, sizeof (udp_public_address));
    memset (bind_address, 0, sizeof (bind_address));
    memset (bind_address_base, 0, sizeof (bind_address_base));
    memset (bind_address_family, 0, sizeof (bind_address_family));
    memset (bind_interface, 0, sizeof (bind_interface));
    memset (auth_file, 0, sizeof (auth_file));
    memset (username, 0, sizeof (username));
    memset (password, 0, sizeof (password));
    memset (log_file, 0, sizeof (log_file));
    memset (pid_file, 0, sizeof (pid_file));
}

int
hev_config_init_from_file_with_confd (const char *config_path,
                                      const char *confd_path)
{
    char derived[4096];

    hev_config_reset ();

    if (hev_config_parse_file (config_path) < 0)
        return -1;

    if (!confd_path) {
        confd_path = hev_config_derive_confd_path (config_path, derived,
                                                   sizeof (derived));
        if (!confd_path)
            return -1;
    }

    if (hev_config_parse_confd (confd_path) < 0)
        return -1;

    return hev_config_validate ();
}

int
hev_config_init_from_file (const char *path)
{
    return hev_config_init_from_file_with_confd (path, NULL);
}

int
hev_config_init_from_str (const unsigned char *config_str,
                          unsigned int config_len)
{
    yaml_parser_t parser;
    yaml_document_t doc;
    int res = -1;

    hev_config_reset ();

    if (!yaml_parser_initialize (&parser))
        goto exit;

    yaml_parser_set_input_string (&parser, config_str, config_len);
    if (!yaml_parser_load (&parser, &doc)) {
        fprintf (stderr, "Error: Failed to parse config string\n");
        goto exit_free_parser;
    }

    res = hev_config_parse_doc (&doc);
    yaml_document_delete (&doc);

exit_free_parser:
    yaml_parser_delete (&parser);
exit:
    if (res < 0)
        return -1;
    return hev_config_validate ();
}

unsigned int
hev_config_get_workers (void)
{
    return workers;
}

const char *
hev_config_get_listen_address (unsigned int *count)
{
    if (count)
        *count = listen_address_count;
    return listen_addresses[0];
}

const char *
hev_config_get_listen_address_at (unsigned int index)
{
    if (index >= listen_address_count)
        return NULL;
    return listen_addresses[index];
}

const char *
hev_config_get_listen_port (void)
{
    return listen_port;
}

const char *
hev_config_get_udp_listen_address (void)
{
    if ('\0' == udp_listen_address[0])
        return NULL;

    return udp_listen_address;
}

int
hev_config_get_udp_listen_port_range (int *beg, int *num)
{
    static atomic_uint inc;
    unsigned int cur;

    *beg = udp_listen_port_beg;
    *num = udp_listen_port_mod;

    if (udp_listen_port_mod <= 1)
        return 0;

    cur = atomic_fetch_add_explicit (&inc, 1, memory_order_relaxed);
    return cur % udp_listen_port_mod;
}

const char *
hev_config_get_udp_public_address (int family)
{
    int idx = family == AF_INET6;

    if ('\0' == udp_public_address[idx][0])
        return NULL;

    return udp_public_address[idx];
}

int
hev_config_get_listen_ipv6_only (void)
{
    return listen_ipv6_only;
}

const char *
hev_config_get_bind_address (int family)
{
    int idx = family == AF_INET6;

    if ('\0' == bind_address[idx][0])
        return NULL;

    return bind_address[idx];
}

const char *
hev_config_get_bind_interface (void)
{
    if ('\0' == bind_interface[0])
        return NULL;

    return bind_interface;
}

int
hev_config_get_address_family (void)
{
    return addr_family;
}

unsigned int
hev_config_get_socket_mark (void)
{
    return socket_mark;
}

int
hev_config_get_tcp_fastopen (void)
{
    return tcp_fastopen;
}

const char *
hev_config_get_auth_file (void)
{
    if ('\0' == auth_file[0])
        return NULL;

    return auth_file;
}

const char *
hev_config_get_auth_username (void)
{
    if ('\0' == username[0])
        return NULL;

    return username;
}

const char *
hev_config_get_auth_password (void)
{
    if ('\0' == password[0])
        return NULL;

    return password;
}

int
hev_config_get_misc_task_stack_size (void)
{
    return task_stack_size;
}

int
hev_config_get_misc_udp_recv_buffer_size (void)
{
    return udp_recv_buffer_size;
}

int
hev_config_get_misc_udp_copy_buffer_nums (void)
{
    return udp_copy_buffer_nums;
}

int
hev_config_get_misc_connect_timeout (void)
{
    return connect_timeout;
}

int
hev_config_get_misc_tcp_read_write_timeout (void)
{
    return tcp_read_write_timeout;
}

int
hev_config_get_misc_udp_read_write_timeout (void)
{
    return udp_read_write_timeout;
}

int
hev_config_get_misc_udp_new_timeout (void)
{
    return udp_new_timeout;
}

int
hev_config_get_misc_limit_nofile (void)
{
    return limit_nofile;
}

const char *
hev_config_get_misc_pid_file (void)
{
    if ('\0' == pid_file[0])
        return NULL;

    return pid_file;
}

const char *
hev_config_get_misc_log_file (void)
{
    if ('\0' == log_file[0])
        return NULL;
    if (0 == strcmp (log_file, "null"))
        return NULL;

    return log_file;
}

int
hev_config_get_misc_log_level (void)
{
    return log_level;
}

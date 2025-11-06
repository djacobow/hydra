#include <ctype.h>
#include <gio/gio.h>
#include <glib.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include "hex_formatters.h"

// if this is not set, under high load the server may
// reject incoming connections if they pile up
const uint32_t BACKLOG_SOCKETS = 30;

typedef struct args_s {
  guint    quiet_mask;
  gchar*   port_filename;
  gboolean self_assign;
  gint     self_count;
  gint     control_channel;
  gint     start_port;
} args_t;

args_t args = {0};

typedef struct one_pair_t {
    int port_a;
    int port_b;
    GSocketService *Port_A_server;
    GSocketService *Port_B_server;
    GList *Port_A_clients;
    GList *Port_B_clients;
    bool block_A2B;
    bool block_B2A;
    bool is_control_channel;
    bool quiet;
    int index;
} one_pair_t;

typedef struct client_s {
    GSocketConnection *client_conn;
    GIOChannel *channel;
    gboolean is_Port_B;
    one_pair_t *parent;
} client_t;

typedef struct hydra_mgr_s {
    GList *servers;  // list of one_pair_t
    int start_port;
    int num_servers;
    int Port_B_offset;
} hydra_mgr_t;

const uint32_t bind_attempts   = 3;
const uint32_t bind_fail_delay = 10;

hydra_mgr_t ctx;

static const char *hydra_port_str(client_t *client) {
    static char num_port_str[14];

    if (client->is_Port_B) {
      snprintf(num_port_str, sizeof(num_port_str), "Port_B(%04u)",client->parent->port_b);
    } else {
      snprintf(num_port_str, sizeof(num_port_str), "Port_A(%04u)",client->parent->port_a);
    }
    return num_port_str;
}

void hydra_close_client(client_t *client) {
    g_warning ("Closing %s client", hydra_port_str(client));

    // remove client from list.
    if (client->is_Port_B) {
        client->parent->Port_A_clients = g_list_remove(client->parent->Port_A_clients, client);
    }
    else {
        client->parent->Port_B_clients = g_list_remove(client->parent->Port_B_clients, client);
    }

    // kill client
    g_io_channel_shutdown(client->channel, TRUE, NULL);
    g_io_channel_unref(client->channel);
    g_object_unref(client->client_conn);
    free(client);
}

void hydra_set_control_channel(gint channel) {
    if (channel >= 0) {
        uint32_t total_ports = g_list_length(ctx.servers);
        if (channel < (gint)total_ports) {
            one_pair_t *server = g_list_nth_data(ctx.servers, channel);
            g_print("Setting port index %u [%d,%d] as control channel.\n",
                channel,
                server->port_a, server->port_b);
            server->is_control_channel = true;
        } else {
            g_error("No such port index %u for control channel; only %u ports",
                channel, total_ports);
        }
    }
}

void block_status_printer(gpointer data, gpointer ctx) {
    (void)ctx;
    one_pair_t *r = (one_pair_t *)data;
    g_print("    index %u [%d,%d]: %s%s%s%s\n",
        r->index,
        r->port_a,r->port_b,
        r->block_A2B ? "P2A_blocked " : "",
        r->block_B2A ? "A2P_blocked " : "",
        r->is_control_channel ? "control_channel " : "",
        r->quiet ? "quiet " : ""
    );
}

gboolean set_or_clear(gboolean *b, gboolean set, gboolean clr) {
   *b = *b || set;
   *b = *b && ~clr;
   return *b;
}

typedef enum {
   ctrl_nothing,
   ctrl_block,
   ctrl_unblock,
   ctrl_quiet,
   ctrl_unquiet,
   ctrl_status,
   ctrl_exit,
   ctrl_handler_cmd_e_MAX
}  ctrl_handler_cmd_e;

const char *get_ctrl_handler_cmd_e_str(ctrl_handler_cmd_e v) {
  const char *strs[] = {
    "nothing",
    "block",
    "unblock",
    "quiet",
    "unquiet",
    "status",
    "exit",
  };
  if ((v >= 0) && (v < ctrl_handler_cmd_e_MAX)) {
    return strs[v];
  }
  return "invalid cmd value";
}

typedef struct {
    const char *str;
    ctrl_handler_cmd_e type;
} ctrl_handler_cmd_info_t;

const ctrl_handler_cmd_info_t cmd_infos[] = {
    { "block",   ctrl_block   },
    { "unblock", ctrl_unblock },
    { "quiet",   ctrl_quiet   },
    { "unquiet", ctrl_unquiet },
    { "status",  ctrl_status  },
    { "exit",    ctrl_exit    },
};

ctrl_handler_cmd_e ctrl_handler_get_command(const char *line, const char **num_start) {
    const uint32_t cmd_count = sizeof(cmd_infos) / sizeof(cmd_infos[0]);
    for (uint32_t i=0; i<cmd_count; i++) {
        if (strstr(line, cmd_infos[i].str) == line) {
            *num_start = line + strlen(cmd_infos[i].str);
            return cmd_infos[i].type;
        } 
    }    
    return ctrl_nothing;

}
gboolean hydra_control_handler(GIOChannel *source, client_t *client) {
    GError *error = NULL;

    gchar *line;
    gsize len;
    GIOStatus ret = g_io_channel_read_line(source, &line, &len, NULL, &error);
    if (ret == G_IO_STATUS_ERROR) {
        g_warning("Error reading line from %s: %s",
            hydra_port_str(client), error->message);
        hydra_close_client(client);
        g_error_free(error); error = NULL;
        return FALSE;
    }
    if (!line) {
        return FALSE;
    }

    const char *num_start = 0;
    ctrl_handler_cmd_e cmd = ctrl_handler_get_command(line, &num_start);
    one_pair_t *server = 0;
    if (num_start && (cmd != ctrl_status)) {
        uint32_t block_port_idx = strtoul(num_start, NULL, 0);
        uint32_t total_ports = g_list_length(ctx.servers);
        if (block_port_idx < total_ports) {
            server = g_list_nth_data(ctx.servers, block_port_idx);
        } else {
            g_error("Port number %u exceeds number of ports %u",
                block_port_idx, total_ports);
            return FALSE;
        }
    }

    bool is_A2B     = (strstr(line, "A2B") != NULL);
    bool is_B2A     = (strstr(line, "B2A") != NULL);
    bool is_both    = !is_A2B && !is_B2A;

    switch (cmd) {
        case ctrl_block:
            if (is_A2B || is_both) server->block_A2B = true;
            if (is_B2A || is_both) server->block_B2A = true;
            break; 
        case ctrl_unblock:
            if (is_A2B || is_both) server->block_A2B = false;
            if (is_B2A || is_both) server->block_B2A = false;
            break; 
        case ctrl_quiet:
            server->quiet = true;
            break; 
        case ctrl_unquiet:
            server->quiet = false;
            break; 
        case ctrl_status:
            g_print("Port status\n");
            g_list_foreach(ctx.servers, block_status_printer, NULL);
            break;
        case ctrl_exit:
            g_print("Exiting by command!\n");
            exit(0);
            break;
        default:
            break;
    }
    if (server) {
        g_print("Command: %s %s ports [%d,%d]\n",
            get_ctrl_handler_cmd_e_str(cmd),
            is_both ? "both directions" : (is_A2B ? "Port_A => Port_B" : "Port_B => Port_A"),
            server->port_a, server->port_b);
    } else {
        g_print("Command: %s\n", get_ctrl_handler_cmd_e_str(cmd));
    }
    
    g_free(line); 
    return TRUE;
}

gboolean hydra_handle_read(GIOChannel *source,
    GIOCondition cond, gpointer data) {
    (void)cond;

    client_t *client = (client_t*)data;
    GError *error = NULL;
    char buf[4096];
    size_t bytes_read = 0;

    if (client->parent->is_control_channel) {
        return hydra_control_handler(source, client);
    }

    GIOStatus ret = g_io_channel_read_chars(source, buf, sizeof(buf),
        &bytes_read, &error);
    if (ret == G_IO_STATUS_ERROR) {
        g_warning ("Error reading from %s: %s",
            hydra_port_str(client), error->message);

        hydra_close_client(client);
        return FALSE;
    }

    // if client is closed..
    if (ret == G_IO_STATUS_EOF) {
        hydra_close_client(client);
        return FALSE;
    }

    // debug trace
    if (!client->parent->quiet) {
        const uint32_t row_count = 1 + bytes_read / 16;
        char hexstr[2*16 + 3 + 1];
        char ascstr[1*16 + 1];
        uint32_t row = 0;
        uint32_t bytes_printed = 0;
        while (row < row_count) {
            uint32_t row_len = bytes_read - bytes_printed;
            if (row_len > 16) {
                row_len = 16;
            }
            bin_to_hexdump16(buf + 16 * row, row_len, hexstr, ascstr);
            g_debug("%12s: %-35s  %-16s", hydra_port_str(client), hexstr, ascstr);
            row++;
            bytes_printed += row_len;
        }
    }

    // forward to other sockets
    GList *ptr;
    bool block = false;
    if (client->is_Port_B) {
        block = client->parent->block_B2A;
        ptr = client->parent->Port_A_clients;
    } else {
        block = client->parent->block_A2B;
        ptr = client->parent->Port_B_clients;
    }

    if (!ptr) {
        g_warning ("Dropping %"PRId64" bytes from %s, no clients to send to",
            (int64_t)bytes_read, hydra_port_str(client));
    }

    if (block) {
        g_print("Dropping %"PRId64" bytes from %s, because intentional blocking\n",
            (int64_t)bytes_read, hydra_port_str(client));
        return TRUE;
    }

    // write to other side
    for (; ptr; ptr = g_list_next(ptr)) {
        client_t *c = (client_t *)ptr->data;
        size_t bytes_written = 0;
        GIOStatus ret = g_io_channel_write_chars(c->channel, buf, bytes_read,
            &bytes_written, &error);
        if (ret == G_IO_STATUS_ERROR) {
            g_warning ("Error writing to %s: %s",
                hydra_port_str(client), error->message);
        } else if (bytes_written != bytes_read) {
            g_warning ("Error writing %"PRId64" bytes to %s, only %"PRId64" written",
                (int64_t)bytes_read, hydra_port_str(client), (int64_t)bytes_written);
        }
        g_io_channel_flush(c->channel, NULL);
    }

    return TRUE;
}


gboolean hydra_new_connection(one_pair_t *r,
    GSocketConnection *connection, gboolean Port_B_conn) {
    client_t *client = malloc(sizeof(client_t));
    memset(client, 0, sizeof(client_t));
    client->client_conn = connection;
    client->is_Port_B = Port_B_conn;
    client->parent = r;

    GSocketAddress *sockaddr = g_socket_connection_get_remote_address(connection, NULL);
    GInetAddress *addr = g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(sockaddr));
    guint16 port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(sockaddr));

    g_info("New Connection on %s port from %s:%d",
        hydra_port_str(client), g_inet_address_to_string(addr), port);

    GSocket *socket = g_socket_connection_get_socket(connection);
    gint fd = g_socket_get_fd(socket);
    client->channel = g_io_channel_unix_new(fd);

    // set encoding
    g_io_channel_set_encoding (client->channel, NULL, NULL);

    // ref the connection to prevent closure
    g_object_ref(connection);

    // add watch
    g_io_add_watch(client->channel, G_IO_IN, (GIOFunc) hydra_handle_read, client);

    if (Port_B_conn) {
        r->Port_B_clients = g_list_append(r->Port_B_clients, client);
    } else {
        r->Port_A_clients = g_list_append(r->Port_A_clients, client);
    }

    return TRUE;
}


gboolean hydra_new_Port_A_connection(
    GSocketService *service,
    GSocketConnection *connection,
    GObject *source_object,
    gpointer user_data) {
    (void)service;
    (void)source_object;
    one_pair_t *r = (one_pair_t*)user_data;
    return hydra_new_connection(r, connection, FALSE);
}

gboolean hydra_new_Port_B_connection(
    GSocketService *service,
    GSocketConnection *connection,
    GObject *source_object,
    gpointer user_data) {
    (void)service;
    (void)source_object;
    one_pair_t *r = (one_pair_t*)user_data;
    return hydra_new_connection(r, connection, TRUE);
}

int hydra_init_port(one_pair_t *r, bool is_B, int port) {
    const char *who = is_B ? "Port_B" : "Port_A";

    GSocketService *gss = g_socket_service_new();
    if (!gss) {
        g_warning("Could not create socket service for %s/%u", who, port);
        return 0;
    }    

    if (is_B) {
        r->Port_B_server = gss;
    } else {
        r->Port_A_server = gss;
    }

    g_socket_listener_set_backlog(G_SOCKET_LISTENER(gss), BACKLOG_SOCKETS);

    GInetAddress *address = g_inet_address_new_any(G_SOCKET_FAMILY_IPV4);
    if (!address) {
        g_warning("Could not create \"any\" address while preparing %s/%u",
            who, port);
        return 0;
    }

    GSocketAddress *socket_address = g_inet_socket_address_new(address, port);
    if (!socket_address) {
        g_warning("Could not create socket address while preparing %s/%u",
            who, port);
        g_object_unref(address);
        return 0;
    }

    g_object_unref(address);

    GError *error = NULL;

    GSocket *gs = g_socket_new(
        g_socket_address_get_family(socket_address),
        G_SOCKET_TYPE_STREAM,
        G_SOCKET_PROTOCOL_TCP,
        &error
    );
    if (!gs) {
        g_warning("Could not create socket for listener for %s/%u because \"%s\"",
            who, port, error->message);
        g_object_unref(socket_address);
        return 0;
    }

    if (!g_socket_set_option(gs, SOL_SOCKET, SO_REUSEPORT, true, &error)) {
        g_warning("Could not set SO_REUSEPORT option on socket %s/%u because \"%s\"",
            who, port, error->message);
        g_error_free(error); error = NULL;
        g_object_unref(socket_address);
        return 0;
    }
    if (!g_socket_set_option(gs, SOL_SOCKET, SO_REUSEADDR, true, &error)) {
        g_warning("Could not set SO_REUSEADDR option on socket %s/%u because \"%s\"",
            who, port, error->message);
        g_error_free(error); error = NULL;
        g_object_unref(socket_address);
        return 0;
    }

    uint32_t attempts = bind_attempts;
    while (attempts--) {
        if (g_socket_bind(gs, socket_address, TRUE, &error)) {
            break;
        } else {
            g_warning("Could not bind address for %s/%u because \"%s\"",
                who, port, error->message);
            g_error_free(error); error = NULL;
            if (!attempts) {
                return 0;
            }
            g_warning("Sleeping for %u seconds. Maybe the port will become available.",
                bind_fail_delay);
            sleep(bind_fail_delay);
        }
    } 

    if (!port) {
        GSocketAddress *local_addr = g_socket_get_local_address(gs, &error);
        if (!local_addr) {
            g_warning("Could get local address for %s/%u because \"%s\"",
                who, port, error->message);
            g_error_free(error); error = NULL;
        }
        port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(local_addr));
    }

    if (!g_socket_listen(gs, &error)) {
        g_warning("Could not set socket to listen for %s/%u because \"%s\"",
            who, port, error->message);
        g_error_free(error); error = NULL;
        return 0;
    }

    g_object_unref(socket_address);

    if (!g_socket_listener_add_socket(
        G_SOCKET_LISTENER(gss),
        gs,
        NULL,
        &error)) {
        g_warning("Could not add listener for %s/%u because \"%s\"",
            who, port, error->message);
        g_error_free(error); error = NULL;
        return 0;
    }

    g_socket_service_start(gss);

    GCallback cb = is_B ?  G_CALLBACK(hydra_new_Port_B_connection) :
            G_CALLBACK(hydra_new_Port_A_connection);

    int id = g_signal_connect(gss, "incoming", cb, r);
    if (!id) {
        g_warning("Could not connect handler cb for for %s/%u", who, port);
        return false;
    }
    return port;
}


static one_pair_t *hydra_init_server(int port, int Port_B_offset) {

    one_pair_t *r = malloc(sizeof(one_pair_t));
    memset(r, 0, sizeof(one_pair_t));

    int actual_Port_A_port = hydra_init_port(r, false, port);
    int actual_Port_B_port = hydra_init_port(r, true,  port + Port_B_offset);

    if (!actual_Port_A_port || !actual_Port_B_port) {
        g_warning("There were problems setting up port pair [%u/%u]",
            actual_Port_A_port ? actual_Port_A_port : port,
            actual_Port_B_port ? actual_Port_B_port : port + Port_B_offset);
    }

    r->port_a = actual_Port_A_port;
    r->port_b = actual_Port_B_port;
    return r;
}


void pair_list_catter(gpointer data, gpointer ctx) {
    gchar *str   = (gchar *)ctx;
    one_pair_t *r = (one_pair_t *)data;
    gchar one_str[128] = {0};
    snprintf(one_str, sizeof(one_str), "[%d,%d],",r->port_a,r->port_b);
    strcat(str, one_str);
}

void print_and_store_pair_list(void) {
    #define MAX_TOTAL_STRLEN (4096)
    gchar pair_str[MAX_TOTAL_STRLEN+1] = {0};
    g_list_foreach(ctx.servers, pair_list_catter, pair_str);
    size_t pair_str_len = strnlen(pair_str,MAX_TOTAL_STRLEN);
    if (pair_str_len) {
        // chop off trailing comma
        pair_str[pair_str_len-1] = 0;
    }
    
    g_print("one_pair_tocket_pairs: [ %s ]\n", pair_str);
    if (args.port_filename != NULL) {
        GError *error = NULL;
        if (!g_file_set_contents(args.port_filename, pair_str, -1, &error)) {
            g_warning("Port file write failed because: %s",error->message);
            g_error_free(error); error = NULL;
        }
    }
}

void hydra_init(int port, int count) {
    memset(&ctx, 0, sizeof(ctx));

    ctx.start_port = port;
    ctx.num_servers = count;
    ctx.Port_B_offset = count;
    // allocate servers.
    for (int i=0; i<ctx.num_servers; i++) {
        int port   = ctx.start_port ? ctx.start_port + i : 0;
        int offset = ctx.start_port ? count : 0;
        one_pair_t *r = hydra_init_server(port, offset);
        r->index = i;
        r->quiet = (args.quiet_mask >> i) & 0x1;

        ctx.servers = g_list_append(ctx.servers, r);
    }

    if (ctx.start_port) {
        g_warning("sim reflector initialized: ports_A %d-%d, ports_B %d-%d\n",
            ctx.start_port,
            ctx.start_port + ctx.num_servers - 1,
            ctx.start_port + ctx.Port_B_offset,
            ctx.start_port + ctx.Port_B_offset + ctx.num_servers - 1);
    } else {
        g_warning("sim reflector initialized: with %d pairs",ctx.num_servers);
    }

    print_and_store_pair_list();
}


void get_args(int argc, char **argv) {
    static GOptionEntry entries[] = {
        { "count", 'c', 0, G_OPTION_ARG_INT , &args.self_count,
          "Number of pairs to create", NULL },
        { "control", 'l', 0, G_OPTION_ARG_INT , &args.control_channel,
          "Port to use for control channel", NULL },
        { "quiet-mask", 'q', 0, G_OPTION_ARG_INT , &args.quiet_mask,
          "Mask of ports *not* to log", NULL },
        { "start-port", 's', 0, G_OPTION_ARG_INT , &args.start_port,
          "number for starting port, randomized if absent or 0", NULL },
        { "port-filename", 'f', 0, G_OPTION_ARG_FILENAME, &args.port_filename,
          "File to write a JSON object of ports", NULL },
        { NULL },
    };
    GError *error = NULL;
    GOptionContext *context;
    context = g_option_context_new(", tcp port reflector");
    g_option_context_add_main_entries(context, entries, NULL);
    if (!g_option_context_parse(context, &argc, &argv, &error)) {
        g_warning("Option parsing failed because: %s",error->message);
        g_error_free(error); error = NULL;
    }
}



int main(int argc, char **argv) {
    args.self_count = 10;
    args.start_port = 0;
    args.control_channel = -1;
    get_args(argc, argv);
    hydra_init(args.start_port, args.self_count);
    hydra_set_control_channel(args.control_channel);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
}


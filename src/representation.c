/* representation.c - Ask the media server for another representation of an item
 *
 * This file is part of GMediaRender.
 *
 * GMediaRender is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * GMediaRender is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Library General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with GMediaRender; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 */

#ifdef HAVE_CONFIG_H
#  include "config.h"
#endif

#include "representation.h"

#include <stdlib.h>
#include <string.h>
#include <gio/gio.h>

#include "logging.h"

// Longest header or body line read.
#define MAX_LINE 4096

// The configured types: the entries of the Accept header as given, and their
// "type/subtype" part for comparing with a Content-Type.
static GPtrArray *entries = NULL;
static GPtrArray *types = NULL;
static char *accept_header = NULL;

// A token as in RFC 9110 5.6.2 (the characters of a type or a subtype).
static gboolean is_token(const char *s, size_t len) {
	if (len == 0)
		return FALSE;
	for (size_t i = 0; i < len; i++) {
		char c = s[i];
		if (!(g_ascii_isalnum(c) || strchr("!#$%&'*+-.^_`|~", c)))
			return FALSE;
	}
	return TRUE;
}

// A q value as in RFC 9110 12.4.2, above 0: "1", "1.000", "0.5", ...
static gboolean is_positive_qvalue(const char *s) {
	if (s[0] != '0' && s[0] != '1')
		return FALSE;
	gboolean one = s[0] == '1';
	gboolean nonzero = one;
	const char *p = s + 1;
	if (*p == '.') {
		p++;
		for (int digits = 0; *p; p++, digits++) {
			if (digits == 3 || !g_ascii_isdigit(*p)
			    || (one && *p != '0'))
				return FALSE;
			nonzero |= *p != '0';
		}
	}
	return *p == '\0' && nonzero;
}

gboolean representation_add(const char *media_range, GError **error) {
	char *entry = g_strstrip(g_strdup(media_range ? media_range : ""));
	char **parts = g_strsplit(entry, ";", -1);
	// g_strsplit() of "" has no parts at all.
	const char *type = parts[0] ? g_strstrip(parts[0]) : "";
	const char *slash = strchr(type, '/');
	gboolean ok = slash != NULL
		&& is_token(type, slash - type)
		&& is_token(slash + 1, strlen(slash + 1))
		&& strchr(type, '*') == NULL;
	for (int i = 1; ok && parts[i] != NULL; i++) {
		char *param = g_strstrip(parts[i]);
		const char *eq = strchr(param, '=');
		ok = eq != NULL && is_token(param, eq - param);
		if (ok && g_ascii_strncasecmp(param, "q=", 2) == 0)
			ok = is_positive_qvalue(param + 2);
	}
	if (!ok) {
		g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
			    "'%s' is not a MIME type to ask for (expected "
			    "type/subtype, optionally with ;q=, no wildcards, "
			    "q above 0)", entry);
	} else {
		if (entries == NULL) {
			entries = g_ptr_array_new_with_free_func(g_free);
			types = g_ptr_array_new_with_free_func(g_free);
		}
		g_ptr_array_add(types, g_ascii_strdown(type, -1));
		g_ptr_array_add(entries, g_strdup(entry));
		g_free(accept_header);
		accept_header = NULL;
	}
	g_strfreev(parts);
	g_free(entry);
	return ok;
}

const char *representation_accept_header(void) {
	if (entries == NULL || entries->len == 0)
		return NULL;
	if (accept_header == NULL) {
		g_ptr_array_add(entries, NULL);
		accept_header = g_strjoinv(", ", (char **) entries->pdata);
		g_ptr_array_remove_index(entries, entries->len - 1);
	}
	return accept_header;
}

gboolean representation_is_wanted(const char *content_type) {
	if (types == NULL || content_type == NULL)
		return FALSE;
	size_t len = strcspn(content_type, "; \t");
	for (guint i = 0; i < types->len; i++) {
		const char *type = g_ptr_array_index(types, i);
		if (strlen(type) == len
		    && g_ascii_strncasecmp(content_type, type, len) == 0)
			return TRUE;
	}
	return FALSE;
}

void representation_clear(void) {
	if (entries != NULL) {
		g_ptr_array_free(entries, TRUE);
		g_ptr_array_free(types, TRUE);
		entries = types = NULL;
	}
	g_free(accept_header);
	accept_header = NULL;
}

// Sends one request for uri. Returns TRUE if the response is a 200 whose
// Content-Type is a configured type; with body != NULL, it then also reads the
// first line of the body into *body (free with g_free()).
static gboolean request(GUri *uri, const char *method, const char *accept,
			char **body) {
	gboolean wanted = FALSE;
	GError *error = NULL;
	const char *host = g_uri_get_host(uri);
	int port = g_uri_get_port(uri);
	if (port <= 0)
		port = 80;

	GSocketClient *client = g_socket_client_new();
	g_socket_client_set_timeout(client, REPRESENTATION_TIMEOUT_S);
	GSocketConnectable *address = g_network_address_new(host, port);
	GSocketConnection *conn =
		g_socket_client_connect(client, address, NULL, &error);
	g_object_unref(address);
	if (conn == NULL) {
		Log_info("representation", "%s %s:%d: %s", method, host, port,
			 error->message);
		g_clear_error(&error);
		g_object_unref(client);
		return FALSE;
	}

	const char *path = g_uri_get_path(uri);
	const char *query = g_uri_get_query(uri);
	// An IPv6 address needs brackets in the Host header.
	char *host_header = strchr(host, ':')
		? g_strdup_printf("[%s]:%d", host, port)
		: g_strdup_printf("%s:%d", host, port);
	// HTTP/1.0: the answer is neither chunked nor kept alive.
	char *req = g_strdup_printf(
		"%s %s%s%s HTTP/1.0\r\nHost: %s\r\nAccept: %s\r\n"
		"Connection: close\r\n\r\n",
		method, *path ? path : "/", query ? "?" : "", query ? query : "",
		host_header, accept);
	g_free(host_header);

	GOutputStream *out =
		g_io_stream_get_output_stream(G_IO_STREAM(conn));
	GDataInputStream *in = g_data_input_stream_new(
		g_io_stream_get_input_stream(G_IO_STREAM(conn)));
	g_data_input_stream_set_newline_type(in,
					     G_DATA_STREAM_NEWLINE_TYPE_ANY);
	if (!g_output_stream_write_all(out, req, strlen(req), NULL, NULL,
				       &error))
		goto done;

	gboolean status_ok = FALSE, type_ok = FALSE;
	for (int i = 0; ; i++) {
		gsize len = 0;
		char *line = g_data_input_stream_read_line(in, &len, NULL,
							   &error);
		if (line == NULL || len > MAX_LINE) {
			g_free(line);
			goto done;
		}
		if (*line == '\0') {  // the end of the header
			g_free(line);
			break;
		}
		if (i == 0) {
			// "HTTP/1.x 200 OK"
			const char *sp = strchr(line, ' ');
			status_ok = sp && strncmp(sp + 1, "200", 3) == 0;
		} else if (g_ascii_strncasecmp(line, "Content-Type:", 13) == 0) {
			type_ok = representation_is_wanted(
				g_strstrip(line + 13));
		}
		g_free(line);
	}
	wanted = status_ok && type_ok;
	if (wanted && body != NULL) {
		gsize len = 0;
		char *line = g_data_input_stream_read_line(in, &len, NULL,
							   &error);
		if (line != NULL && len <= MAX_LINE)
			*body = g_strdup(g_strstrip(line));
		else
			wanted = FALSE;
		g_free(line);
	}

done:
	if (error != NULL) {
		Log_info("representation", "%s request: %s", method,
			 error->message);
		g_clear_error(&error);
	}
	g_free(req);
	g_object_unref(in);
	g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
	g_object_unref(conn);
	g_object_unref(client);
	return wanted;
}

char *representation_resolve(const char *uri_string,
			     gboolean (*can_play)(const char *uri)) {
	const char *accept = representation_accept_header();
	if (accept == NULL || uri_string == NULL
	    || g_ascii_strncasecmp(uri_string, "http://", 7) != 0)
		return NULL;
	GUri *uri = g_uri_parse(uri_string, G_URI_FLAGS_ENCODED, NULL);
	if (uri == NULL || g_uri_get_host(uri) == NULL) {
		if (uri)
			g_uri_unref(uri);
		return NULL;
	}
	char *result = NULL;
	if (request(uri, "HEAD", accept, NULL)) {
		char *body = NULL;
		if (request(uri, "GET", accept, &body)) {
			char *scheme = g_uri_parse_scheme(body);
			if (scheme == NULL) {
				Log_error("representation", "%s: offered a "
					  "representation, but answered '%s', "
					  "not a URI; playing the media",
					  uri_string, body);
			} else if (can_play && !can_play(body)) {
				Log_error("representation", "%s: offered %s, "
					  "but the output can't play %s:// URIs; "
					  "playing the media", uri_string, body,
					  scheme);
			} else {
				Log_info("representation", "Playing %s for %s",
					 body, uri_string);
				result = body;
				body = NULL;
			}
			g_free(scheme);
		}
		g_free(body);
	}
	g_uri_unref(uri);
	return result;
}

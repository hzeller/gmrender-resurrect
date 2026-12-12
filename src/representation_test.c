/* representation_test.c - Unit tests for representation
 *
 * This file is part of GMediaRender.
 */

// The negotiation runs against a fake media server on 127.0.0.1, in a thread
// of its own: it records each request's method and Accept header, and answers
// with a configured status, Content-Type and body.

#include <arpa/inet.h>
#include <glib.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "representation.h"
#include "test-helpers.h"

// What the fake server answers, and what it was asked.
static pthread_mutex_t server_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct {
	const char *status;        // e.g. "200 OK"
	const char *content_type;  // for HEAD and GET
	const char *body;          // for GET; a line
	char methods[64];          // "HEAD GET " ...
	char accept[256];          // the last Accept header
} server;

static int listen_fd = -1;
static char server_url[64];  // http://127.0.0.1:<port>/res?path=a.flac

// One request per connection (the client speaks HTTP/1.0), one at a time.
static void handle(int fd) {
	FILE *in = fdopen(fd, "r");
	if (in == NULL) {
		close(fd);
		return;
	}
	char line[1024];
	char method[16] = "";
	for (int i = 0; fgets(line, sizeof(line), in) != NULL; i++) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '\0')
			break;
		pthread_mutex_lock(&server_mutex);
		if (i == 0) {
			snprintf(method, sizeof(method), "%.*s",
				 (int)strcspn(line, " "), line);
			strncat(server.methods, method,
				sizeof(server.methods) -
					strlen(server.methods) - 2);
			strcat(server.methods, " ");
		} else if (strncasecmp(line, "Accept:", 7) == 0) {
			const char *value = line + 7;
			while (*value == ' ')
				value++;
			snprintf(server.accept, sizeof(server.accept), "%.*s",
				 (int)sizeof(server.accept) - 1, value);
		}
		pthread_mutex_unlock(&server_mutex);
	}
	pthread_mutex_lock(&server_mutex);
	int get = strcmp(method, "GET") == 0;
	char response[1024];
	int len = snprintf(response, sizeof(response),
			   "HTTP/1.0 %s\r\nContent-Type: %s\r\n\r\n%s%s",
			   server.status, server.content_type,
			   get ? server.body : "", get ? "\n" : "");
	pthread_mutex_unlock(&server_mutex);
	ssize_t written = write(fd, response, len);
	(void)written;
	fclose(in);  // closes fd
}

static void *serve(void *arg) {
	(void)arg;
	for (;;) {
		int fd = accept(listen_fd, NULL, NULL);
		if (fd >= 0)
			handle(fd);
	}
	return NULL;
}

static void start_server(void) {
	struct sockaddr_in addr;
	socklen_t addr_len = sizeof(addr);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	EXPECT_TRUE(listen_fd >= 0);
	EXPECT_INT_EQ(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)),
		      0);
	EXPECT_INT_EQ(listen(listen_fd, 4), 0);
	EXPECT_INT_EQ(getsockname(listen_fd, (struct sockaddr *)&addr,
				  &addr_len),
		      0);
	snprintf(server_url, sizeof(server_url),
		 "http://127.0.0.1:%u/res?path=a.flac", ntohs(addr.sin_port));
	pthread_t thread;
	EXPECT_INT_EQ(pthread_create(&thread, NULL, serve, NULL), 0);
	pthread_detach(thread);
}

static void answer(const char *status, const char *content_type,
		   const char *body) {
	pthread_mutex_lock(&server_mutex);
	server.status = status;
	server.content_type = content_type;
	server.body = body;
	server.methods[0] = '\0';
	server.accept[0] = '\0';
	pthread_mutex_unlock(&server_mutex);
}

static void expect_asked(const char *methods, const char *accept) {
	pthread_mutex_lock(&server_mutex);
	EXPECT_STREQ(server.methods, methods);
	if (accept != NULL)
		EXPECT_STREQ(server.accept, accept);
	pthread_mutex_unlock(&server_mutex);
}

static void configure(const char *type) {
	representation_clear();
	EXPECT_TRUE(representation_add(type, NULL));
}

static gboolean plays_stream_scheme(const char *uri) {
	return g_str_has_prefix(uri, "stream://");
}

static void test_add(void) {
	const char *good[] = { "audio/x-stream", " audio/x-stream ",
			       "audio/x-stream;q=0.5", "audio/x-stream; q=1",
			       "audio/x-stream;q=1.000", "audio/x-stream;q=0.001",
			       "audio/x-stream;v=2", NULL };
	const char *bad[] = { "", "audio", "audio/", "/x", "*/*", "audio/*",
			      "audio/x stream", "audio/x-stream;q=0",
			      "audio/x-stream;q=0.000", "audio/x-stream;q=1.5",
			      "audio/x-stream;q=0.1234", "audio/x-stream;q=",
			      "audio/x-stream;q", NULL };
	for (int i = 0; good[i]; i++) {
		representation_clear();
		EXPECT_TRUE(representation_add(good[i], NULL));
	}
	for (int i = 0; bad[i]; i++) {
		GError *error = NULL;
		representation_clear();
		EXPECT_TRUE(!representation_add(bad[i], &error));
		EXPECT_TRUE(g_error_matches(error, G_OPTION_ERROR,
					    G_OPTION_ERROR_BAD_VALUE));
		g_error_free(error);
		EXPECT_TRUE(representation_accept_header() == NULL);
	}
}

static void test_accept_header(void) {
	representation_clear();
	EXPECT_TRUE(representation_accept_header() == NULL);
	EXPECT_TRUE(representation_add("audio/x-stream", NULL));
	EXPECT_TRUE(representation_add(" audio/x-other ;q=0.5", NULL));
	EXPECT_STREQ(representation_accept_header(),
		     "audio/x-stream, audio/x-other ;q=0.5");
}

static void test_is_wanted(void) {
	configure("Audio/X-Stream;q=0.5");
	EXPECT_TRUE(representation_is_wanted("audio/x-stream"));
	EXPECT_TRUE(representation_is_wanted("AUDIO/X-STREAM; v=2"));
	EXPECT_TRUE(!representation_is_wanted("audio/x-streams"));
	EXPECT_TRUE(!representation_is_wanted("audio/x-strea"));
	EXPECT_TRUE(!representation_is_wanted("audio/flac"));
	EXPECT_TRUE(!representation_is_wanted(NULL));
}

static void test_offered(void) {
	configure("audio/x-stream");
	answer("200 OK", "audio/x-stream", "stream://host:1704/a");
	char *uri = representation_resolve(server_url, plays_stream_scheme);
	EXPECT_STREQ(uri, "stream://host:1704/a");
	g_free(uri);
	expect_asked("HEAD GET ", "audio/x-stream");
}

static void test_media_answered(void) {
	// A server that knows nothing of representations: one HEAD, no GET.
	configure("audio/x-stream");
	answer("200 OK", "audio/flac", "");
	EXPECT_TRUE(representation_resolve(server_url, NULL) == NULL);
	expect_asked("HEAD ", NULL);
}

static void test_not_found(void) {
	configure("audio/x-stream");
	answer("404 Not Found", "audio/x-stream", "stream://host/a");
	EXPECT_TRUE(representation_resolve(server_url, NULL) == NULL);
	expect_asked("HEAD ", NULL);
}

static void test_body_not_a_uri(void) {
	configure("audio/x-stream");
	answer("200 OK", "audio/x-stream", "no uri here");
	EXPECT_TRUE(representation_resolve(server_url, NULL) == NULL);
	expect_asked("HEAD GET ", NULL);
}

static void test_output_cannot_play(void) {
	configure("audio/x-stream");
	answer("200 OK", "audio/x-stream", "other://host/a");
	EXPECT_TRUE(representation_resolve(server_url, plays_stream_scheme) ==
		    NULL);
	expect_asked("HEAD GET ", NULL);
}

static void test_nothing_configured(void) {
	representation_clear();
	answer("200 OK", "audio/x-stream", "stream://host/a");
	EXPECT_TRUE(representation_resolve(server_url, NULL) == NULL);
	expect_asked("", NULL);
}

static void test_not_http(void) {
	configure("audio/x-stream");
	answer("200 OK", "audio/x-stream", "stream://host/a");
	EXPECT_TRUE(representation_resolve("file:///music/a.flac", NULL) ==
		    NULL);
	EXPECT_TRUE(representation_resolve(NULL, NULL) == NULL);
	expect_asked("", NULL);
}

static void test_no_server(void) {
	// Port 1 on the loopback: refused at once.
	configure("audio/x-stream");
	EXPECT_TRUE(representation_resolve("http://127.0.0.1:1/a", NULL) ==
		    NULL);
}

int main(void) {
	start_server();
	test_add();
	test_accept_header();
	test_is_wanted();
	test_offered();
	test_media_answered();
	test_not_found();
	test_body_not_a_uri();
	test_output_cannot_play();
	test_nothing_configured();
	test_not_http();
	test_no_server();
	representation_clear();
	return 0;
}
